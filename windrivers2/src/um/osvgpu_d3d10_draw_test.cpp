// CPU-generated vertex data, hardware VS/PS draw, exact staging pixel readback.
#include <windows.h>
#include <d3d10.h>
#include <d3dcompiler.h>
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
#ifdef OSVGPU_RASTER_MATRIX
static int raster_case(ID3D10Device *device,ID3D10Texture2D *target,
    ID3D10Texture2D *staging,ID3D10RenderTargetView *rtv,ID3D10Buffer *buffer,
    ID3D10RasterizerState *raster,const char *name,int expected,
    const D3D10_RECT *expected_rect=nullptr,UINT vertex_count=3,
    bool diagonal=false,UINT first_vertex=0)
{
    UINT stride=32,offset=0;const FLOAT blue[4]={0,0,1,1};
    device->RSSetState(raster);device->IASetVertexBuffers(0,1,&buffer,&stride,&offset);
    device->ClearRenderTargetView(rtv,blue);device->Draw(vertex_count,first_vertex);
    CHECK(device->GetDeviceRemovedReason());
    device->CopyResource(staging,target);device->Flush();
    D3D10_MAPPED_TEXTURE2D mapped={};CHECK(staging->Map(0,D3D10_MAP_READ,0,&mapped));
    unsigned red=0,blue_count=0,bad=0;uint32_t center=0;
    unsigned min_x=64,min_y=32,max_x=0,max_y=0;
    for(unsigned y=0;y<32;y++)for(unsigned x=0;x<64;x++){
        uint32_t pixel=((const uint32_t *)((const char *)mapped.pData+y*mapped.RowPitch))[x];
        if(x==32 && y==16)center=pixel;
        if(pixel==0xff0000ff){
            red++;
            if(x<min_x)min_x=x;
            if(y<min_y)min_y=y;
            if(x>max_x)max_x=x;
            if(y>max_y)max_y=y;
        }else if(pixel==0xffff0000)blue_count++;else bad++;
        if(expected_rect){
            bool inside=(LONG)x>=expected_rect->left && (LONG)x<expected_rect->right &&
                        (LONG)y>=expected_rect->top && (LONG)y<expected_rect->bottom;
            if(diagonal)inside=inside && (LONG)x-expected_rect->left==(LONG)y-expected_rect->top;
            if(pixel!=(inside?0xff0000ffu:0xffff0000u))bad++;
        }else if(expected<2 && pixel!=(expected?0xff0000ffu:0xffff0000u))bad++;
    }
    staging->Unmap(0);
    if(!expected_rect && expected>=2 && (!red || !blue_count || center!=(expected==2?0xff0000ffu:0xffff0000u)))bad++;
    printf("RasterCase=%s red=%u blue=%u center=%08x errors=%u\n",name,red,blue_count,center,bad);
    if(bad && red)printf("RedBounds=(%u,%u)-(%u,%u)\n",min_x,min_y,max_x,max_y);
    return bad?1:0;
}
static int line_aa_matrix(ID3D10Device *device,ID3D10Texture2D *target,
    ID3D10Texture2D *staging,ID3D10RenderTargetView *rtv,ID3D10Buffer *line)
{
    D3D10_BLEND_DESC blend_desc={};
    blend_desc.BlendEnable[0]=TRUE;
    blend_desc.SrcBlend=D3D10_BLEND_SRC_ALPHA;
    blend_desc.DestBlend=D3D10_BLEND_INV_SRC_ALPHA;
    blend_desc.BlendOp=D3D10_BLEND_OP_ADD;
    blend_desc.SrcBlendAlpha=D3D10_BLEND_ONE;
    blend_desc.DestBlendAlpha=D3D10_BLEND_ZERO;
    blend_desc.BlendOpAlpha=D3D10_BLEND_OP_ADD;
    blend_desc.RenderTargetWriteMask[0]=D3D10_COLOR_WRITE_ENABLE_ALL;
    ID3D10BlendState *blend=nullptr;
    CHECK(device->CreateBlendState(&blend_desc,&blend));
    device->OMSetBlendState(blend,nullptr,UINT_MAX);
    UINT stride=32,offset=0;
    device->IASetVertexBuffers(0,1,&line,&stride,&offset);
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_LINELIST);
    const FLOAT blue[]={0,0,1,1};
    unsigned failures=0;
    for(unsigned flags=0;flags<4;flags++){
        D3D10_RASTERIZER_DESC desc={};
        desc.FillMode=D3D10_FILL_SOLID;
        desc.CullMode=D3D10_CULL_NONE;
        desc.DepthClipEnable=TRUE;
        desc.MultisampleEnable=(flags&1)!=0;
        desc.AntialiasedLineEnable=(flags&2)!=0;
        ID3D10RasterizerState *state=nullptr;
        CHECK(device->CreateRasterizerState(&desc,&state));
        device->RSSetState(state);
        device->ClearRenderTargetView(rtv,blue);
        device->Draw(2,0);
        CHECK(device->GetDeviceRemovedReason());
        device->CopyResource(staging,target);device->Flush();
        D3D10_MAPPED_TEXTURE2D mapped={};
        CHECK(staging->Map(0,D3D10_MAP_READ,0,&mapped));
        unsigned covered=0,partial=0,errors=0;
        const bool smooth=flags==2;
        for(unsigned y=0;y<32;y++){
            const auto *row=(const uint32_t *)((const char *)mapped.pData+y*mapped.RowPitch);
            for(unsigned x=0;x<64;x++){
                const uint32_t red=row[x]&255;
                covered+=red!=0;
                partial+=red!=0 && red!=255;
                const int dx=(int)x-16,dy=(int)y-4;
                const bool on_center=dx==dy && dx>=0 && dx<16;
                const uint32_t blue=(row[x]>>16)&255;
                if(smooth){
                    const bool near_line=dx>=-2 && dx<=18 && dy>=-2 && dy<=18 &&
                        dx-dy>=-2 && dx-dy<=2;
                    const bool interior=on_center && dx>0 && dx<15;
                    if((red && !near_line) || (interior && !red) ||
                       red+blue<254 || red+blue>256 || (row[x]&0xff00))
                        errors++;
                }else if(row[x]!=(on_center?0xff0000ffu:0xffff0000u))
                    errors++;
            }
        }
        const bool expected=errors==0 && (!smooth || partial>0);
        printf("LineAA flags=%u covered=%u partial=%u errors=%u pass=%d\n",flags,covered,partial,errors,expected);
        failures+=!expected;
        staging->Unmap(0);
        device->RSSetState(nullptr);
        state->Release();
    }
    device->OMSetBlendState(nullptr,nullptr,UINT_MAX);
    blend->Release();
    return failures?1:0;
}
static int bias_matrix(ID3D10Device *device,ID3D10Texture2D *target,
    ID3D10Texture2D *staging,ID3D10RenderTargetView *rtv)
{
    const float vertices[][8]={{-1,-1,0.5f,1,1,0,0,1},
        {-1,3,0.5f,1,1,0,0,1},{3,-1,0.5f,1,1,0,0,1}};
    D3D10_BUFFER_DESC bd={};
    bd.ByteWidth=sizeof(vertices);bd.Usage=D3D10_USAGE_IMMUTABLE;
    bd.BindFlags=D3D10_BIND_VERTEX_BUFFER;
    const D3D10_SUBRESOURCE_DATA initial={vertices,0,0};
    ID3D10Buffer *flat=nullptr;
    CHECK(device->CreateBuffer(&bd,&initial,&flat));
    const float sloped_vertices[][8]={{-1,-1,0.25f,1,1,0,0,1},
        {-1,3,0.25f,1,1,0,0,1},{3,-1,0.5f,1,1,0,0,1}};
    const D3D10_SUBRESOURCE_DATA sloped_initial={sloped_vertices,0,0};
    ID3D10Buffer *sloped=nullptr;
    CHECK(device->CreateBuffer(&bd,&sloped_initial,&sloped));
    D3D10_DEPTH_STENCIL_DESC depth_desc={};
    depth_desc.DepthEnable=TRUE;
    depth_desc.DepthFunc=D3D10_COMPARISON_GREATER;
    ID3D10DepthStencilState *greater=nullptr;
    CHECK(device->CreateDepthStencilState(&depth_desc,&greater));
    device->OMSetDepthStencilState(greater,0);

    struct BiasCase {const char *name;INT bias;FLOAT clamp;FLOAT threshold;bool visible;};
    unsigned failures=0,cases=0;
    const DXGI_FORMAT formats[]={DXGI_FORMAT_D16_UNORM,DXGI_FORMAT_D24_UNORM_S8_UINT,
        DXGI_FORMAT_D32_FLOAT};
    const INT bias_units[]={4096,1048576,1048576};
    for(unsigned format=0;format<3;format++){
        D3D10_TEXTURE2D_DESC desc={};
        desc.Width=64;desc.Height=32;
        desc.MipLevels=desc.ArraySize=desc.SampleDesc.Count=1;
        desc.Format=formats[format];
        desc.BindFlags=D3D10_BIND_DEPTH_STENCIL;
        ID3D10Texture2D *surface=nullptr;
        ID3D10DepthStencilView *view=nullptr;
        CHECK(device->CreateTexture2D(&desc,nullptr,&surface));
        CHECK(device->CreateDepthStencilView(surface,nullptr,&view));
        device->OMSetRenderTargets(1,&rtv,view);
        const INT units=bias_units[format]; // Approximately 1/16 at z=0.5.
        const BiasCase tests[]={
            {"constant-lower",units,0,0.546875f,true},
            {"constant-upper",units,0,0.578125f,false},
            {"positive-clamp",units,0.015625f,0.53125f,false},
            {"positive-clamp-lower",units,0.015625f,0.5078125f,true},
            {"negative-constant",-units,0,0.46875f,false},
            {"negative-constant-lower",-units,0,0.421875f,true},
            {"negative-clamp",-units,-0.015625f,0.46875f,true},
            {"negative-clamp-upper",-units,-0.015625f,0.4921875f,false},
            {"unbiased-after-bias",0,0,0.515625f,false},
        };
        for(const auto &test:tests){
            D3D10_RASTERIZER_DESC raster={};
            raster.FillMode=D3D10_FILL_SOLID;raster.CullMode=D3D10_CULL_NONE;
            raster.DepthClipEnable=TRUE;raster.DepthBias=test.bias;
            raster.DepthBiasClamp=test.clamp;
            ID3D10RasterizerState *state=nullptr;
            CHECK(device->CreateRasterizerState(&raster,&state));
            device->ClearDepthStencilView(view,D3D10_CLEAR_DEPTH,test.threshold,0);
            char name[80];snprintf(name,sizeof(name),"bias-%u-%s",(unsigned)formats[format],test.name);
            failures+=raster_case(device,target,staging,rtv,flat,state,name,test.visible);
            device->RSSetState(nullptr);state->Release();
            cases++;
        }
        for(unsigned mode=0;mode<3;mode++){
            D3D10_RASTERIZER_DESC raster={};
            raster.FillMode=D3D10_FILL_SOLID;raster.CullMode=D3D10_CULL_NONE;
            raster.DepthClipEnable=TRUE;
            raster.SlopeScaledDepthBias=mode?128.0f:0.0f;
            raster.DepthBiasClamp=mode==2?0.03125f:0.0f;
            ID3D10RasterizerState *state=nullptr;
            CHECK(device->CreateRasterizerState(&raster,&state));
            device->ClearDepthStencilView(view,D3D10_CLEAR_DEPTH,0.4375f,0);
            char name[80];snprintf(name,sizeof(name),"bias-%u-slope-mode-%u",(unsigned)formats[format],mode);
            failures+=raster_case(device,target,staging,rtv,sloped,state,name,mode==1);
            device->RSSetState(nullptr);state->Release();
            cases++;
        }
        device->OMSetRenderTargets(1,&rtv,nullptr);
        view->Release();surface->Release();
    }
    device->OMSetDepthStencilState(nullptr,0);
    greater->Release();flat->Release();sloped->Release();
    printf("Depth bias matrix cases=%u failures=%u\n",cases,failures);
    return failures?1:0;
}
static int raster_matrix(ID3D10Device *device,ID3D10Texture2D *target,
    ID3D10Texture2D *staging,ID3D10RenderTargetView *rtv,ID3D10Buffer *original)
{
    const float reverse[][8]={{-1,-1,0,1,1,0,0,1},{3,-1,0,1,1,0,0,1},{-1,3,0,1,1,0,0,1}};
    const float interior[][8]={{-.75f,-.5f,0,1,1,0,0,1},{0,.75f,0,1,1,0,0,1},{.75f,-.5f,0,1,1,0,0,1}};
    D3D10_BUFFER_DESC bd={};bd.ByteWidth=sizeof(reverse);bd.Usage=D3D10_USAGE_IMMUTABLE;
    bd.BindFlags=D3D10_BIND_VERTEX_BUFFER;D3D10_SUBRESOURCE_DATA initial={reverse,0,0};
    ID3D10Buffer *reversed=nullptr,*inner=nullptr;
    CHECK(device->CreateBuffer(&bd,&initial,&reversed));initial.pSysMem=interior;
    CHECK(device->CreateBuffer(&bd,&initial,&inner));
    unsigned failures=0,cases=0;
    for(unsigned winding=0;winding<2;winding++){
        ID3D10Buffer *buffer=winding?reversed:original;
        failures+=raster_case(device,target,staging,rtv,buffer,nullptr,
            winding?"default-ccw":"default-cw",winding?0:1);cases++;
        for(unsigned ccw=0;ccw<2;ccw++)for(unsigned cull=1;cull<=3;cull++){
            D3D10_RASTERIZER_DESC rd={};rd.FillMode=D3D10_FILL_SOLID;
            rd.CullMode=(D3D10_CULL_MODE)cull;rd.FrontCounterClockwise=ccw;rd.DepthClipEnable=TRUE;
            ID3D10RasterizerState *raster=nullptr;CHECK(device->CreateRasterizerState(&rd,&raster));
            char name[80];snprintf(name,sizeof(name),"winding%u-frontCCW%u-cull%u",winding,ccw,cull);
            bool front=winding==ccw;bool visible=cull==1 || (cull==2?!front:front);
            failures+=raster_case(device,target,staging,rtv,buffer,raster,name,visible?1:0);cases++;
            device->RSSetState(nullptr);raster->Release();
        }
    }
    for(unsigned wire=0;wire<2;wire++){
        D3D10_RASTERIZER_DESC rd={};rd.FillMode=wire?D3D10_FILL_WIREFRAME:D3D10_FILL_SOLID;
        rd.CullMode=D3D10_CULL_NONE;rd.DepthClipEnable=TRUE;
        ID3D10RasterizerState *raster=nullptr;CHECK(device->CreateRasterizerState(&rd,&raster));
        failures+=raster_case(device,target,staging,rtv,inner,raster,wire?"interior-wire":"interior-solid",wire?3:2);cases++;
        device->RSSetState(nullptr);raster->Release();
    }
    const float points[][8]={{1.0f/64,-1.0f/32,0.5f,1,1,0,0,1},
        {-2,0,0.5f,1,1,0,0,1},{0,2,0.5f,1,1,0,0,1}};
    initial.pSysMem=points;
    ID3D10Buffer *point_buffer=nullptr;
    CHECK(device->CreateBuffer(&bd,&initial,&point_buffer));
    const D3D10_RECT point_pixel={32,16,33,17};
    for(unsigned flags=0;flags<4;flags++){
        D3D10_RASTERIZER_DESC rd={};
        rd.FillMode=D3D10_FILL_SOLID;rd.CullMode=D3D10_CULL_NONE;
        rd.DepthClipEnable=TRUE;
        rd.MultisampleEnable=(flags&1)!=0;
        rd.AntialiasedLineEnable=(flags&2)!=0;
        ID3D10RasterizerState *state=nullptr;
        CHECK(device->CreateRasterizerState(&rd,&state));
        char name[64];snprintf(name,sizeof(name),"single-sample-solid-aa-flags-%u",flags);
        failures+=raster_case(device,target,staging,rtv,original,state,name,1);
        cases++;
        device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_POINTLIST);
        snprintf(name,sizeof(name),"single-sample-point-aa-flags-%u",flags);
        failures+=raster_case(device,target,staging,rtv,point_buffer,state,name,0,&point_pixel);
        cases++;
        device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        device->RSSetState(nullptr);state->Release();
    }
    const float lines[][8]={{-31.0f/64,-1.0f/32,0.5f,1,1,0,0,1},
        {33.0f/64,-1.0f/32,0.5f,1,1,0,0,1},
        {33.0f/64,-1.0f/32,0.5f,1,1,0,0,1}};
    initial.pSysMem=lines;
    ID3D10Buffer *line_buffer=nullptr;
    CHECK(device->CreateBuffer(&bd,&initial,&line_buffer));
    const D3D10_RECT line_pixels={16,16,48,17};
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_LINELIST);
    failures+=raster_case(device,target,staging,rtv,line_buffer,nullptr,
                          "horizontal-aliased-line",0,&line_pixels,2);
    cases++;
    const float diagonal_vertices[][8]={
        {-31.0f/64,23.0f/32,0.5f,1,1,0,0,1},
        {1.0f/64,-9.0f/32,0.5f,1,1,0,0,1},
        {-31.0f/64,23.0f/32,0.5f,1,1,0,0,1}
    };
    initial.pSysMem=diagonal_vertices;
    ID3D10Buffer *diagonal_buffer=nullptr;
    CHECK(device->CreateBuffer(&bd,&initial,&diagonal_buffer));
    const D3D10_RECT forward_pixels={16,4,32,20};
    failures+=raster_case(device,target,staging,rtv,diagonal_buffer,nullptr,
                          "diagonal-aliased-line",0,&forward_pixels,2,true);
    cases++;
    const D3D10_RECT reverse_pixels={17,5,33,21};
    failures+=raster_case(device,target,staging,rtv,diagonal_buffer,nullptr,
                          "diagonal-reverse-line",0,&reverse_pixels,2,true,1);
    cases++;
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_LINESTRIP);
    const D3D10_RECT strip_pixels={16,4,33,21};
    failures+=raster_case(device,target,staging,rtv,diagonal_buffer,nullptr,
                          "diagonal-return-strip",0,&strip_pixels,3,true);
    cases++;
    failures+=line_aa_matrix(device,target,staging,rtv,diagonal_buffer);
    diagonal_buffer->Release();
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    line_buffer->Release();
    point_buffer->Release();
    const D3D10_VIEWPORT viewports[]={{0,0,64,32,0,1},{32,8,16,16,0,1}};
    const D3D10_RECT scissors[]={{7,5,31,21},{32,8,48,24}};
    D3D10_RASTERIZER_DESC scissor_desc={};
    scissor_desc.FillMode=D3D10_FILL_SOLID;
    scissor_desc.CullMode=D3D10_CULL_NONE;
    scissor_desc.DepthClipEnable=TRUE;
    scissor_desc.ScissorEnable=TRUE;
    ID3D10RasterizerState *scissor_state=nullptr;
    CHECK(device->CreateRasterizerState(&scissor_desc,&scissor_state));
    device->RSSetViewports(2,viewports);
    device->RSSetScissorRects(2,scissors);
    failures+=raster_case(device,target,staging,rtv,original,scissor_state,
                          "slot-zero",0,&scissors[0]);cases++;
    device->RSSetScissorRects(0,nullptr);
    failures+=raster_case(device,target,staging,rtv,original,scissor_state,
                          "empty-scissor",0);cases++;
    device->RSSetViewports(0,nullptr);
    failures+=raster_case(device,target,staging,rtv,original,nullptr,
                          "empty-viewport",0);cases++;
    device->RSSetState(nullptr);
    scissor_state->Release();
    ID3D10DepthStencilState *saved_depth=nullptr;
    UINT saved_ref=0;
    device->OMGetDepthStencilState(&saved_depth,&saved_ref);
    D3D10_TEXTURE2D_DESC depth_texture={};
    depth_texture.Width=64;depth_texture.Height=32;
    depth_texture.MipLevels=depth_texture.ArraySize=depth_texture.SampleDesc.Count=1;
    depth_texture.Format=DXGI_FORMAT_D32_FLOAT;
    depth_texture.BindFlags=D3D10_BIND_DEPTH_STENCIL;
    ID3D10Texture2D *zs=nullptr;
    ID3D10DepthStencilView *dsv=nullptr;
    CHECK(device->CreateTexture2D(&depth_texture,nullptr,&zs));
    CHECK(device->CreateDepthStencilView(zs,nullptr,&dsv));
    D3D10_DEPTH_STENCIL_DESC compare={};
    compare.DepthEnable=TRUE;
    compare.DepthWriteMask=D3D10_DEPTH_WRITE_MASK_ZERO;
    compare.DepthFunc=D3D10_COMPARISON_EQUAL;
    ID3D10DepthStencilState *equal_depth=nullptr;
    CHECK(device->CreateDepthStencilState(&compare,&equal_depth));
    D3D10_TEXTURE2D_DESC small_desc={};
    small_desc.Width=small_desc.Height=16;
    small_desc.MipLevels=small_desc.ArraySize=small_desc.SampleDesc.Count=1;
    small_desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    small_desc.BindFlags=D3D10_BIND_RENDER_TARGET;
    ID3D10Texture2D *small_target=nullptr;
    ID3D10RenderTargetView *small_view=nullptr;
    CHECK(device->CreateTexture2D(&small_desc,nullptr,&small_target));
    CHECK(device->CreateRenderTargetView(small_target,nullptr,&small_view));
    device->RSSetViewports(1,viewports);
    D3D10_DEPTH_STENCIL_DESC never_desc={};
    never_desc.DepthEnable=TRUE;
    never_desc.DepthFunc=D3D10_COMPARISON_NEVER;
    ID3D10DepthStencilState *never_depth=nullptr;
    CHECK(device->CreateDepthStencilState(&never_desc,&never_depth));
    device->OMSetDepthStencilState(never_depth,0);
    failures+=raster_case(device,target,staging,rtv,original,nullptr,
                          "depth-never-without-view",1);
    cases++;
    device->OMSetDepthStencilState(nullptr,0);
    failures+=raster_case(device,target,staging,rtv,original,nullptr,
                          "default-depth-without-view",1);
    cases++;
    device->OMSetRenderTargets(1,&rtv,dsv);
    device->ClearDepthStencilView(dsv,D3D10_CLEAR_DEPTH,0.0f,0);
    failures+=raster_case(device,target,staging,rtv,original,nullptr,
                          "default-depth-reject-equal",0);
    cases++;
    device->ClearDepthStencilView(dsv,D3D10_CLEAR_DEPTH,0.5f,0);
    failures+=raster_case(device,target,staging,rtv,original,nullptr,
                          "default-depth-accept-less",1);
    cases++;
    failures+=raster_case(device,target,staging,rtv,original,nullptr,
                          "default-depth-write",0);
    cases++;
    device->OMSetDepthStencilState(saved_depth,saved_ref);
    device->OMSetRenderTargets(1,&rtv,nullptr);
    D3D10_DEPTH_STENCIL_DESC stencil_never={};
    stencil_never.StencilEnable=TRUE;
    stencil_never.StencilReadMask=D3D10_DEFAULT_STENCIL_READ_MASK;
    stencil_never.StencilWriteMask=D3D10_DEFAULT_STENCIL_WRITE_MASK;
    stencil_never.FrontFace={D3D10_STENCIL_OP_KEEP,D3D10_STENCIL_OP_KEEP,
                            D3D10_STENCIL_OP_KEEP,D3D10_COMPARISON_NEVER};
    stencil_never.BackFace=stencil_never.FrontFace;
    ID3D10DepthStencilState *stencil_only=nullptr,*stencil_with_depth=nullptr;
    CHECK(device->CreateDepthStencilState(&stencil_never,&stencil_only));
    stencil_never.DepthEnable=TRUE;
    stencil_never.DepthFunc=D3D10_COMPARISON_NEVER;
    CHECK(device->CreateDepthStencilState(&stencil_never,&stencil_with_depth));
    device->OMSetRenderTargets(1,&rtv,dsv);
    device->OMSetDepthStencilState(stencil_only,0);
    failures+=raster_case(device,target,staging,rtv,original,nullptr,
                          "stencil-never-without-component",1);
    cases++;
    device->OMSetDepthStencilState(stencil_with_depth,0);
    failures+=raster_case(device,target,staging,rtv,original,nullptr,
                          "depth-never-without-stencil-component",0);
    cases++;
    device->OMSetDepthStencilState(saved_depth,saved_ref);
    device->OMSetRenderTargets(1,&rtv,nullptr);
    stencil_only->Release();stencil_with_depth->Release();
    never_depth->Release();
    for(int plane=0;plane<2;plane++){
        const bool near_plane=plane==0;
        const float z=near_plane?-0.5f:1.5f;
        const float vertices[][8]={{-1,-1,z,1,1,0,0,1},{-1,3,z,1,1,0,0,1},{3,-1,z,1,1,0,0,1}};
        initial.pSysMem=vertices;
        ID3D10Buffer *outside=nullptr;
        CHECK(device->CreateBuffer(&bd,&initial,&outside));
        for(int clip=0;clip<=1;clip++){
            D3D10_RASTERIZER_DESC rd={};
            rd.FillMode=D3D10_FILL_SOLID;
            rd.CullMode=D3D10_CULL_NONE;
            rd.DepthClipEnable=clip;
            ID3D10RasterizerState *state=nullptr;
            CHECK(device->CreateRasterizerState(&rd,&state));
            const char *name=near_plane?(clip?"near-clip":"near-no-clip"):
                                         (clip?"far-clip":"far-no-clip");
            failures+=raster_case(device,target,staging,rtv,outside,state,name,!clip);
            cases++;
            device->RSSetState(nullptr);
            state->Release();
        }
        const D3D10_VIEWPORT restricted={0,0,64,32,0.25f,0.75f};
        D3D10_RASTERIZER_DESC unclipped={};
        unclipped.FillMode=D3D10_FILL_SOLID;
        unclipped.CullMode=D3D10_CULL_NONE;
        ID3D10RasterizerState *unclipped_state=nullptr;
        CHECK(device->CreateRasterizerState(&unclipped,&unclipped_state));
        device->RSSetViewports(1,&restricted);
        device->OMSetRenderTargets(1,&rtv,dsv);
        device->OMSetDepthStencilState(equal_depth,0);
        for(int match=0;match<2;match++){
            const FLOAT far_depth=match?restricted.MaxDepth:1.0f;
            const FLOAT near_depth=match?restricted.MinDepth:0.0f;
            if(match){
                // Put a small render target on the graphics context immediately
                // before clearing the larger depth surface.
                const D3D10_VIEWPORT small_viewport={0,0,16,16,0,1};
                const UINT stride=32,offset=0;
                device->OMSetDepthStencilState(saved_depth,saved_ref);
                device->OMSetRenderTargets(1,&small_view,nullptr);
                device->RSSetViewports(1,&small_viewport);
                device->RSSetState(nullptr);
                device->IASetVertexBuffers(0,1,&original,&stride,&offset);
                device->Draw(3,0);
                CHECK(device->GetDeviceRemovedReason());
                device->OMSetRenderTargets(1,&rtv,dsv);
                device->OMSetDepthStencilState(equal_depth,0);
                device->RSSetViewports(1,&restricted);
            }
            device->ClearDepthStencilView(dsv,D3D10_CLEAR_DEPTH,near_plane?near_depth:far_depth,0);
            const char *name=near_plane?(match?"near-viewport-clamp":"near-unit-clamp"):
                                         (match?"far-viewport-clamp":"far-unit-clamp");
            failures+=raster_case(device,target,staging,rtv,outside,unclipped_state,name,match);
            cases++;
        }
        if(near_plane){
            device->ClearDepthStencilView(dsv,D3D10_CLEAR_DEPTH,restricted.MinDepth,0);
            failures+=raster_case(device,target,staging,rtv,original,unclipped_state,
                                  "in-range-near-boundary",1);
            cases++;
            device->ClearDepthStencilView(dsv,D3D10_CLEAR_DEPTH,restricted.MinDepth,0);
            failures+=raster_case(device,target,staging,rtv,outside,unclipped_state,
                                  "near-viewport-clamp-repeat",1);
            cases++;
        }
        device->RSSetState(nullptr);
        device->RSSetViewports(1,viewports);
        device->OMSetDepthStencilState(saved_depth,saved_ref);
        device->OMSetRenderTargets(1,&rtv,nullptr);
        unclipped_state->Release();
        outside->Release();
    }
    if(saved_depth)saved_depth->Release();
    // Verify each depth-only write through a subsequent color draw with EQUAL.
    ID3D10PixelShader *saved_ps=nullptr;
    device->PSGetShader(&saved_ps);
    const uint16_t indices[]={2,0,1};
    D3D10_BUFFER_DESC index_desc={};
    index_desc.ByteWidth=sizeof(indices);
    index_desc.Usage=D3D10_USAGE_IMMUTABLE;
    index_desc.BindFlags=D3D10_BIND_INDEX_BUFFER;
    const D3D10_SUBRESOURCE_DATA index_data={indices,0,0};
    ID3D10Buffer *index_buffer=nullptr;
    CHECK(device->CreateBuffer(&index_desc,&index_data,&index_buffer));
    device->IASetIndexBuffer(index_buffer,DXGI_FORMAT_R16_UINT,0);
    for(unsigned mode=0;mode<4;mode++){
        const bool indexed=(mode&1)!=0,fragment=(mode&2)!=0;
        device->PSSetShader(fragment?saved_ps:nullptr);
        device->OMSetRenderTargets(0,nullptr,dsv);
        device->OMSetDepthStencilState(nullptr,0);
        device->ClearDepthStencilView(dsv,D3D10_CLEAR_DEPTH,0.5f,0);
        const UINT stride=32,offset=0;
        device->IASetVertexBuffers(0,1,&original,&stride,&offset);
        device->RSSetState(nullptr);
        if(indexed)device->DrawIndexed(3,0,0);
        else device->Draw(3,0);
        const HRESULT depth_only_status=device->GetDeviceRemovedReason();
        printf("DepthOnlyDrawStatus indexed=%u fragment=%u status=%08lx\n",
               (unsigned)indexed,(unsigned)fragment,(unsigned long)depth_only_status);
        if(FAILED(depth_only_status)){failures++;cases++;break;}
        device->PSSetShader(saved_ps);
        device->OMSetRenderTargets(1,&rtv,dsv);
        device->OMSetDepthStencilState(equal_depth,0);
        char name[64];
        snprintf(name,sizeof(name),"depth-only-write-indexed%u-fragment%u",
                 (unsigned)indexed,(unsigned)fragment);
        failures+=raster_case(device,target,staging,rtv,original,nullptr,name,1);
        cases++;
    }
    device->IASetIndexBuffer(nullptr,DXGI_FORMAT_R16_UINT,0);
    index_buffer->Release();
    D3D10_DEPTH_STENCIL_DESC stencil_write=stencil_never;
    stencil_write.DepthEnable=FALSE;
    stencil_write.FrontFace.StencilPassOp=D3D10_STENCIL_OP_REPLACE;
    stencil_write.FrontFace.StencilFunc=D3D10_COMPARISON_ALWAYS;
    stencil_write.BackFace=stencil_write.FrontFace;
    ID3D10DepthStencilState *replace_stencil=nullptr,*equal_stencil=nullptr;
    CHECK(device->CreateDepthStencilState(&stencil_write,&replace_stencil));
    stencil_write.StencilWriteMask=0;
    stencil_write.FrontFace.StencilPassOp=D3D10_STENCIL_OP_KEEP;
    stencil_write.FrontFace.StencilFunc=D3D10_COMPARISON_EQUAL;
    stencil_write.BackFace=stencil_write.FrontFace;
    CHECK(device->CreateDepthStencilState(&stencil_write,&equal_stencil));
    const DXGI_FORMAT packed_formats[]={DXGI_FORMAT_D24_UNORM_S8_UINT,
                                        DXGI_FORMAT_D32_FLOAT_S8X24_UINT};
    for(DXGI_FORMAT format:packed_formats){
        depth_texture.Format=format;
        ID3D10Texture2D *packed=nullptr;
        ID3D10DepthStencilView *packed_view=nullptr;
        CHECK(device->CreateTexture2D(&depth_texture,nullptr,&packed));
        CHECK(device->CreateDepthStencilView(packed,nullptr,&packed_view));
        device->OMSetRenderTargets(0,nullptr,packed_view);
        device->ClearDepthStencilView(packed_view,D3D10_CLEAR_STENCIL,0,0);
        device->OMSetDepthStencilState(replace_stencil,0x5a);
        device->PSSetShader(nullptr);
        device->Draw(3,0);
        CHECK(device->GetDeviceRemovedReason());
        device->PSSetShader(saved_ps);
        device->OMSetRenderTargets(1,&rtv,packed_view);
        for(unsigned match=0;match<2;match++){
            device->OMSetDepthStencilState(equal_stencil,match?0x5a:0);
            char name[64];
            snprintf(name,sizeof(name),"stencil-only-format%u-match%u",(unsigned)format,match);
            failures+=raster_case(device,target,staging,rtv,original,nullptr,name,match);
            cases++;
        }
        device->OMSetRenderTargets(1,&rtv,nullptr);
        packed_view->Release();packed->Release();
    }
    equal_stencil->Release();replace_stencil->Release();
    HMODULE compiler=LoadLibraryExW(L"d3dcompiler_47.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(!compiler)return 1;
    FARPROC proc=GetProcAddress(compiler,"D3DCompile");
    decltype(&D3DCompile) compile=nullptr;
    static_assert(sizeof(proc)==sizeof(compile));
    memcpy(&compile,&proc,sizeof(compile));
    if(!compile){FreeLibrary(compiler);return 1;}
    const char clip_source[]="float4 ps(float4 p:SV_Position):SV_Target {"
                             "clip(p.x-32.0);return float4(1,0,0,1);}";
    ID3DBlob *clip_code=nullptr;
    CHECK(compile(clip_source,sizeof(clip_source)-1,nullptr,nullptr,nullptr,
                  "ps","ps_4_0",0,0,&clip_code,nullptr));
    ID3D10PixelShader *clip_ps=nullptr;
    CHECK(device->CreatePixelShader(clip_code->GetBufferPointer(),clip_code->GetBufferSize(),&clip_ps));
    clip_code->Release();
    const D3D10_RECT right_half={32,0,64,32};
    device->OMSetDepthStencilState(saved_depth,saved_ref);
    device->OMSetRenderTargets(1,&rtv,nullptr);
    device->PSSetShader(clip_ps);
    failures+=raster_case(device,target,staging,rtv,original,nullptr,
                          "color-clip-right-half",0,&right_half);
    const HRESULT color_clip_status=device->GetDeviceRemovedReason();
    printf("ColorClipStatus=%08lx\n",(unsigned long)color_clip_status);
    cases++;
    if(SUCCEEDED(color_clip_status)){
        device->OMSetRenderTargets(0,nullptr,dsv);
        device->OMSetDepthStencilState(nullptr,0);
        device->ClearDepthStencilView(dsv,D3D10_CLEAR_DEPTH,0.5f,0);
        device->PSSetShader(clip_ps);
        device->Draw(3,0);
        const HRESULT clip_status=device->GetDeviceRemovedReason();
        printf("DepthOnlyClipStatus=%08lx\n",(unsigned long)clip_status);
        if(SUCCEEDED(clip_status)){
            device->PSSetShader(saved_ps);
            device->OMSetRenderTargets(1,&rtv,dsv);
            device->OMSetDepthStencilState(equal_depth,0);
            failures+=raster_case(device,target,staging,rtv,original,nullptr,
                                  "depth-only-clip-right-half",0,&right_half);
        }else failures++;
        cases++;
    }
    clip_ps->Release();
    const char depth_source[]="float ps():SV_Depth { return 0.25; }";
    ID3DBlob *depth_code=nullptr;
    CHECK(compile(depth_source,sizeof(depth_source)-1,nullptr,nullptr,nullptr,
                  "ps","ps_4_0",0,0,&depth_code,nullptr));
    ID3D10PixelShader *depth_ps=nullptr;
    CHECK(device->CreatePixelShader(depth_code->GetBufferPointer(),depth_code->GetBufferSize(),&depth_ps));
    depth_code->Release();FreeLibrary(compiler);
    device->OMSetRenderTargets(0,nullptr,dsv);
    device->OMSetDepthStencilState(nullptr,0);
    device->ClearDepthStencilView(dsv,D3D10_CLEAR_DEPTH,0.5f,0);
    device->PSSetShader(depth_ps);
    // The interpolated depth fails LESS against 0.5; the shader output passes.
    const float far_vertices[][8]={{-1,-1,0.75f,1,1,0,0,1},
        {-1,3,0.75f,1,1,0,0,1},{3,-1,0.75f,1,1,0,0,1}};
    ID3D10Buffer *far_buffer=nullptr;
    initial.pSysMem=far_vertices;
    CHECK(device->CreateBuffer(&bd,&initial,&far_buffer));
    const UINT far_stride=sizeof(far_vertices[0]),far_offset=0;
    device->IASetVertexBuffers(0,1,&far_buffer,&far_stride,&far_offset);
    device->Draw(3,0);
    const HRESULT depth_status=device->GetDeviceRemovedReason();
    printf("ExplicitDepthStatus=%08lx\n",(unsigned long)depth_status);
    if(SUCCEEDED(depth_status)){
        device->PSSetShader(saved_ps);
        device->OMSetRenderTargets(1,&rtv,dsv);
        device->OMSetDepthStencilState(equal_depth,0);
        failures+=raster_case(device,target,staging,rtv,far_buffer,nullptr,
                              "explicit-depth-reject-interpolated",0);
        cases++;
        const D3D10_VIEWPORT quarter={0,0,64,32,0.25f,0.25f};
        device->RSSetViewports(1,&quarter);
        failures+=raster_case(device,target,staging,rtv,original,nullptr,
                              "explicit-depth-accept-quarter",1);
    }else failures++;
    cases++;
    device->RSSetViewports(1,viewports);
    device->PSSetShader(saved_ps);
    depth_ps->Release();far_buffer->Release();

    device->OMSetDepthStencilState(saved_depth,saved_ref);
    device->OMSetRenderTargets(1,&rtv,nullptr);
    if(saved_ps)saved_ps->Release();
    small_view->Release();small_target->Release();
    equal_depth->Release();dsv->Release();zs->Release();
    reversed->Release();inner->Release();
    printf("Raster matrix cases=%u failures=%u\n",cases,failures);return failures?1:0;
}
#endif
#ifdef OSVGPU_CBUF_MATRIX
static int cbuf_pixels(ID3D10Device *device,ID3D10Texture2D *target,
    ID3D10Texture2D *staging,ID3D10RenderTargetView *rtv,const char *name,uint32_t expected)
{
    const FLOAT blue[4]={0,0,1,1};device->ClearRenderTargetView(rtv,blue);device->Draw(3,0);
    CHECK(device->GetDeviceRemovedReason());device->CopyResource(staging,target);device->Flush();
    D3D10_MAPPED_TEXTURE2D mapped={};CHECK(staging->Map(0,D3D10_MAP_READ,0,&mapped));
    unsigned bad=0;
    for(unsigned y=0;y<32;y++)for(unsigned x=0;x<64;x++){
        uint32_t pixel=((const uint32_t *)((const char *)mapped.pData+y*mapped.RowPitch))[x];
        if(pixel!=expected){if(bad<4)printf("CBMismatch %s x=%u y=%u got=%08x expected=%08x\n",name,x,y,pixel,expected);bad++;}
    }
    staging->Unmap(0);printf("CBCase=%s expected=%08x pixels=2048 errors=%u\n",name,expected,bad);
    return bad?1:0;
}
static int cbuf_matrix(ID3D10Device *device,ID3D10Texture2D *target,
    ID3D10Texture2D *staging,ID3D10RenderTargetView *rtv)
{
    float vertex_constants[12]={0};float pixel_constants[4]={1,0,0,1};
    ID3D10Buffer *vscb=nullptr,*pscb=nullptr;
    D3D10_BUFFER_DESC bd={};bd.ByteWidth=sizeof(vertex_constants);
    bd.Usage=D3D10_USAGE_DEFAULT;bd.BindFlags=D3D10_BIND_CONSTANT_BUFFER;
    D3D10_SUBRESOURCE_DATA initial={vertex_constants,0,0};
    CHECK(device->CreateBuffer(&bd,&initial,&vscb));
    bd.ByteWidth=sizeof(pixel_constants);initial.pSysMem=pixel_constants;
    CHECK(device->CreateBuffer(&bd,&initial,&pscb));
    device->VSSetConstantBuffers(3,1,&vscb);device->PSSetConstantBuffers(1,1,&pscb);
    unsigned failures=0;
    failures+=cbuf_pixels(device,target,staging,rtv,"bound-red",0xff0000ff);
    pixel_constants[0]=0;pixel_constants[1]=1;
    device->UpdateSubresource(pscb,0,nullptr,pixel_constants,0,0);
    failures+=cbuf_pixels(device,target,staging,rtv,"updated-green",0xff00ff00);
    ID3D10Buffer *empty=nullptr;device->PSSetConstantBuffers(1,1,&empty);
    failures+=cbuf_pixels(device,target,staging,rtv,"unbound-ps-zero",0);
    device->PSSetConstantBuffers(1,1,&pscb);vertex_constants[8]=4;
    device->UpdateSubresource(vscb,0,nullptr,vertex_constants,0,0);
    failures+=cbuf_pixels(device,target,staging,rtv,"updated-vs-clips",0xffff0000);
    device->VSSetConstantBuffers(3,1,&empty);
    failures+=cbuf_pixels(device,target,staging,rtv,"unbound-vs-zero",0xff00ff00);
    vertex_constants[8]=0;pixel_constants[0]=1;pixel_constants[1]=0;
    device->UpdateSubresource(vscb,0,nullptr,vertex_constants,0,0);
    device->UpdateSubresource(pscb,0,nullptr,pixel_constants,0,0);
    device->VSSetConstantBuffers(3,1,&vscb);
    failures+=cbuf_pixels(device,target,staging,rtv,"rebound-red",0xff0000ff);
    device->VSSetConstantBuffers(3,1,&empty);device->PSSetConstantBuffers(1,1,&empty);
    vscb->Release();pscb->Release();printf("CB matrix cases=6 failures=%u\n",failures);
    return failures?1:0;
}
#endif
int wmain(int argc,wchar_t **argv)
{
    setvbuf(stdout,nullptr,_IONBF,0);
    const bool warp=argc==4 && wcscmp(argv[3],L"--warp")==0;
    const bool scissor=argc==4 && wcscmp(argv[3],L"--scissor")==0;
    if(argc!=3 && !warp && !scissor){fprintf(stderr,"usage: draw-test colour.vs.dxbc colour.ps.dxbc [--warp]\n");return 2;}
    UINT vs_bytes=0,ps_bytes=0;void *vs_code=load(argv[1],&vs_bytes),*ps_code=load(argv[2],&ps_bytes);
    if(!vs_code || !ps_code)return 2;
    IDXGIFactory *factory=nullptr;IDXGIAdapter *adapter=nullptr;
    if(!warp){
        CHECK(CreateDXGIFactory(__uuidof(IDXGIFactory),(void **)&factory));
        for(UINT i=0;;i++){
            IDXGIAdapter *candidate=nullptr;HRESULT hr=factory->EnumAdapters(i,&candidate);
            if(hr==DXGI_ERROR_NOT_FOUND)break;if(FAILED(hr))return 1;
            DXGI_ADAPTER_DESC desc={};candidate->GetDesc(&desc);
            if(desc.VendorId==0x10de && desc.DeviceId==0x26b1){adapter=candidate;break;}
            candidate->Release();
        }
        if(!adapter){fprintf(stderr,"target adapter absent\n");return 1;}
    }
    ID3D10Device *device=nullptr;
    CHECK(D3D10CreateDevice(adapter,warp?D3D10_DRIVER_TYPE_WARP:D3D10_DRIVER_TYPE_HARDWARE,nullptr,
        D3D10_CREATE_DEVICE_SINGLETHREADED,D3D10_SDK_VERSION,&device));
    ID3D10VertexShader *vs=nullptr;ID3D10PixelShader *ps=nullptr;ID3D10InputLayout *layout=nullptr;
    CHECK(device->CreateVertexShader(vs_code,vs_bytes,&vs));
    CHECK(device->CreatePixelShader(ps_code,ps_bytes,&ps));
    D3D10_INPUT_ELEMENT_DESC elements[]={
        {"POSITION",0,DXGI_FORMAT_R32G32B32A32_FLOAT,0,0,D3D10_INPUT_PER_VERTEX_DATA,0},
        {"COLOR",0,DXGI_FORMAT_R32G32B32A32_FLOAT,0,16,D3D10_INPUT_PER_VERTEX_DATA,0}};
    CHECK(device->CreateInputLayout(elements,2,vs_code,vs_bytes,&layout));
    // Oversized triangle covers the target, with uniform red interpolants.
    const float vertices[][8]={{-1,-1,0,1,1,0,0,1},{-1,3,0,1,1,0,0,1},{3,-1,0,1,1,0,0,1}};
    D3D10_BUFFER_DESC bd={};bd.ByteWidth=sizeof(vertices);bd.Usage=D3D10_USAGE_IMMUTABLE;
    bd.BindFlags=D3D10_BIND_VERTEX_BUFFER;D3D10_SUBRESOURCE_DATA initial={vertices,0,0};
    ID3D10Buffer *buffer=nullptr;CHECK(device->CreateBuffer(&bd,&initial,&buffer));
    ID3D10Texture2D *target=nullptr,*staging=nullptr;ID3D10RenderTargetView *rtv=nullptr;
    D3D10_TEXTURE2D_DESC td={};td.Width=64;td.Height=scissor?64:32;td.MipLevels=td.ArraySize=1;
    td.Format=DXGI_FORMAT_R8G8B8A8_UNORM;td.SampleDesc.Count=1;
    td.Usage=D3D10_USAGE_DEFAULT;td.BindFlags=D3D10_BIND_RENDER_TARGET;
    CHECK(device->CreateTexture2D(&td,nullptr,&target));
    CHECK(device->CreateRenderTargetView(target,nullptr,&rtv));
    td.Usage=D3D10_USAGE_STAGING;td.BindFlags=0;td.CPUAccessFlags=D3D10_CPU_ACCESS_READ;
    CHECK(device->CreateTexture2D(&td,nullptr,&staging));
    D3D10_DEPTH_STENCIL_DESC dd={};dd.DepthWriteMask=D3D10_DEPTH_WRITE_MASK_ZERO;
    dd.DepthFunc=D3D10_COMPARISON_ALWAYS;ID3D10DepthStencilState *depth=nullptr;
    CHECK(device->CreateDepthStencilState(&dd,&depth));
    D3D10_RASTERIZER_DESC rd={};rd.FillMode=D3D10_FILL_SOLID;rd.CullMode=D3D10_CULL_NONE;
    rd.DepthClipEnable=TRUE;ID3D10RasterizerState *raster=nullptr;
    CHECK(device->CreateRasterizerState(&rd,&raster));
    D3D10_VIEWPORT viewport={0,0,64,scissor?64u:32u,0,1};UINT stride=32,offset=0;
    // Exercise the empty stream-output reset used during pipeline restoration.
    device->SetPredication(nullptr,FALSE);
    device->SOSetTargets(0,nullptr,nullptr);
    CHECK(device->GetDeviceRemovedReason());
    device->OMSetRenderTargets(1,&rtv,nullptr);device->OMSetDepthStencilState(depth,0);
    device->OMSetBlendState(nullptr,nullptr,UINT_MAX);device->RSSetState(raster);
    device->RSSetViewports(1,&viewport);device->IASetInputLayout(layout);
    device->IASetVertexBuffers(0,1,&buffer,&stride,&offset);
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    device->VSSetShader(vs);device->PSSetShader(ps);device->GSSetShader(nullptr);
#ifdef OSVGPU_CBUF_MATRIX
    int matrix_result=cbuf_matrix(device,target,staging,rtv);
    raster->Release();depth->Release();staging->Release();rtv->Release();target->Release();
    buffer->Release();layout->Release();ps->Release();vs->Release();device->Release();
    if(adapter)adapter->Release();
    if(factory)factory->Release();HeapFree(GetProcessHeap(),0,vs_code);HeapFree(GetProcessHeap(),0,ps_code);
    return matrix_result;
#elif defined(OSVGPU_RASTER_MATRIX)
    const DXGI_FORMAT depth_formats[]={DXGI_FORMAT_D16_UNORM,DXGI_FORMAT_D24_UNORM_S8_UINT,
        DXGI_FORMAT_D32_FLOAT,DXGI_FORMAT_D32_FLOAT_S8X24_UINT};
    for(DXGI_FORMAT format:depth_formats){
        UINT single=0,multi=0;
        CHECK(device->CheckMultisampleQualityLevels(format,1,&single));
        CHECK(device->CheckMultisampleQualityLevels(format,2,&multi));
        printf("DepthSampleQuality format=%u single=%u two=%u\n",(unsigned)format,single,multi);
        if(single!=1 || (!warp && multi!=0))return 1;
    }
    int matrix_result=raster_matrix(device,target,staging,rtv,buffer);
    if(!matrix_result)matrix_result=bias_matrix(device,target,staging,rtv);
    raster->Release();depth->Release();staging->Release();rtv->Release();target->Release();
    buffer->Release();layout->Release();ps->Release();vs->Release();device->Release();
    if(adapter)adapter->Release();
    if(factory)factory->Release();HeapFree(GetProcessHeap(),0,vs_code);HeapFree(GetProcessHeap(),0,ps_code);
    return matrix_result;
#else
    if(scissor){
        const D3D10_RECT rect={12,10,44,38};
        D3D10_RASTERIZER_DESC scoped=rd;scoped.ScissorEnable=TRUE;
        ID3D10RasterizerState *state=nullptr;
        CHECK(device->CreateRasterizerState(&scoped,&state));
        device->RSSetState(state);device->RSSetScissorRects(1,&rect);
        const FLOAT blue[4]={0,0,1,1};device->ClearRenderTargetView(rtv,blue);
        device->Draw(3,0);CHECK(device->GetDeviceRemovedReason());
        device->CopyResource(staging,target);device->Flush();
        D3D10_MAPPED_TEXTURE2D mapped={};CHECK(staging->Map(0,D3D10_MAP_READ,0,&mapped));
        unsigned errors=0,inside_count=0,outside_count=0;
        for(UINT y=0;y<64;++y)for(UINT x=0;x<64;++x){
            const uint32_t pixel=((const uint32_t *)((const BYTE *)mapped.pData+y*mapped.RowPitch))[x];
            const bool inside=x>=12 && x<44 && y>=10 && y<38;
            const uint32_t expected=inside?0xff0000ffu:0xffff0000u;
            inside_count+=inside;outside_count+=!inside;
            if(pixel!=expected){if(errors<8)printf("Scissor mismatch x=%u y=%u got=%08x expected=%08x\n",x,y,pixel,expected);++errors;}
        }
        staging->Unmap(0);
        printf("Scissor64 inside=%u outside=%u errors=%u row_pitch=%u\n",inside_count,outside_count,errors,mapped.RowPitch);
        state->Release();raster->Release();depth->Release();staging->Release();rtv->Release();target->Release();
        buffer->Release();layout->Release();ps->Release();vs->Release();device->Release();
        if(adapter)adapter->Release();if(factory)factory->Release();
        HeapFree(GetProcessHeap(),0,vs_code);HeapFree(GetProcessHeap(),0,ps_code);
        return errors?1:0;
    }
    const FLOAT blue[4]={0,0,1,1};device->ClearRenderTargetView(rtv,blue);
    puts("Draw begin");device->Draw(3,0);puts("Draw returned");
    CHECK(device->GetDeviceRemovedReason());
    device->CopyResource(staging,target);device->Flush();
    D3D10_MAPPED_TEXTURE2D mapped={};CHECK(staging->Map(0,D3D10_MAP_READ,0,&mapped));
    unsigned bad=0;
    for(unsigned y=0;y<32;y++)for(unsigned x=0;x<64;x++){
        uint32_t pixel=((const uint32_t *)((const char *)mapped.pData+y*mapped.RowPitch))[x];
        if(pixel!=0xff0000ff){if(bad<8)printf("Mismatch x=%u y=%u got=%08x\n",x,y,pixel);bad++;}
    }
    staging->Unmap(0);printf("GPU shader readback: pixels=2048 mismatches=%u\n",bad);
    raster->Release();depth->Release();staging->Release();rtv->Release();target->Release();
    buffer->Release();layout->Release();ps->Release();vs->Release();device->Release();
    if(adapter)adapter->Release();
    if(factory)factory->Release();HeapFree(GetProcessHeap(),0,vs_code);HeapFree(GetProcessHeap(),0,ps_code);
    return bad?1:0;
#endif
}
