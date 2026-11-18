// Software reference for D3D10 nonindexed SV_VertexID semantics.
#include <windows.h>
#include <d3d10.h>
#include <d3dcompiler.h>
#include <stdio.h>
#include <string.h>
#include "osvgpu_test_adapter.hpp"
#define CHECK(x) do { HRESULT hr=(x); if(FAILED(hr)){printf("%s: %08lx\n",#x,(unsigned long)hr);return 1;} }while(0)
// WARP reference269 established that indexed SV_VertexID is the raw index,
// excluding BaseVertexLocation; verify that independently of vertex fetch.
static int indexed_reference(ID3D10Device *d, ID3D10Buffer *vb,
    ID3D10RenderTargetView *rtv, ID3D10Texture2D *target, ID3D10Texture2D *staging, bool single_instance)
{
    float positions[20][4]={};
    const float triangle[3][4]={{-1,-1,0,1},{-1,3,0,1},{3,-1,0,1}};
    memcpy(positions+4,triangle,sizeof(triangle));
    d->UpdateSubresource(vb,0,nullptr,positions,0,0);
    const INT bases[]={0,4,-3};
    const UINT widths[]={2,4};
    for(UINT bytes: widths) for(INT base: bases) {
        BYTE data[64]={};
        // Two skipped elements in the binding and two in DrawIndexed.
        for(UINT i=0;i<3;i++) {
            UINT value=4u+i-base;
            if(bytes==2){WORD v=(WORD)value;memcpy(data+(4+i)*bytes,&v,2);}
            else memcpy(data+(4+i)*bytes,&value,4);
        }
        D3D10_BUFFER_DESC bd={};bd.ByteWidth=sizeof(data);bd.Usage=D3D10_USAGE_IMMUTABLE;
        bd.BindFlags=D3D10_BIND_INDEX_BUFFER;D3D10_SUBRESOURCE_DATA initial={data,0,0};
        ID3D10Buffer *ib=nullptr;CHECK(d->CreateBuffer(&bd,&initial,&ib));
        d->IASetIndexBuffer(ib,bytes==2?DXGI_FORMAT_R16_UINT:DXGI_FORMAT_R32_UINT,2*bytes);
        const float clear[4]={1,1,1,1};d->ClearRenderTargetView(rtv,clear);
        if(single_instance)d->DrawIndexedInstanced(3,1,2,base,0);
        else d->DrawIndexed(3,2,base);
        CHECK(d->GetDeviceRemovedReason());
        d->CopyResource(staging,target);D3D10_MAPPED_TEXTURE2D map={};
        CHECK(staging->Map(0,D3D10_MAP_READ,0,&map));
        BYTE pixels[16];memcpy(pixels,map.pData,sizeof(pixels));staging->Unmap(0);
        for(UINT i=0;i<4;i++) {
            const BYTE *p=pixels+4*i;
            printf("Indexed bits=%u bindOffset=%u firstIndex=2 base=%d pixel=%u id=%u bg=%u alpha=%u\n",
                bytes*8,bytes*2,base,i,(UINT)p[0]+((UINT)p[1]<<8),(UINT)p[2],(UINT)p[3]);
            if((UINT)p[0]+((UINT)p[1]<<8)!=(UINT)(4-base) || p[2]!=170 || p[3]!=255)return 2;
        }
        d->IASetIndexBuffer(nullptr,DXGI_FORMAT_UNKNOWN,0);ib->Release();
    }
    printf("Indexed matrix cases=6 entrypoint=%s passed\n",single_instance?"DrawIndexedInstanced":"DrawIndexed");
    return 0;
}
static int multi_instance_reference(ID3D10Device *d, ID3D10Buffer *vb,
    ID3D10RenderTargetView *rtv, ID3D10Texture2D *target, ID3D10Texture2D *staging, bool check_id)
{
    const float vertices[20][4]={{-1,-1,0,1},{-1,3,0,1},{1.5f,-1,0,1}};
    d->UpdateSubresource(vb,0,nullptr,vertices,0,0);
    const WORD indices[]={0,1,2};
    D3D10_BUFFER_DESC bd={};bd.ByteWidth=sizeof(indices);bd.Usage=D3D10_USAGE_IMMUTABLE;
    bd.BindFlags=D3D10_BIND_INDEX_BUFFER;
    D3D10_SUBRESOURCE_DATA initial={indices,0,0};
    ID3D10Buffer *ib=nullptr;CHECK(d->CreateBuffer(&bd,&initial,&ib));
    d->IASetIndexBuffer(ib,DXGI_FORMAT_R16_UINT,0);
    D3D10_BLEND_DESC blend={};
    blend.BlendEnable[0]=TRUE;
    blend.SrcBlend=blend.DestBlend=blend.SrcBlendAlpha=blend.DestBlendAlpha=D3D10_BLEND_ONE;
    blend.BlendOp=blend.BlendOpAlpha=D3D10_BLEND_OP_ADD;
    blend.RenderTargetWriteMask[0]=D3D10_COLOR_WRITE_ENABLE_BLUE | D3D10_COLOR_WRITE_ENABLE_RED;
    ID3D10BlendState *state=nullptr;CHECK(d->CreateBlendState(&blend,&state));
    d->OMSetBlendState(state,nullptr,~0u);
    const UINT start=check_id?2:0;
    const UINT width=check_id?20:18;
    for(unsigned indexed=0;indexed<2;indexed++){
        const float clear[4]={};
        d->ClearRenderTargetView(rtv,clear);
        if(indexed)d->DrawIndexedInstanced(3,35,0,0,start);
        else d->DrawInstanced(3,35,0,start);
        CHECK(d->GetDeviceRemovedReason());
        d->CopyResource(staging,target);
        D3D10_MAPPED_TEXTURE2D map={};CHECK(staging->Map(0,D3D10_MAP_READ,0,&map));
        BYTE pixels[20*4];memcpy(pixels,map.pData,width*4);staging->Unmap(0);
        for(unsigned x=0;x<width;x++){
            const unsigned expected=x<start?0:x==width-1?1:2;
            const unsigned red=!check_id || !expected?0:expected==1?35:4*(x-start)+3;
            if(pixels[x*4+2]!=expected || pixels[x*4]!=red){
                printf("Instances indexed=%u pixel=%u blue=%u expected=%u red=%u expected-red=%u\n",indexed,x,pixels[x*4+2],expected,pixels[x*4],red);
                return 2;
            }
        }
        printf("Instances indexed=%u count=35 divisor=2 start=%u exact pixels=%u\n",indexed,start,width);
    }
    d->IASetIndexBuffer(nullptr,DXGI_FORMAT_UNKNOWN,0);
    d->OMSetBlendState(nullptr,nullptr,~0u);
    state->Release();ib->Release();
    return 0;
}
static int depth_reference(ID3D10Device *d, ID3D10Buffer *vb,
    ID3D10RenderTargetView *rtv, ID3D10Texture2D *target, ID3D10Texture2D *staging,
    DXGI_FORMAT format)
{
    ID3D10ShaderResourceView *color_srv=nullptr;
    CHECK(d->CreateShaderResourceView(target,nullptr,&color_srv));
    color_srv->Release();
    D3D10_TEXTURE2D_DESC desc={};
    target->GetDesc(&desc);
    desc.Format=format;
    desc.BindFlags=D3D10_BIND_DEPTH_STENCIL;
    ID3D10Texture2D *zs=nullptr;CHECK(d->CreateTexture2D(&desc,nullptr,&zs));
    ID3D10DepthStencilView *view=nullptr;CHECK(d->CreateDepthStencilView(zs,nullptr,&view));
    d->OMSetRenderTargets(1,&rtv,view);
    struct Case { float clear, first, second; bool write; D3D10_COMPARISON_FUNC compare; UINT blue; };
    const Case cases[]={
        {1,.25f,.75f,true,D3D10_COMPARISON_LESS,0},
        {1,.75f,.25f,true,D3D10_COMPARISON_LESS,0},
        {1,.25f,.75f,false,D3D10_COMPARISON_LESS,255},
        {.125f,.25f,.75f,true,D3D10_COMPARISON_LESS,128},
        {0,.75f,.25f,true,D3D10_COMPARISON_GREATER,255},
    };
    const WORD indices[]={0,1,2,3,4,5};
    D3D10_BUFFER_DESC index_desc={};
    index_desc.ByteWidth=sizeof(indices);
    index_desc.Usage=D3D10_USAGE_IMMUTABLE;
    index_desc.BindFlags=D3D10_BIND_INDEX_BUFFER;
    D3D10_SUBRESOURCE_DATA initial={indices,0,0};
    ID3D10Buffer *ib=nullptr;CHECK(d->CreateBuffer(&index_desc,&initial,&ib));
    d->IASetIndexBuffer(ib,DXGI_FORMAT_R16_UINT,0);
    for(unsigned indexed=0;indexed<2;indexed++)for(unsigned i=0;i<sizeof(cases)/sizeof(cases[0]);i++){
        const Case &c=cases[i];
        D3D10_DEPTH_STENCIL_DESC state_desc={};
        state_desc.DepthEnable=TRUE;
        state_desc.DepthWriteMask=c.write?D3D10_DEPTH_WRITE_MASK_ALL:D3D10_DEPTH_WRITE_MASK_ZERO;
        state_desc.DepthFunc=c.compare;
        ID3D10DepthStencilState *state=nullptr;CHECK(d->CreateDepthStencilState(&state_desc,&state));
        d->OMSetDepthStencilState(state,0);
        const float clear[4]={0,0,128.0f/255.0f,1};
        d->ClearRenderTargetView(rtv,clear);
        if (format == DXGI_FORMAT_D24_UNORM_S8_UINT ||
            format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT) {
            d->ClearDepthStencilView(view,D3D10_CLEAR_DEPTH|D3D10_CLEAR_STENCIL,c.clear,0x87);
            d->ClearDepthStencilView(view,D3D10_CLEAR_STENCIL,0,0x39);
        } else {
            d->ClearDepthStencilView(view,D3D10_CLEAR_DEPTH,c.clear,0);
        }
        float vertices[20][4]={{-1,-1,c.first,1},{-1,3,c.first,1},{3,-1,c.first,1},
                               {-1,-1,c.second,1},{-1,3,c.second,1},{3,-1,c.second,1}};
        d->UpdateSubresource(vb,0,nullptr,vertices,0,0);
        if(indexed){
            d->DrawIndexed(3,0,0);
            d->DrawIndexed(3,3,0);
        }else{
            d->Draw(3,0);
            d->Draw(3,3);
        }
        CHECK(d->GetDeviceRemovedReason());
        d->CopyResource(staging,target);
        D3D10_MAPPED_TEXTURE2D map={};CHECK(staging->Map(0,D3D10_MAP_READ,0,&map));
        BYTE pixels[16];memcpy(pixels,map.pData,sizeof(pixels));staging->Unmap(0);
        for(unsigned x=0;x<4;x++){
            if(pixels[x*4+2]!=c.blue){
                printf("Depth indexed=%u case=%u pixel=%u blue=%u expected=%u\n",indexed,i,x,pixels[x*4+2],c.blue);
                return 2;
            }
        }
        printf("Depth indexed=%u case=%u exact pixels=4 blue=%u\n",indexed,i,c.blue);
        d->OMSetDepthStencilState(nullptr,0);
        state->Release();
    }
    d->OMSetRenderTargets(1,&rtv,nullptr);
    d->IASetIndexBuffer(nullptr,DXGI_FORMAT_UNKNOWN,0);
    ib->Release();view->Release();zs->Release();
    return 0;
}
static int stencil_reference(ID3D10Device *d, ID3D10Buffer *vb,
    ID3D10RenderTargetView *rtv, ID3D10Texture2D *target, ID3D10Texture2D *staging,
    DXGI_FORMAT format)
{
    D3D10_TEXTURE2D_DESC desc={};
    target->GetDesc(&desc);
    desc.Format=format;
    desc.BindFlags=D3D10_BIND_DEPTH_STENCIL;
    ID3D10Texture2D *zs=nullptr;CHECK(d->CreateTexture2D(&desc,nullptr,&zs));
    ID3D10DepthStencilView *view=nullptr;CHECK(d->CreateDepthStencilView(zs,nullptr,&view));
    d->OMSetRenderTargets(1,&rtv,view);

    D3D10_RASTERIZER_DESC raster_desc={};
    raster_desc.FillMode=D3D10_FILL_SOLID;
    raster_desc.CullMode=D3D10_CULL_NONE;
    raster_desc.DepthClipEnable=TRUE;
    ID3D10RasterizerState *raster=nullptr;
    CHECK(d->CreateRasterizerState(&raster_desc,&raster));
    d->RSSetState(raster);

    const WORD indices[]={0,1,2,0,2,1};
    D3D10_BUFFER_DESC index_desc={};
    index_desc.ByteWidth=sizeof(indices);
    index_desc.Usage=D3D10_USAGE_IMMUTABLE;
    index_desc.BindFlags=D3D10_BIND_INDEX_BUFFER;
    D3D10_SUBRESOURCE_DATA initial={indices,0,0};
    ID3D10Buffer *ib=nullptr;CHECK(d->CreateBuffer(&index_desc,&initial,&ib));
    d->IASetIndexBuffer(ib,DXGI_FORMAT_R16_UINT,0);

    const D3D10_DEPTH_STENCILOP_DESC keep={
        D3D10_STENCIL_OP_KEEP,D3D10_STENCIL_OP_KEEP,D3D10_STENCIL_OP_KEEP,D3D10_COMPARISON_ALWAYS};
    const D3D10_DEPTH_STENCILOP_DESC replace={
        D3D10_STENCIL_OP_KEEP,D3D10_STENCIL_OP_KEEP,D3D10_STENCIL_OP_REPLACE,D3D10_COMPARISON_ALWAYS};
    const D3D10_DEPTH_STENCILOP_DESC fail_invert={
        D3D10_STENCIL_OP_INVERT,D3D10_STENCIL_OP_KEEP,D3D10_STENCIL_OP_KEEP,D3D10_COMPARISON_NEVER};
    const D3D10_DEPTH_STENCILOP_DESC depth_fail_increment={
        D3D10_STENCIL_OP_KEEP,D3D10_STENCIL_OP_INCR,D3D10_STENCIL_OP_KEEP,D3D10_COMPARISON_ALWAYS};
    struct Case {
        const char *name;
        UINT extra_clear;
        bool write, back, depth;
        D3D10_DEPTH_STENCILOP_DESC op;
        UINT write_mask, read_mask, equal, different;
    };
    const Case cases[]={
        {"combined clear",0,false,false,false,keep,0,255,0xa5,0xa4},
        {"depth clear preserves stencil",D3D10_CLEAR_DEPTH,false,false,false,keep,0,255,0xa5,0xa4},
        {"stencil clear",D3D10_CLEAR_STENCIL,false,false,false,keep,0,255,0x39,0xa5},
        {"front masked replace",0,true,false,false,replace,0x0f,255,0xac,0xa5},
        {"back masked replace",0,true,true,false,replace,0xf0,255,0x15,0xa5},
        {"stencil fail invert",0,true,false,false,fail_invert,255,255,0x5a,0xa5},
        {"depth fail increment",0,true,false,true,depth_fail_increment,255,255,0xa6,0xa5},
        {"read mask",0,false,false,false,keep,0,0x0f,0x35,0x34},
    };
    float vertices[20][4]={{-1,-1,.75f,1},{-1,3,.75f,1},{3,-1,.75f,1},
                           {-1,-1,.75f,1},{3,-1,.75f,1},{-1,3,.75f,1}};
    d->UpdateSubresource(vb,0,nullptr,vertices,0,0);
    auto draw=[&](bool indexed, bool back) {
        if(indexed) d->DrawIndexed(3,back?3:0,0);
        else d->Draw(3,back?3:0);
    };
    for(unsigned indexed=0;indexed<2;++indexed) for(const Case &c:cases){
        d->ClearDepthStencilView(view,D3D10_CLEAR_DEPTH|D3D10_CLEAR_STENCIL,.25f,0xa5);
        if(c.extra_clear) d->ClearDepthStencilView(view,c.extra_clear,.5f,0x39);
        D3D10_DEPTH_STENCIL_DESC state={};
        state.DepthFunc=D3D10_COMPARISON_LESS;
        state.DepthWriteMask=D3D10_DEPTH_WRITE_MASK_ZERO;
        state.StencilEnable=TRUE;
        if(c.write){
            state.DepthEnable=c.depth;
            state.StencilReadMask=255;
            state.StencilWriteMask=(UINT8)c.write_mask;
            state.FrontFace=c.back?keep:c.op;
            state.BackFace=c.back?c.op:keep;
            ID3D10DepthStencilState *writer=nullptr;CHECK(d->CreateDepthStencilState(&state,&writer));
            d->OMSetDepthStencilState(writer,0x1c);
            draw(indexed,c.back);
            writer->Release();
        }
        state.DepthEnable=FALSE;
        state.StencilReadMask=(UINT8)c.read_mask;
        state.StencilWriteMask=0;
        state.FrontFace=state.BackFace=keep;
        state.FrontFace.StencilFunc=state.BackFace.StencilFunc=D3D10_COMPARISON_EQUAL;
        ID3D10DepthStencilState *reader=nullptr;CHECK(d->CreateDepthStencilState(&state,&reader));
        for(unsigned mismatch=0;mismatch<2;++mismatch){
            const float clear[]={0.f,0.f,128.f/255.f,1.f};
            d->ClearRenderTargetView(rtv,clear);
            d->OMSetDepthStencilState(reader,mismatch?c.different:c.equal);
            draw(indexed,false);
            CHECK(d->GetDeviceRemovedReason());
            d->CopyResource(staging,target);
            D3D10_MAPPED_TEXTURE2D map={};CHECK(staging->Map(0,D3D10_MAP_READ,0,&map));
            BYTE pixels[16];memcpy(pixels,map.pData,sizeof(pixels));staging->Unmap(0);
            unsigned expected=mismatch?128:255;
            for(unsigned x=0;x<4;++x) if(pixels[x*4+2]!=expected){
                printf("Stencil indexed=%u %s mismatch=%u pixel=%u got=%u expected=%u\n",
                    indexed,c.name,mismatch,x,pixels[x*4+2],expected);
                return 2;
            }
        }
        printf("Stencil indexed=%u %s exact pixels=8\n",indexed,c.name);
        reader->Release();
    }
    d->OMSetDepthStencilState(nullptr,0);
    d->OMSetRenderTargets(1,&rtv,nullptr);
    d->RSSetState(nullptr);
    d->IASetIndexBuffer(nullptr,DXGI_FORMAT_UNKNOWN,0);
    ib->Release();raster->Release();view->Release();zs->Release();
    return 0;
}
#include "osvgpu_d3d10_sint16_probe.inc"
int main(int argc,char **argv)
{
    const bool depth16=argc==2 && (!strcmp(argv[1],"--depth16-hardware") || !strcmp(argv[1],"--depth16-warp"));
    const bool depth24=argc==2 && (!strcmp(argv[1],"--depth24-hardware") || !strcmp(argv[1],"--depth24-warp"));
    const bool stencil=argc==2 && (!strcmp(argv[1],"--stencil-hardware") || !strcmp(argv[1],"--stencil-warp"));
    const bool stencil32=argc==2 && (!strcmp(argv[1],"--stencil32-hardware") || !strcmp(argv[1],"--stencil32-warp"));
    const bool depth_probe=stencil || stencil32 || depth16 || depth24 || (argc==2 && (!strcmp(argv[1],"--depth-hardware") || !strcmp(argv[1],"--depth-warp")));
    const bool instance_id=argc==2 && (!strcmp(argv[1],"--instance-id-hardware") || !strcmp(argv[1],"--instance-id-warp"));
    const bool multi=instance_id || (argc==2 && (!strcmp(argv[1],"--multi-instance-hardware") || !strcmp(argv[1],"--multi-instance-warp")));
    const bool single_instance=argc==2 && (!strcmp(argv[1],"--single-instance-hardware") || !strcmp(argv[1],"--single-instance-warp"));
    const bool sint16=argc==2 && (!strcmp(argv[1],"--sint16-hardware") || !strcmp(argv[1],"--sint16-warp"));
    const bool indexed=single_instance || (argc==2 && (!strcmp(argv[1],"--indexed-hardware") || !strcmp(argv[1],"--indexed-warp")));
    const bool ids=depth_probe || multi || indexed || (argc==2 && (!strcmp(argv[1],"--ids-hardware") || !strcmp(argv[1],"--ids-warp")));
    const bool hardware=argc==2 && (!strcmp(argv[1],"--depth-hardware") || !strcmp(argv[1],"--depth16-hardware") || !strcmp(argv[1],"--depth24-hardware") || !strcmp(argv[1],"--stencil-hardware") || !strcmp(argv[1],"--stencil32-hardware") || !strcmp(argv[1],"--instance-id-hardware") || !strcmp(argv[1],"--multi-instance-hardware") || !strcmp(argv[1],"--single-instance-hardware") || !strcmp(argv[1],"--hardware") || !strcmp(argv[1],"--ids-hardware") || !strcmp(argv[1],"--indexed-hardware") || !strcmp(argv[1],"--sint16-hardware"));
    if(argc!=1 && !hardware && !ids && !sint16)return 1;
    HMODULE compiler=LoadLibraryExW(L"d3dcompiler_47.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(!compiler)return 1;
    decltype(&D3DCompile) compile=nullptr; FARPROC proc=GetProcAddress(compiler,"D3DCompile");
    static_assert(sizeof(proc)==sizeof(compile));memcpy(&compile,&proc,sizeof(compile));if(!compile)return 1;
    const char source[]=
        "struct V {float4 p:SV_Position; nointerpolation uint id:TEXCOORD0;};"
        "V vs(uint id:SV_VertexID){V o;o.p=float4(-0.75+id*0.5,0,0,1);o.id=id;return o;}"
        "float4 ps(V v):SV_Target{return float4(v.id/255.0,0,0,1);}";
    const char triangle[]=
        "struct V {float4 p:SV_Position;};"
        "V vs(uint id:SV_VertexID){V o;o.p=float4(4,4,0,1);"
        "if(id==0)o.p=float4(-1,-1,0,1);if(id==1)o.p=float4(-1,3,0,1);"
        "if(id==2)o.p=float4(3,-1,0,1);return o;}"
        "float4 ps(V v):SV_Target{return float4(1,0,0,1);}";
    const char id_shader[]=
        "struct V {float4 p:SV_Position; nointerpolation uint id:TEXCOORD0;};"
        "V vs(float4 p:POSITION,uint id:SV_VertexID){V o;o.p=p;o.id=id;return o;}"
        "float4 ps(V v):SV_Target{return float4((v.id&255)/255.0,((v.id>>8)&255)/255.0,170.0/255.0,1);}";
    const char instance_shader[]=
        "struct V {float4 p:SV_Position;nointerpolation uint id:TEXCOORD0;nointerpolation float b:TEXCOORD1;};"
        "V vs(float4 p:POSITION,float b:COLOR,uint id:SV_VertexID){V o;o.p=p;o.id=id;o.b=b;return o;}"
        "float4 ps(V v):SV_Target{return float4((v.id&255)/255.0,((v.id>>8)&255)/255.0,v.b,1);}";
    const char multi_shader[]=
        "float4 vs(float4 p:POSITION,float cell:COLOR):SV_Position {"
        "return float4(-1+(p.x+1+2*cell)/18,p.y,0,1);}"
        "float4 ps():SV_Target{return float4(0,0,1.0/255,0);}";
    const char instance_id_shader[]=
        "struct V {float4 p:SV_Position; nointerpolation uint id:TEXCOORD0;};"
        "V vs(float4 p:POSITION,float cell:COLOR,uint id:SV_InstanceID){"
        "V o;o.p=float4(-1+(p.x+1+2*cell)/20,p.y,0,1);o.id=id;return o;}"
        "float4 ps(V v):SV_Target{return float4((v.id+1)/255.0,0,1.0/255,0);}";
    const char depth_shader[]=
        "float4 vs(float4 p:POSITION):SV_Position{return p;}"
        "float4 ps(float4 p:SV_Position):SV_Target{return float4(0,0,p.z>0.5?1:0,1);}";
    const char sint16_shader[]=
        "struct V {float4 p:SV_Position; nointerpolation int2 s:TEXCOORD0;};"
        "V vs(float2 p:POSITION,int2 s:TEXCOORD0){V o;o.p=float4(p,0,1);o.s=s;return o;}"
        "float4 ps(V v):SV_Target{return float4((v.s.x+32768)/65535.0,(v.s.y+32768)/65535.0,v.s.x<0?1:0,v.s.y<0?1:0);}";
    const char *shader=depth_probe?depth_shader:sint16?sint16_shader:instance_id?instance_id_shader:multi?multi_shader:single_instance?instance_shader:ids?id_shader:hardware?triangle:source;
    ID3DBlob *vsCode=nullptr,*psCode=nullptr;
    CHECK(compile(shader,strlen(shader),nullptr,nullptr,nullptr,"vs","vs_4_0",0,0,&vsCode,nullptr));
    CHECK(compile(shader,strlen(shader),nullptr,nullptr,nullptr,"ps","ps_4_0",0,0,&psCode,nullptr));
    IDXGIAdapter *adapter=nullptr;
    if(hardware){
        IDXGIFactory *factory=nullptr;CHECK(CreateDXGIFactory(__uuidof(IDXGIFactory),(void **)&factory));
        for(UINT i=0;;i++){
            IDXGIAdapter *candidate=nullptr;if(factory->EnumAdapters(i,&candidate)==DXGI_ERROR_NOT_FOUND)break;
            DXGI_ADAPTER_DESC desc={};CHECK(candidate->GetDesc(&desc));
            if(desc.VendorId==0x10de && desc.DeviceId==0x26b1){adapter=candidate;break;}
            candidate->Release();
        }
        factory->Release();if(!adapter)return 1;
    }
    ID3D10Device *d=nullptr;CHECK(D3D10CreateDevice(adapter,hardware?D3D10_DRIVER_TYPE_HARDWARE:D3D10_DRIVER_TYPE_WARP,nullptr,0,D3D10_SDK_VERSION,&d));
    if(hardware && !osvgpu_test_adapter_identity(d,adapter))return 1;
    if(adapter)adapter->Release();
    D3D10_DEPTH_STENCIL_DESC dd={};dd.DepthWriteMask=D3D10_DEPTH_WRITE_MASK_ZERO;dd.DepthFunc=D3D10_COMPARISON_ALWAYS;
    ID3D10DepthStencilState *depth=nullptr;CHECK(d->CreateDepthStencilState(&dd,&depth));d->OMSetDepthStencilState(depth,0);
    ID3D10VertexShader *vs=nullptr;ID3D10PixelShader *ps=nullptr;
    CHECK(d->CreateVertexShader(vsCode->GetBufferPointer(),vsCode->GetBufferSize(),&vs));
    CHECK(d->CreatePixelShader(psCode->GetBufferPointer(),psCode->GetBufferSize(),&ps));
    ID3D10Buffer *vb=nullptr;ID3D10InputLayout *layout=nullptr;
    float positions[20][4]={};
    if(ids){
        D3D10_BUFFER_DESC bd={};bd.ByteWidth=sizeof(positions);bd.Usage=D3D10_USAGE_DEFAULT;bd.BindFlags=D3D10_BIND_VERTEX_BUFFER;
        CHECK(d->CreateBuffer(&bd,nullptr,&vb));
        D3D10_INPUT_ELEMENT_DESC elements[]={
            {"POSITION",0,DXGI_FORMAT_R32G32B32A32_FLOAT,0,0,D3D10_INPUT_PER_VERTEX_DATA,0},
            {"COLOR",0,DXGI_FORMAT_R32_FLOAT,1,0,D3D10_INPUT_PER_INSTANCE_DATA,multi?2u:1u},
        };
        CHECK(d->CreateInputLayout(elements,(single_instance||multi)?2:1,vsCode->GetBufferPointer(),vsCode->GetBufferSize(),&layout));
        d->IASetInputLayout(layout);UINT stride=16,offset=0;d->IASetVertexBuffers(0,1,&vb,&stride,&offset);
    }
    ID3D10Buffer *instances=nullptr;
    if(single_instance||multi){
        // Bind after a sentinel. Only instance record zero has the expected blue.
        float records[21]={1.0f,170.0f/255.0f};
        if(multi)for(unsigned i=0;i<(instance_id?20u:18u);i++)records[i+1]=(float)i;
        D3D10_BUFFER_DESC bd={};bd.ByteWidth=sizeof(records);bd.Usage=D3D10_USAGE_IMMUTABLE;
        bd.BindFlags=D3D10_BIND_VERTEX_BUFFER;
        D3D10_SUBRESOURCE_DATA initial={records,0,0};
        CHECK(d->CreateBuffer(&bd,&initial,&instances));
        UINT stride=sizeof(float),offset=sizeof(float);
        d->IASetVertexBuffers(1,1,&instances,&stride,&offset);
    }
    D3D10_TEXTURE2D_DESC td={};td.Width=instance_id?20:multi?18:4;td.Height=td.MipLevels=td.ArraySize=1;
    td.Format=DXGI_FORMAT_R8G8B8A8_UNORM;td.SampleDesc.Count=1;td.BindFlags=D3D10_BIND_RENDER_TARGET | (depth_probe?D3D10_BIND_SHADER_RESOURCE:0);
    ID3D10Texture2D *target=nullptr,*staging=nullptr;CHECK(d->CreateTexture2D(&td,nullptr,&target));
    td.BindFlags=0;td.Usage=D3D10_USAGE_STAGING;td.CPUAccessFlags=D3D10_CPU_ACCESS_READ;
    CHECK(d->CreateTexture2D(&td,nullptr,&staging));
    ID3D10RenderTargetView *rtv=nullptr;CHECK(d->CreateRenderTargetView(target,nullptr,&rtv));
    d->OMSetRenderTargets(1,&rtv,nullptr);D3D10_VIEWPORT vp={0,0,td.Width,1,0,1};d->RSSetViewports(1,&vp);
    d->VSSetShader(vs);d->PSSetShader(ps);d->IASetPrimitiveTopology((hardware||ids||sint16)?D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST:D3D10_PRIMITIVE_TOPOLOGY_POINTLIST);
    const UINT starts[]={0,2,17};
    if(stencil || stencil32) {
        const DXGI_FORMAT format=stencil32?DXGI_FORMAT_D32_FLOAT_S8X24_UINT:DXGI_FORMAT_D24_UNORM_S8_UINT;
        if(stencil_reference(d,vb,rtv,target,staging,format))return 2;
        if(stencil32 && depth_reference(d,vb,rtv,target,staging,format))return 2;
    }
    else if(depth_probe) {
        DXGI_FORMAT format=DXGI_FORMAT_D32_FLOAT;
        if(depth16) format=DXGI_FORMAT_D16_UNORM;
        if(depth24) format=DXGI_FORMAT_D24_UNORM_S8_UINT;
        if(depth_reference(d,vb,rtv,target,staging,format))return 2;
    }
    else if(multi) {if(multi_instance_reference(d,vb,rtv,target,staging,instance_id))return 2;}
    else if(sint16) {if(sint16_reference(d,vsCode,rtv,target,staging))return 2;}
    else if(indexed) { if(indexed_reference(d,vb,rtv,target,staging,single_instance))return 2; }
    else for(UINT first: starts) {
        if(ids){
            memset(positions,0,sizeof(positions));
            const float vertices[3][4]={{-1,-1,0,1},{-1,3,0,1},{3,-1,0,1}};
            memcpy(positions+first,vertices,sizeof(vertices));
            d->UpdateSubresource(vb,0,nullptr,positions,0,0);CHECK(d->GetDeviceRemovedReason());
        }
        const float clear[4]={1,1,1,1};d->ClearRenderTargetView(rtv,clear);d->Draw((hardware||ids)?3:4,first);
        d->CopyResource(staging,target);D3D10_MAPPED_TEXTURE2D map={};CHECK(staging->Map(0,D3D10_MAP_READ,0,&map));
        unsigned char pixels[16];memcpy(pixels,map.pData,16);staging->Unmap(0);
        for(unsigned i=0;i<4;i++) {
            const unsigned char *pixel=pixels+4*i;
            printf("%s Draw(%u,%u) pixel%u=%u,%u,%u,%u\n",hardware?"OSVGPU":"WARP",(hardware||ids)?3u:4u,first,i,pixel[0],pixel[1],pixel[2],pixel[3]);
            if(ids){if(pixel[2]!=170 || pixel[3]!=255)return 2;}
            else if(pixel[0]!=(hardware?255:i) || pixel[1] || pixel[2] || pixel[3]!=255)return 2;
        }
    }
    CHECK(d->GetDeviceRemovedReason());d->ClearState();rtv->Release();staging->Release();target->Release();
    if(instances)instances->Release();
    if(layout)layout->Release();if(vb)vb->Release();
    depth->Release();ps->Release();vs->Release();d->Release();psCode->Release();vsCode->Release();FreeLibrary(compiler);return 0;
}
