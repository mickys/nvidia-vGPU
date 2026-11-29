// CPU-generated vertex data, hardware VS/PS draw, exact staging pixel readback.
#include <windows.h>
#include <d3d10.h>
#include <d3d10_1.h>
#include <dxgi.h>
#include <stdio.h>
#include <stdint.h>
#include <wchar.h>

static void *load(const wchar_t *path,UINT *size)
{
    HANDLE f=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
    if(f==INVALID_HANDLE_VALUE)return nullptr;
    DWORD bytes=GetFileSize(f,nullptr),read=0;
    void *data=bytes && bytes<1024*1024?HeapAlloc(GetProcessHeap(),0,bytes):nullptr;
    if(!data || !ReadFile(f,data,bytes,&read,nullptr) || read!=bytes){
        HeapFree(GetProcessHeap(),0,data);data=nullptr;
    }
    CloseHandle(f);*size=bytes;return data;
}
#define CHECK(call) do { HRESULT status=(call);printf("%s = %08lx\n",#call,(unsigned long)status); \
    if(FAILED(status))return 1; } while(0)
#include "osvgpu_d3d10_mip_probe.inc"
#include "osvgpu_d3d10_blend_probe.inc"
#include "osvgpu_d3d10_hazard_probe.inc"
static int mixed_copy_probe(ID3D10Device *device)
{
    constexpr UINT width=67, height=19;
    UINT mismatches=0;
    for (UINT direction=0;direction<2;++direction) {
        const bool upload=direction!=0;
        uint32_t pattern[height][width], sentinel[height][width];
        for (UINT y=0;y<height;++y) for (UINT x=0;x<width;++x) {
            pattern[y][x]=0xff010000u|(y<<8)|x;
            sentinel[y][x]=0xffa5b6c7u;
        }
        D3D10_TEXTURE2D_DESC desc={};
        desc.Width=width;desc.Height=height;desc.ArraySize=desc.MipLevels=1;
        desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;desc.SampleDesc.Count=1;
        desc.Usage=D3D10_USAGE_DEFAULT;
        D3D10_SUBRESOURCE_DATA initial={pattern,sizeof(pattern[0]),0};
        ID3D10Texture2D *source=nullptr,*destination=nullptr,*staging=nullptr;
        desc.BindFlags=upload?D3D10_BIND_SHADER_RESOURCE:D3D10_BIND_RENDER_TARGET;
        CHECK(device->CreateTexture2D(&desc,&initial,&source));
        initial.pSysMem=sentinel;
        desc.BindFlags=upload?D3D10_BIND_RENDER_TARGET:D3D10_BIND_SHADER_RESOURCE;
        CHECK(device->CreateTexture2D(&desc,&initial,&destination));
        desc.Usage=D3D10_USAGE_STAGING;
        desc.BindFlags=0;desc.CPUAccessFlags=D3D10_CPU_ACCESS_READ;
        CHECK(device->CreateTexture2D(&desc,nullptr,&staging));
        const D3D10_BOX source_box={3,4,0,59,16,1};
        device->CopySubresourceRegion(destination,0,7,2,0,source,0,&source_box);
        CHECK(device->GetDeviceRemovedReason());
        device->CopyResource(staging,destination);
        D3D10_MAPPED_TEXTURE2D map={};
        CHECK(staging->Map(0,D3D10_MAP_READ,0,&map));
        UINT errors=0;
        for (UINT y=0;y<height;++y) for (UINT x=0;x<width;++x) {
            uint32_t got;
            memcpy(&got,static_cast<const BYTE *>(map.pData)+y*map.RowPitch+x*4,sizeof(got));
            const bool inside=x>=7 && x<63 && y>=2 && y<14;
            const uint32_t expected=inside?pattern[y+2][x-4]:sentinel[y][x];
            if (got!=expected && errors++==0)
                printf("First mismatch x=%u y=%u got=%08x expected=%08x\n",x,y,got,expected);
        }
        staging->Unmap(0);
        printf("MixedCopy %s exact=%u mismatch=%u\n",
            upload?"linear-to-tiled":"tiled-to-linear",width*height-errors,errors);
        mismatches+=errors;
        if (!upload) {
            ID3D10RenderTargetView *view=nullptr;
            CHECK(device->CreateRenderTargetView(source,nullptr,&view));
            const FLOAT red[]={1,0,0,1};
            device->ClearRenderTargetView(view,red);
            device->CopyResource(destination,source);
            device->CopyResource(staging,destination);
            CHECK(staging->Map(0,D3D10_MAP_READ,0,&map));
            errors=0;
            for (UINT y=0;y<height;++y) for (UINT x=0;x<width;++x) {
                uint32_t got;
                memcpy(&got,static_cast<const BYTE *>(map.pData)+y*map.RowPitch+x*4,sizeof(got));
                if (got!=0xff0000ffu && errors++==0)
                    printf("First clear mismatch x=%u y=%u got=%08x\n",x,y,got);
            }
            staging->Unmap(0);
            printf("MixedCopy tiled-clear-to-linear exact=%u mismatch=%u\n",width*height-errors,errors);
            mismatches+=errors;
            view->Release();
        }
        staging->Release();destination->Release();source->Release();
    }
    return mismatches?2:0;
}

int wmain(int argc,wchar_t **argv)
{
    setvbuf(stdout,nullptr,_IONBF,0);
    const bool gpu_copy=argc==2 && !wcscmp(argv[1],L"--gpu-mixed-copy");
    const bool cpu_copy=argc==2 && !wcscmp(argv[1],L"--cpu-mixed-copy");
    const bool mixed_copy=gpu_copy || cpu_copy;
    if(mixed_copy && !SetEnvironmentVariableW(L"OSVGPU_GPU_COLOR_COPY",gpu_copy?L"1":L"0"))
        return 1;
    const bool hazard=argc==4 && (!wcscmp(argv[3],L"--hazard") || !wcscmp(argv[3],L"--hazard-warp"));
    const bool warp=argc==4 && (!wcscmp(argv[3],L"--blend-warp") || !wcscmp(argv[3],L"--hazard-warp"));
    const bool blend=(warp && !hazard) || (argc==4 && wcscmp(argv[3],L"--blend")==0);
    const bool mips=argc==4 && wcscmp(argv[3],L"--mips")==0;
    const bool copy_regions=argc==4 && wcscmp(argv[3],L"--copy-regions")==0;
    const bool wide=argc==4 && wcscmp(argv[3],L"--wide")==0;
    const bool immutable_bgra=hazard || blend || mips || wide || copy_regions || (argc==4 && wcscmp(argv[3],L"--bgra-immutable-updates")==0);
    const bool updates=!hazard && !blend && !mips && !wide && !copy_regions && (immutable_bgra || (argc==4 && wcscmp(argv[3],L"--updates")==0));
    const bool matrix=updates || (argc==4 && wcscmp(argv[3],L"--matrix")==0);
    if(!mixed_copy && argc!=3 && !matrix && !wide && !copy_regions && !mips && !blend && !hazard){fprintf(stderr,"usage: texture-test textured-draw.vs.dxbc textured-draw.ps.dxbc [--matrix|--updates|--bgra-immutable-updates|--wide|--copy-regions|--mips|--blend|--blend-warp|--hazard|--hazard-warp]\n");return 2;}
    UINT vs_bytes=0,ps_bytes=0;void *vs_code=nullptr,*ps_code=nullptr;
    if(!mixed_copy){
        vs_code=load(argv[1],&vs_bytes);ps_code=load(argv[2],&ps_bytes);
        if(!vs_code || !ps_code)return 2;
    }
    IDXGIFactory *factory=nullptr;IDXGIAdapter *adapter=nullptr;
    CHECK(CreateDXGIFactory(__uuidof(IDXGIFactory),(void **)&factory));
    for(UINT i=0;;i++){
        IDXGIAdapter *candidate=nullptr;HRESULT hr=factory->EnumAdapters(i,&candidate);
        if(hr==DXGI_ERROR_NOT_FOUND)break;if(FAILED(hr))return 1;
        DXGI_ADAPTER_DESC desc={};candidate->GetDesc(&desc);
        if(desc.VendorId==0x10de && desc.DeviceId==0x26b1){adapter=candidate;break;}
        candidate->Release();
    }
    if(!adapter && !warp){fprintf(stderr,"target adapter absent\n");return 1;}
    ID3D10Device *device=nullptr;HMODULE d3d10_1_module=nullptr;
    if(immutable_bgra){
        ID3D10Device1 *device1=nullptr;
        d3d10_1_module=LoadLibraryExW(L"d3d10_1.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        if(!d3d10_1_module){printf("Load d3d10_1 error=%lu\n",GetLastError());return 1;}
        using CreateDevice1Fn=HRESULT (WINAPI *)(IDXGIAdapter *,D3D10_DRIVER_TYPE,HMODULE,UINT,D3D10_FEATURE_LEVEL1,UINT,ID3D10Device1 **);
        FARPROC proc=GetProcAddress(d3d10_1_module,"D3D10CreateDevice1");
        CreateDevice1Fn create_device1=nullptr;
        static_assert(sizeof(proc)==sizeof(create_device1),"Windows function pointer size");
        memcpy(&create_device1,&proc,sizeof(proc));
        if(!create_device1){printf("Missing D3D10CreateDevice1\n");return 1;}
        CHECK(create_device1(warp?nullptr:adapter,warp?D3D10_DRIVER_TYPE_WARP:D3D10_DRIVER_TYPE_HARDWARE,nullptr,
            D3D10_CREATE_DEVICE_SINGLETHREADED|D3D10_CREATE_DEVICE_BGRA_SUPPORT,
            D3D10_FEATURE_LEVEL_10_0,D3D10_1_SDK_VERSION,&device1));
        device=device1;
    }else{
        CHECK(D3D10CreateDevice(adapter,D3D10_DRIVER_TYPE_HARDWARE,nullptr,
            D3D10_CREATE_DEVICE_SINGLETHREADED,D3D10_SDK_VERSION,&device));
    }
    if(mixed_copy){
        int result=mixed_copy_probe(device);
        device->Release();adapter->Release();factory->Release();
        return result;
    }


    ID3D10VertexShader *vs=nullptr;ID3D10PixelShader *ps=nullptr;
    CHECK(device->CreateVertexShader(vs_code,vs_bytes,&vs));
    CHECK(device->CreatePixelShader(ps_code,ps_bytes,&ps));
    const D3D10_INPUT_ELEMENT_DESC elements[]={
        {"POSITION",0,DXGI_FORMAT_R32G32B32A32_FLOAT,0,0,D3D10_INPUT_PER_VERTEX_DATA,0},
        {"TEXCOORD",0,DXGI_FORMAT_R32G32_FLOAT,0,16,D3D10_INPUT_PER_VERTEX_DATA,0}};
    ID3D10InputLayout *layout=nullptr;
    CHECK(device->CreateInputLayout(elements,2,vs_code,vs_bytes,&layout));
    float vertices[][6]={{-1,1,0,1,0,0},{3,1,0,1,2,0},{-1,-3,0,1,0,2}};
    if(wide)for(auto &v:vertices){v[4]+=1.0f/64.0f;v[5]+=1.0f/64.0f;}
    D3D10_BUFFER_DESC bd={};bd.ByteWidth=sizeof(vertices);bd.Usage=matrix?D3D10_USAGE_DEFAULT:D3D10_USAGE_IMMUTABLE;
    bd.BindFlags=D3D10_BIND_VERTEX_BUFFER;D3D10_SUBRESOURCE_DATA vertex_data={vertices,0,0};
    ID3D10Buffer *vertex_buffer=nullptr;
    CHECK(device->CreateBuffer(&bd,&vertex_data,&vertex_buffer));
    uint32_t pixels[32*32];
    for(unsigned y=0;y<32;y++)for(unsigned x=0;x<32;x++)
        pixels[y*32+x]=0xff000000u|((x*8u)&255)|(((y*8u)&255)<<8)|(((x^y)*8u)<<16);
    if(blend)for(unsigned i=0;i<32*32;++i)pixels[i]=0x804080c0u;
    const UINT source_width=wide?2080:32,source_height=wide?800:32;
    uint32_t *wide_pixels=wide?(uint32_t *)HeapAlloc(GetProcessHeap(),0,(SIZE_T)source_width*source_height*4):nullptr;
    if(wide && !wide_pixels)return 1;
    if(wide)printf("Wide source=%ux%u; samples include right and bottom edges\n",source_width,source_height);
    if(wide)for(UINT y=0;y<source_height;y++)for(UINT x=0;x<source_width;x++)
        wide_pixels[y*source_width+x]=0xff000000u|(x&255u)|((y&255u)<<8)|(((x^y)&255u)<<16);
    D3D10_TEXTURE2D_DESC td={};td.Width=source_width;td.Height=source_height;td.MipLevels=td.ArraySize=1;
    td.Format=immutable_bgra?DXGI_FORMAT_B8G8R8A8_UNORM:DXGI_FORMAT_R8G8B8A8_UNORM;td.SampleDesc.Count=1;td.Usage=D3D10_USAGE_DEFAULT;
    td.BindFlags=D3D10_BIND_SHADER_RESOURCE|(hazard?D3D10_BIND_RENDER_TARGET:0);
    D3D10_SUBRESOURCE_DATA initial={wide?wide_pixels:pixels,source_width*4,0};
    ID3D10Texture2D *source=nullptr,*target=nullptr,*staging=nullptr;
    CHECK(device->CreateTexture2D(&td,&initial,&source));
    ID3D10ShaderResourceView *srv=nullptr;CHECK(device->CreateShaderResourceView(source,nullptr,&srv));
    if(copy_regions){
        D3D10_TEXTURE2D_DESC scratch_desc=td;
        scratch_desc.BindFlags=D3D10_BIND_RENDER_TARGET|D3D10_BIND_SHADER_RESOURCE;
        ID3D10Texture2D *scratch=nullptr;ID3D10RenderTargetView *scratch_rtv=nullptr;
        CHECK(device->CreateTexture2D(&scratch_desc,nullptr,&scratch));
        CHECK(device->CreateRenderTargetView(scratch,nullptr,&scratch_rtv));
        const FLOAT red[4]={1,0,0,1},green[4]={0,1,0,1};
        device->ClearRenderTargetView(scratch_rtv,red);
        D3D10_BOX region={2,3,0,14,11,1};
        device->CopySubresourceRegion(source,0,4,5,0,scratch,0,&region);
        CHECK(device->GetDeviceRemovedReason());
        device->ClearRenderTargetView(scratch_rtv,green);
        printf("After scratch green clear\n");CHECK(device->GetDeviceRemovedReason());
        for(UINT y=5;y<13;y++)for(UINT x=4;x<16;x++)pixels[y*32+x]=0xffff0000u;
        scratch_rtv->Release();scratch->Release();
        printf("After scratch release\n");CHECK(device->GetDeviceRemovedReason());
        D3D10_TEXTURE2D_DESC upload_desc=td;
        upload_desc.Width=upload_desc.Height=1;upload_desc.BindFlags=0;
        upload_desc.Usage=D3D10_USAGE_STAGING;upload_desc.CPUAccessFlags=D3D10_CPU_ACCESS_WRITE;
        ID3D10Texture2D *upload=nullptr;CHECK(device->CreateTexture2D(&upload_desc,nullptr,&upload));
        D3D10_MAPPED_TEXTURE2D mapped_upload={};
        CHECK(upload->Map(0,D3D10_MAP_WRITE,0,&mapped_upload));
        *(uint32_t *)mapped_upload.pData=0xffffffffu;upload->Unmap(0);
        printf("After upload Unmap\n");CHECK(device->GetDeviceRemovedReason());
        device->CopySubresourceRegion(source,0,31,31,0,upload,0,nullptr);
        CHECK(device->GetDeviceRemovedReason());
        CHECK(upload->Map(0,D3D10_MAP_WRITE,0,&mapped_upload));
        *(uint32_t *)mapped_upload.pData=0xff000000u;upload->Unmap(0);upload->Release();
        pixels[31*32+31]=0xffffffffu;
        printf("Copy regions: GPU red then green overwrite; staging white then black overwrite\n");
    }
    td.Width=td.Height=32;
    td.BindFlags=D3D10_BIND_RENDER_TARGET;CHECK(device->CreateTexture2D(&td,nullptr,&target));
    ID3D10RenderTargetView *rtv=nullptr;CHECK(device->CreateRenderTargetView(target,nullptr,&rtv));
    td.BindFlags=0;td.Usage=D3D10_USAGE_STAGING;td.CPUAccessFlags=D3D10_CPU_ACCESS_READ;
    CHECK(device->CreateTexture2D(&td,nullptr,&staging));
    D3D10_SAMPLER_DESC sd={};sd.Filter=D3D10_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU=sd.AddressV=sd.AddressW=D3D10_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc=D3D10_COMPARISON_NEVER;sd.MaxLOD=D3D10_FLOAT32_MAX;
    ID3D10SamplerState *sampler=nullptr;CHECK(device->CreateSamplerState(&sd,&sampler));
    D3D10_RASTERIZER_DESC rd={};rd.FillMode=D3D10_FILL_SOLID;rd.CullMode=D3D10_CULL_NONE;rd.DepthClipEnable=TRUE;
    ID3D10RasterizerState *raster=nullptr;CHECK(device->CreateRasterizerState(&rd,&raster));
    D3D10_DEPTH_STENCIL_DESC dd={};dd.DepthFunc=D3D10_COMPARISON_ALWAYS;
    ID3D10DepthStencilState *depth=nullptr;CHECK(device->CreateDepthStencilState(&dd,&depth));
    D3D10_VIEWPORT vp={0,0,32,32,0,1};device->RSSetViewports(1,&vp);device->RSSetState(raster);
    device->OMSetDepthStencilState(depth,0);device->OMSetRenderTargets(1,&rtv,nullptr);
    device->VSSetShader(vs);device->PSSetShader(ps);device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    UINT stride=24,offset=0;device->IASetInputLayout(layout);
    device->IASetVertexBuffers(0,1,&vertex_buffer,&stride,&offset);
    device->PSSetShaderResources(3,1,&srv);device->PSSetSamplers(5,1,&sampler);
    struct Case { const char *name; D3D10_FILTER filter; D3D10_TEXTURE_ADDRESS_MODE address; float shift; bool alternate; };
    const Case cases[]={
        {"point-clamp",D3D10_FILTER_MIN_MAG_MIP_POINT,D3D10_TEXTURE_ADDRESS_CLAMP,0,false},
        {"linear-centers",D3D10_FILTER_MIN_MAG_MIP_LINEAR,D3D10_TEXTURE_ADDRESS_CLAMP,0,false},
        {"point-wrap",D3D10_FILTER_MIN_MAG_MIP_POINT,D3D10_TEXTURE_ADDRESS_WRAP,1,false},
        {"point-mirror",D3D10_FILTER_MIN_MAG_MIP_POINT,D3D10_TEXTURE_ADDRESS_MIRROR,1,false},
        {"point-clamp-edge",D3D10_FILTER_MIN_MAG_MIP_POINT,D3D10_TEXTURE_ADDRESS_CLAMP,1,false},
        /* Half a texture of shift: one quadrant reads texels, the rest the
         * border. The second case is Direct2D's filter (#15). The zeroed
         * sampler description is a transparent black border. */
        {"point-border",D3D10_FILTER_MIN_MAG_MIP_POINT,D3D10_TEXTURE_ADDRESS_BORDER,0.5f,false},
        {"d2d-border",D3D10_FILTER_MIN_MAG_LINEAR_MIP_POINT,D3D10_TEXTURE_ADDRESS_BORDER,0.5f,false},
        {"rebound-source",D3D10_FILTER_MIN_MAG_MIP_POINT,D3D10_TEXTURE_ADDRESS_CLAMP,0,true},
        {"rebound-original",D3D10_FILTER_MIN_MAG_MIP_POINT,D3D10_TEXTURE_ADDRESS_CLAMP,0,false}};
    ID3D10Texture2D *alternate=nullptr;ID3D10ShaderResourceView *alternate_view=nullptr;
    uint32_t alternate_pixels[32*32];
    if(matrix){
        for(unsigned i=0;i<32*32;i++)alternate_pixels[i]=pixels[i]^0x00ffffffu;
        td.Usage=immutable_bgra?D3D10_USAGE_IMMUTABLE:D3D10_USAGE_DEFAULT;td.CPUAccessFlags=0;td.BindFlags=D3D10_BIND_SHADER_RESOURCE;
        D3D10_SUBRESOURCE_DATA data={alternate_pixels,128,0};
        CHECK(device->CreateTexture2D(&td,&data,&alternate));
        CHECK(device->CreateShaderResourceView(alternate,nullptr,&alternate_view));
    }
    unsigned failures=hazard?run_hazard_probe(device,source,srv,target,staging,rtv):blend?run_blend_probe(device,target,staging,rtv):mips?run_mip_probe(device,target,staging,rtv):0;
    const unsigned count=(hazard || blend || mips)?0:matrix?sizeof(cases)/sizeof(cases[0]):1;
    for(unsigned c=0;c<count;c++){
        const Case &test=cases[c];
        if(matrix){
            float shifted[3][6];memcpy(shifted,vertices,sizeof(shifted));
            for(unsigned v=0;v<3;v++){shifted[v][4]+=test.shift;shifted[v][5]+=test.shift;}
            device->UpdateSubresource(vertex_buffer,0,nullptr,shifted,0,0);
            CHECK(device->GetDeviceRemovedReason());
            sd.Filter=test.filter;sd.AddressU=sd.AddressV=sd.AddressW=test.address;
            ID3D10SamplerState *next=nullptr;CHECK(device->CreateSamplerState(&sd,&next));
            device->PSSetSamplers(5,1,&next);sampler->Release();sampler=next;
            ID3D10ShaderResourceView *selected=test.alternate?alternate_view:srv;
            device->PSSetShaderResources(3,1,&selected);
        }
        const FLOAT clear[4]={1,0,1,1};device->ClearRenderTargetView(rtv,clear);
        device->Draw(3,0);CHECK(device->GetDeviceRemovedReason());device->CopyResource(staging,target);
        if(copy_regions){
            const FLOAT green[4]={0,1,0,1};device->ClearRenderTargetView(rtv,green);
            printf("CopyResource snapshot followed by GPU target overwrite\n");
        }
        device->Flush();
        D3D10_MAPPED_TEXTURE2D mapped={};CHECK(staging->Map(0,D3D10_MAP_READ,0,&mapped));
        unsigned errors=0;
        for(unsigned y=0;y<32;y++)for(unsigned x=0;x<32;x++){
            unsigned sx=x,sy=y;
            if(test.shift && test.address==D3D10_TEXTURE_ADDRESS_MIRROR){sx=31-x;sy=31-y;}
            if(test.shift && test.address==D3D10_TEXTURE_ADDRESS_CLAMP){sx=31;sy=31;}
            const bool border=test.address==D3D10_TEXTURE_ADDRESS_BORDER;
            if(border){sx=x+16;sy=y+16;}
            uint32_t expected=border && (sx>31 || sy>31) ? 0u :
                (test.alternate?alternate_pixels:pixels)[sy*32+sx];
            if(wide){
                sx=(x+1)*source_width/32;sy=(y+1)*source_height/32;
                if(sx>=source_width)sx=source_width-1;if(sy>=source_height)sy=source_height-1;
                expected=wide_pixels[sy*source_width+sx];
            }
            uint32_t actual=((const uint32_t*)((const char*)mapped.pData+y*mapped.RowPitch))[x];
            if(actual!=expected){if(errors<8)printf("Mismatch %u,%u got=%08x expected=%08x\n",x,y,actual,expected);errors++;}
        }
        staging->Unmap(0);printf("Texture %s t3/s5 pixels=1024 errors=%u\n",test.name,errors);
        if(errors)failures++;
    }
    if(updates){
        for(unsigned pass=0;pass<2;pass++){
            if(pass==0){
                for(unsigned i=0;i<32*32;i++)pixels[i]^=0x0000ffffu;
                device->UpdateSubresource(source,0,nullptr,pixels,128,0);
            }else{
                // Deliberately padded upload rows and an interior rectangle.
                uint32_t patch[9][11];
                for(unsigned y=0;y<9;y++)for(unsigned x=0;x<11;x++)patch[y][x]=0xff123456u+x+(y<<8);
                D3D10_BOX box={5,7,0,12,16,1};
                device->UpdateSubresource(source,0,&box,patch,sizeof(patch[0]),0);
                for(unsigned y=0;y<9;y++)for(unsigned x=0;x<7;x++)pixels[(y+7)*32+x+5]=patch[y][x];
            }
            CHECK(device->GetDeviceRemovedReason());device->Draw(3,0);
            CHECK(device->GetDeviceRemovedReason());device->CopyResource(staging,target);device->Flush();
            D3D10_MAPPED_TEXTURE2D mapped={};CHECK(staging->Map(0,D3D10_MAP_READ,0,&mapped));
            unsigned errors=0;
            for(unsigned y=0;y<32;y++)for(unsigned x=0;x<32;x++){
                uint32_t actual=((const uint32_t*)((const char*)mapped.pData+y*mapped.RowPitch))[x];
                if(actual!=pixels[y*32+x]){
                    if(errors<8)printf("Update mismatch %u,%u got=%08x expected=%08x\n",x,y,actual,pixels[y*32+x]);
                    errors++;
                }
            }
            staging->Unmap(0);printf("Texture update-%s pixels=1024 errors=%u\n",pass?"partial-padded":"full",errors);
            if(errors)failures++;
        }
    }
    printf("Texture matrix cases=%u failures=%u\n",count+(updates?2:0)+(mips?8:0)+(blend?12:0)+(hazard?3:0),failures);
    ID3D10ShaderResourceView *empty_view=nullptr;ID3D10SamplerState *empty_sampler=nullptr;
    device->PSSetShaderResources(3,1,&empty_view);device->PSSetSamplers(5,1,&empty_sampler);
    if(alternate_view)alternate_view->Release();if(alternate)alternate->Release();
    device->VSSetShader(nullptr);device->PSSetShader(nullptr);
    device->OMSetRenderTargets(0,nullptr,nullptr);device->RSSetState(nullptr);
    device->OMSetDepthStencilState(nullptr,0);sampler->Release();srv->Release();source->Release();raster->Release();depth->Release();
    ID3D10Buffer *empty_buffer=nullptr;device->IASetVertexBuffers(0,1,&empty_buffer,&stride,&offset);
    device->IASetInputLayout(nullptr);vertex_buffer->Release();layout->Release();
    staging->Release();rtv->Release();target->Release();ps->Release();vs->Release();device->Release();if(adapter)adapter->Release();factory->Release();
    if(wide_pixels)HeapFree(GetProcessHeap(),0,wide_pixels);
    HeapFree(GetProcessHeap(),0,vs_code);HeapFree(GetProcessHeap(),0,ps_code);
    if(d3d10_1_module)FreeLibrary(d3d10_1_module);return failures?1:0;
}
