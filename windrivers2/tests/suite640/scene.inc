// SPDX-License-Identifier: MIT
// Both entry points exercise the same scenes through their own device methods.
#include "suite.hpp"
#include "bytecode.hpp"
#include <d3d11.h>
#include <d3d10_1.h>
#include <cmath>
#ifdef API10
#define D(X) D3D10_##X
#define I(X) ID3D10##X
#define EXTRA
#define SCENE scene10
#else
#define D(X) D3D11_##X
#define I(X) ID3D11##X
#define EXTRA nullptr,
#define SCENE scene11
#endif
namespace {
struct Code { const void* p; size_t n; };
#define CODE(x) Code{bc_##x,sizeof(bc_##x)}
struct Vertex { float x,y,z,r,g,b,a; };
const Vertex quad[]={
    {-1,1,.5f,1,0,0,1},{1,1,.5f,0,1,0,1},{-1,-1,.5f,0,0,1,1},{1,-1,.5f,1,1,0,1}
};
const Vertex triangle[]={
    {-.75f,-.5f,.5f,1,0,0,1},{0,.75f,.5f,0,1,0,1},{.75f,-.5f,.5f,0,0,1,1}
};
struct Renderer {
    ComPtr<I(Device)> d;
#ifdef API10
    I(Device)* c;
#else
    ComPtr<ID3D11DeviceContext> c;
#endif
    Case id;
    Renderer(Case test,bool warp):id(test) {
        auto a=warp?ComPtr<IDXGIAdapter>{}:adapter();
#ifdef API10
        ComPtr<ID3D10Device1> d1;
        HMODULE runtime=LoadLibraryExW(L"d3d10_1.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        if(!runtime)throw std::runtime_error("cannot load D3D10.1 runtime");
        auto symbol=GetProcAddress(runtime,"D3D10CreateDevice1");
        if(!symbol)throw std::runtime_error("missing D3D10CreateDevice1");
        decltype(&D3D10CreateDevice1) create;
        static_assert(sizeof(create)==sizeof(symbol));
        memcpy(&create,&symbol,sizeof(create));
        CHECK(create(a.Get(),warp?D3D10_DRIVER_TYPE_WARP:D3D10_DRIVER_TYPE_HARDWARE,
            nullptr,0,D3D10_FEATURE_LEVEL_10_0,D3D10_1_SDK_VERSION,&d1));
        CHECK(d1.As(&d)); c=d.Get();
        const UINT feature=d1->GetFeatureLevel();
#else
        D3D_FEATURE_LEVEL levels[]={D3D_FEATURE_LEVEL_11_0,D3D_FEATURE_LEVEL_10_1,D3D_FEATURE_LEVEL_10_0};
        const bool groupA=id<Array;
        CHECK(D3D11CreateDevice(a.Get(),warp?D3D_DRIVER_TYPE_WARP:D3D_DRIVER_TYPE_UNKNOWN,nullptr,0,
            groupA?levels+2:levels,groupA?1:3,D3D11_SDK_VERSION,&d,nullptr,&c));
        const UINT feature=d->GetFeatureLevel();
#endif
        ComPtr<IDXGIDevice> dxgi;ComPtr<IDXGIAdapter> actual;DXGI_ADAPTER_DESC desc={};
        CHECK(d.As(&dxgi));CHECK(dxgi->GetAdapter(&actual));CHECK(actual->GetDesc(&desc));
        printf("DEVICE api=%u feature=0x%x vendor=%04x device=%04x luid=%08x%08x\n",
#ifdef API10
            10u,
#else
            11u,
#endif
            feature,desc.VendorId,desc.DeviceId,(unsigned)desc.AdapterLuid.HighPart,
            (unsigned)desc.AdapterLuid.LowPart);
    }
    ComPtr<I(Buffer)> buffer(UINT bytes,UINT bind,const void* initial,bool dynamic=false) {
        D(BUFFER_DESC) desc={};desc.ByteWidth=bytes;desc.BindFlags=bind;
        if(dynamic){desc.Usage=D(USAGE_DYNAMIC);desc.CPUAccessFlags=D(CPU_ACCESS_WRITE);}
        D(SUBRESOURCE_DATA) data={};data.pSysMem=initial;
        ComPtr<I(Buffer)> b; CHECK(d->CreateBuffer(&desc,initial?&data:nullptr,&b));return b;
    }
    void write(I(Buffer)* b,D(MAP) mode,UINT offset,const void* src,UINT bytes) {
#ifdef API10
        void* p; CHECK(b->Map(mode,0,&p));memcpy((BYTE*)p+offset,src,bytes);b->Unmap();
#else
        D(MAPPED_SUBRESOURCE) m; CHECK(c->Map(b,0,mode,0,&m));
        memcpy((BYTE*)m.pData+offset,src,bytes);c->Unmap(b,0);
#endif
    }
    ComPtr<I(Texture2D)> texture(D(TEXTURE2D_DESC) desc,const D(SUBRESOURCE_DATA)* data=nullptr) {
        ComPtr<I(Texture2D)> t;CHECK(d->CreateTexture2D(&desc,data,&t));return t;
    }
    ComPtr<I(RenderTargetView)> target(I(Texture2D)* t) {
        ComPtr<I(RenderTargetView)> r;CHECK(d->CreateRenderTargetView(t,nullptr,&r));return r;
    }
    void shader(Code code) {
        ComPtr<I(PixelShader)> p;CHECK(d->CreatePixelShader(code.p,code.n,EXTRA &p));
#ifdef API10
        c->PSSetShader(p.Get());
#else
        c->PSSetShader(p.Get(),nullptr,0);
#endif
    }
    void vertices(Code code,I(Buffer)* b) {
        ComPtr<I(VertexShader)> v;CHECK(d->CreateVertexShader(code.p,code.n,EXTRA &v));
        D(INPUT_ELEMENT_DESC) elements[]={
            {"POSITION",0,DXGI_FORMAT_R32G32B32_FLOAT,0,0,D(INPUT_PER_VERTEX_DATA),0},
            {"COLOR",0,DXGI_FORMAT_R32G32B32A32_FLOAT,0,12,D(INPUT_PER_VERTEX_DATA),0}
        };
        ComPtr<I(InputLayout)> layout;
        CHECK(d->CreateInputLayout(elements,2,code.p,code.n,&layout));
        c->IASetInputLayout(layout.Get());
#ifdef API10
        c->VSSetShader(v.Get());
#else
        c->VSSetShader(v.Get(),nullptr,0);
#endif
        UINT stride=sizeof(Vertex),offset=0;
        c->IASetVertexBuffers(0,1,&b,&stride,&offset);
    }
    void raster(D(CULL_MODE) cull=D(CULL_NONE),int bias=0) {
        D(RASTERIZER_DESC) desc={};desc.CullMode=cull;desc.FillMode=id==Wire?D(FILL_WIREFRAME):D(FILL_SOLID);
        desc.DepthClipEnable=TRUE;desc.ScissorEnable=id==Scissor;desc.DepthBias=bias;
        desc.MultisampleEnable=id==MSAA || id==Coverage;
        ComPtr<I(RasterizerState)> rs;CHECK(d->CreateRasterizerState(&desc,&rs));c->RSSetState(rs.Get());
    }
    void blending() {
        D(BLEND_DESC) b={};b.AlphaToCoverageEnable=id==Coverage;
#ifdef API10
        auto& rt=b;rt.BlendEnable[0]=id!=Coverage;rt.RenderTargetWriteMask[0]=15;
#else
        auto& rt=b.RenderTarget[0];rt.BlendEnable=id!=Coverage;rt.RenderTargetWriteMask=15;
#endif
        rt.SrcBlend=id==Alpha?D(BLEND_SRC_ALPHA):D(BLEND_ONE);
        rt.DestBlend=id==Alpha?D(BLEND_INV_SRC_ALPHA):D(BLEND_ONE);
        rt.BlendOp=rt.BlendOpAlpha=D(BLEND_OP_ADD);
        rt.SrcBlendAlpha=D(BLEND_ONE);rt.DestBlendAlpha=D(BLEND_ZERO);
        ComPtr<I(BlendState)> s;CHECK(d->CreateBlendState(&b,&s));c->OMSetBlendState(s.Get(),nullptr,~0u);
    }
    Image read(I(Texture2D)* t) {
        D(TEXTURE2D_DESC) desc;t->GetDesc(&desc);
        if(desc.SampleDesc.Count>1){
            desc.SampleDesc.Count=1;desc.BindFlags=0;
            auto resolved=texture(desc);c->ResolveSubresource(resolved.Get(),0,t,0,desc.Format);
            return read(resolved.Get());
        }
        desc.Usage=D(USAGE_STAGING);desc.BindFlags=0;desc.CPUAccessFlags=D(CPU_ACCESS_READ);
        const UINT pad=id==Pitch?1:0;desc.Width+=pad;
        auto staging=texture(desc);
        if(pad)c->CopySubresourceRegion(staging.Get(),0,pad,0,0,t,0,nullptr);
        else c->CopyResource(staging.Get(),t);
#ifdef API10
        D(MAPPED_TEXTURE2D) m;CHECK(staging->Map(0,D(MAP_READ),0,&m));
#else
        D(MAPPED_SUBRESOURCE) m;CHECK(c->Map(staging.Get(),0,D(MAP_READ),0,&m));
#endif
        UINT bytes=id==Half?2:4;
        if(!m.pData || m.RowPitch<desc.Width*bytes)throw std::runtime_error("invalid staging row pitch");
        Image image(side*side*4);
        for(UINT y=0;y<side;y++) {
            const BYTE* p=(const BYTE*)m.pData+y*m.RowPitch+pad*bytes;
            BYTE* row=image.data()+y*side*4;
            if(id!=Half && id!=Float) {
                memcpy(row,p,side*4);if(id==BGRA) for(UINT x=0;x<side;x++)std::swap(row[4*x],row[4*x+2]);
            } else for(UINT x=0;x<side;x++) {
                float f=0;
                if(id==Float)memcpy(&f,p+4*x,4);
                else {uint16_t h;memcpy(&h,p+2*x,2);unsigned e=(h>>10)&31;
                    f=e==31?NAN:std::ldexp(float((h&1023)+(e?1024:0)),e?int(e)-25:-24);
                    if(h&0x8000)f=-f;}
                if(!std::isfinite(f)||f<0||f>1) {
                    // Green marks an out-of-range value in a red-only target and in its PPM.
                    row[4*x]=0;row[4*x+1]=255;row[4*x+2]=0;row[4*x+3]=255;continue;
                }
                row[4*x]=BYTE(std::lround(255*f));row[4*x+1]=row[4*x+2]=0;row[4*x+3]=255;
            }
        }
#ifdef API10
        staging->Unmap(0);
#else
        c->Unmap(staging.Get(),0);
#endif
        return image;
    }
    void sampling() {
        D(TEXTURE2D_DESC) desc={};desc.Width=desc.Height=2;
        desc.ArraySize=id==Array?2:id==Cube?6:1;
        desc.MipLevels=id==Mip || id==Generate?2:1;
        desc.SampleDesc.Count=1;desc.BindFlags=D(BIND_SHADER_RESOURCE);
        desc.Format=id==Integer?DXGI_FORMAT_R8G8B8A8_UINT:DXGI_FORMAT_R8G8B8A8_UNORM;
        if(id==Cube)desc.MiscFlags=D(RESOURCE_MISC_TEXTURECUBE);
        if(id==Generate){
            UINT support=0;CHECK(d->CheckFormatSupport(desc.Format,&support));
            if(!(support&D(FORMAT_SUPPORT_MIP_AUTOGEN)))throw Unsupported("no advertised mip autogeneration");
            desc.BindFlags|=D(BIND_RENDER_TARGET);desc.MiscFlags=D(RESOURCE_MISC_GENERATE_MIPS);
        }
        const uint32_t palette[]={0xff901913,0xff207be1,0xffaaca17,0xff511ac3,0xff9928ac,0xffc7b719};
        uint32_t pixels[6][4];D(SUBRESOURCE_DATA) data[6]={};
        for(UINT n=0;n<desc.ArraySize*desc.MipLevels;n++) {
            for(UINT i=0;i<4;i++)pixels[n][i]=palette[(n*5+i)%6];
            data[n].pSysMem=pixels[n];data[n].SysMemPitch=n && desc.MipLevels>1?4:8;
        }
        auto t=texture(desc,data);
        D(SHADER_RESOURCE_VIEW_DESC) view={};view.Format=desc.Format;
        if(id==Cube){view.ViewDimension=D(SRV_DIMENSION_TEXTURECUBE);view.TextureCube.MipLevels=1;}
        else if(id==Array){view.ViewDimension=D(SRV_DIMENSION_TEXTURE2DARRAY);
            view.Texture2DArray.MipLevels=1;view.Texture2DArray.ArraySize=2;}
        else {view.ViewDimension=D(SRV_DIMENSION_TEXTURE2D);view.Texture2D.MipLevels=desc.MipLevels;}
        ComPtr<I(ShaderResourceView)> srv;CHECK(d->CreateShaderResourceView(t.Get(),&view,&srv));
        if(id==Generate)c->GenerateMips(srv.Get());
        c->PSSetShaderResources(0,1,srv.GetAddressOf());
        D(SAMPLER_DESC) s={};s.Filter=id==Bilinear?D(FILTER_MIN_MAG_LINEAR_MIP_POINT):D(FILTER_MIN_MAG_MIP_POINT);
        s.AddressU=s.AddressV=s.AddressW=id==Wrap?D(TEXTURE_ADDRESS_WRAP):
            id==Mirror?D(TEXTURE_ADDRESS_MIRROR):D(TEXTURE_ADDRESS_CLAMP);
        s.ComparisonFunc=D(COMPARISON_NEVER);s.MaxAnisotropy=1;s.MaxLOD=16;
        ComPtr<I(SamplerState)> samp;CHECK(d->CreateSamplerState(&s,&samp));c->PSSetSamplers(0,1,samp.GetAddressOf());
        shader(id==Array?CODE(layer):id==Cube?CODE(face):id==Integer?CODE(loaded):
            id==Mip || id==Generate?CODE(mip):id==Point?CODE(point2x2):CODE(sampled));
    }
    void depthDraw(I(RenderTargetView)* rt,D(TEXTURE2D_DESC) desc) {
        desc.BindFlags=D(BIND_DEPTH_STENCIL);desc.Format=DXGI_FORMAT_D24_UNORM_S8_UINT;
        auto t=texture(desc);ComPtr<I(DepthStencilView)> view;
        CHECK(d->CreateDepthStencilView(t.Get(),nullptr,&view));
        c->OMSetRenderTargets(1,&rt,view.Get());
        c->ClearDepthStencilView(view.Get(),D(CLEAR_DEPTH)|D(CLEAR_STENCIL),1,0);
        D(DEPTH_STENCIL_DESC) z={};z.DepthEnable=id!=Stencil;z.DepthWriteMask=D(DEPTH_WRITE_MASK_ALL);
        z.DepthFunc=D(COMPARISON_LESS);z.StencilEnable=id==Stencil;z.StencilReadMask=z.StencilWriteMask=255;
        z.FrontFace.StencilFunc=D(COMPARISON_ALWAYS);z.FrontFace.StencilPassOp=D(STENCIL_OP_REPLACE);
        z.FrontFace.StencilFailOp=z.FrontFace.StencilDepthFailOp=D(STENCIL_OP_KEEP);z.BackFace=z.FrontFace;
        ComPtr<I(DepthStencilState)> state;CHECK(d->CreateDepthStencilState(&z,&state));
        c->OMSetDepthStencilState(state.Get(),3);shader(id==Depth?CODE(maskColor):CODE(colors));c->Draw(3,0);
        if(id==Bias)raster(D(CULL_NONE),-16);
        if(id==Stencil){
            z.FrontFace.StencilFunc=D(COMPARISON_EQUAL);z.FrontFace.StencilPassOp=D(STENCIL_OP_KEEP);
            z.BackFace=z.FrontFace;state.Reset();CHECK(d->CreateDepthStencilState(&z,&state));
            c->OMSetDepthStencilState(state.Get(),3);
            auto full=buffer(sizeof(quad),D(BIND_VERTEX_BUFFER),quad);vertices(CODE(vertex),full.Get());
            c->IASetPrimitiveTopology(D(PRIMITIVE_TOPOLOGY_TRIANGLESTRIP));
        }
        shader(id==Bias || id==Stencil?CODE(maskColor):CODE(solid));c->Draw(id==Stencil?4:3,0);
    }
#ifndef API10
    void special(Frame& frame,I(RenderTargetView)* rt,const float* clear) {
        if(id==GS || id==SO){
            ComPtr<ID3D11GeometryShader> gs;
            if(id==GS){
                CHECK(d->CreateGeometryShader(bc_passthrough,sizeof(bc_passthrough),nullptr,&gs));
                c->GSSetShader(gs.Get(),nullptr,0);c->Draw(3,0);return;
            }
            const D3D11_SO_DECLARATION_ENTRY decl[]={{0,"SV_POSITION",0,0,3,0},{0,"COLOR",0,0,4,0}};
            UINT stride=sizeof(Vertex),offset=0;
            CHECK(d->CreateGeometryShaderWithStreamOutput(bc_passthrough,sizeof(bc_passthrough),decl,2,
                &stride,1,0,nullptr,&gs));
            auto out=buffer(8*stride,D(BIND_STREAM_OUTPUT)|D(BIND_VERTEX_BUFFER),nullptr);
            c->OMSetRenderTargets(0,nullptr,nullptr);
            c->GSSetShader(gs.Get(),nullptr,0);c->SOSetTargets(1,out.GetAddressOf(),&offset);c->Draw(3,0);
            c->SOSetTargets(0,nullptr,nullptr);c->GSSetShader(nullptr,nullptr,0);
            c->OMSetRenderTargets(1,&rt,nullptr);vertices(CODE(vertex),out.Get());c->DrawAuto();return;
        }
        if(id==Occlusion){
            D3D11_QUERY_DESC desc={D3D11_QUERY_OCCLUSION,0};ComPtr<ID3D11Query> q;
            CHECK(d->CreateQuery(&desc,&q));c->Begin(q.Get());c->Draw(3,0);c->End(q.Get());
            c->Flush();HRESULT hr;
            while((hr=c->GetData(q.Get(),&frame.samples,sizeof(frame.samples),0))==S_FALSE)Sleep(1);
            CHECK(hr);return;
        }
        D3D11_QUERY_DESC desc={D3D11_QUERY_OCCLUSION_PREDICATE,0};ComPtr<ID3D11Predicate> p;
        CHECK(d->CreatePredicate(&desc,&p));c->Begin(p.Get());c->Draw(3,0);c->End(p.Get());
        c->ClearRenderTargetView(rt,clear);
        c->SetPredication(p.Get(),FALSE);shader(CODE(maskColor));c->Draw(3,0);
        c->SetPredication(p.Get(),TRUE);shader(CODE(solid));c->Draw(3,0);
        c->SetPredication(nullptr,FALSE);
    }
#endif
    Frame run() {
        Frame frame;D(TEXTURE2D_DESC) desc={};desc.Width=desc.Height=side;
        desc.ArraySize=desc.MipLevels=1;desc.SampleDesc.Count=id==MSAA || id==Coverage?4:1;
        desc.Format=id==BGRA?DXGI_FORMAT_B8G8R8A8_UNORM:id==SRGB?DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            id==Half?DXGI_FORMAT_R16_FLOAT:id==Float?DXGI_FORMAT_R32_FLOAT:DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BindFlags=D(BIND_RENDER_TARGET);
        if(id>=Array){
            UINT support;CHECK(d->CheckFormatSupport(desc.Format,&support));
            if(!(support&D(FORMAT_SUPPORT_RENDER_TARGET)))throw Unsupported("render-target format unadvertised");
            if(desc.SampleDesc.Count>1){UINT q;CHECK(d->CheckMultisampleQualityLevels(desc.Format,4,&q));
                if(!q || !(support&D(FORMAT_SUPPORT_MULTISAMPLE_RESOLVE)))throw Unsupported("4x resolve unadvertised");}
        }
        auto output=texture(desc);auto rt=target(output.Get());ComPtr<I(Texture2D)> second;
        const float bg[]={.125f,.25f,.75f,1};c->ClearRenderTargetView(rt.Get(),bg);
        c->OMSetRenderTargets(1,rt.GetAddressOf(),nullptr);
        if(id==Pitch) {
            c->OMSetRenderTargets(0,nullptr,nullptr);
            std::vector<uint32_t> pixels(side*side);
            for(unsigned y=0;y<side;y++)for(unsigned x=0;x<side;x++)
                pixels[y*side+x]=pitchPixel(x,y);
            c->UpdateSubresource(output.Get(),0,nullptr,pixels.data(),side*4,0);
            frame.images.push_back(read(output.Get()));
            return frame;
        }
        if(id==Clear){frame.images.push_back(read(output.Get()));return frame;}
        if(id==MRT){
            second=texture(desc);auto rt1=target(second.Get());c->ClearRenderTargetView(rt1.Get(),bg);
            I(RenderTargetView)* views[]={rt.Get(),rt1.Get()};c->OMSetRenderTargets(2,views,nullptr);
        }
        D(VIEWPORT) vp={};vp.Width=vp.Height=side;vp.MaxDepth=1;
        if(id==Viewport){vp.TopLeftX=41;vp.TopLeftY=27;vp.Width=120;vp.Height=154;}
        c->RSSetViewports(1,&vp);raster(id==CullFront?D(CULL_FRONT):id==CullBack?D(CULL_BACK):D(CULL_NONE));
        if(id==Scissor){D(RECT) rect={37,73,165,146};c->RSSetScissorRects(1,&rect);}
        bool sample=(id>=Point && id<=Mip)||id==Array||id==Cube||id==Generate||id==Integer;
        bool full=sample||id==Indexed||id==Viewport||id==Coverage;
        auto vb=buffer(full?sizeof(quad):sizeof(triangle),D(BIND_VERTEX_BUFFER),full?quad:triangle);
        vertices(id==Constants?CODE(transformed):id==Instancing?CODE(instances):CODE(vertex),vb.Get());
        c->IASetPrimitiveTopology(full && id!=Indexed?D(PRIMITIVE_TOPOLOGY_TRIANGLESTRIP):D(PRIMITIVE_TOPOLOGY_TRIANGLELIST));
        shader(id==Colors||id==Half||id==Float||id==GS||id==SO?CODE(colors):
            id==MRT?CODE(pairColor):((id<Array && id!=Alpha && id!=Add) || id==BGRA || id==Occlusion)?CODE(maskColor):CODE(solid));
        if(sample)sampling();
        if(id==Alpha || id==Add || id==Coverage)blending();
        if(id==Constants){
            const float transform[]={.5f,.5f,-.2f,.3f},color[]={32.f/255.f,191.f/255.f,128.f/255.f,1};
            auto vs=buffer(16,D(BIND_CONSTANT_BUFFER),transform),ps=buffer(16,D(BIND_CONSTANT_BUFFER),color);
            c->VSSetConstantBuffers(0,1,vs.GetAddressOf());c->PSSetConstantBuffers(0,1,ps.GetAddressOf());
            shader(CODE(uniformColor));
        }
        if(id==Coverage) {
            Vertex halves[8];
            for (unsigned i=0;i<8;i++) {
                halves[i]=quad[i%4];
                halves[i].x=halves[i].x*.5f+(i<4?-.5f:.5f);
                halves[i].r=1; halves[i].g=0; halves[i].b=1; halves[i].a=i<4?0:1;
            }
            auto b=buffer(sizeof(halves),D(BIND_VERTEX_BUFFER),halves);
            vertices(CODE(vertex),b.Get());shader(CODE(colors));
            c->IASetPrimitiveTopology(D(PRIMITIVE_TOPOLOGY_TRIANGLESTRIP));
            c->Draw(4,0);c->Draw(4,4);
        } else if(id==CullFront || id==CullBack || id==Dynamic) {
            Vertex pair[6];
            for(int i=0;i<3;i++){
                pair[i]=triangle[i];pair[i].x=pair[i].x*.5f-.5f;pair[i].a=0;
                pair[i+3]=triangle[2-i];pair[i+3].x=pair[i+3].x*.5f+.5f;
            }
            c->IASetPrimitiveTopology(D(PRIMITIVE_TOPOLOGY_TRIANGLELIST));
            auto b=buffer(sizeof(pair),D(BIND_VERTEX_BUFFER),id==Dynamic?nullptr:pair,id==Dynamic);
            vertices(CODE(vertex),b.Get());
            if(id==Dynamic){
                write(b.Get(),D(MAP_WRITE_DISCARD),0,pair,sizeof(triangle));c->Draw(3,0);
                write(b.Get(),D(MAP_WRITE_NO_OVERWRITE),sizeof(triangle),pair+3,sizeof(triangle));c->Draw(3,3);
            } else c->Draw(6,0);
        } else if(id==Indexed){
            const uint16_t indices[]={0,1,2,2,1,3};auto ib=buffer(sizeof(indices),D(BIND_INDEX_BUFFER),indices);
            c->IASetIndexBuffer(ib.Get(),DXGI_FORMAT_R16_UINT,0);c->DrawIndexed(6,0,0);
        } else if(id==Depth || id==Bias || id==Stencil)depthDraw(rt.Get(),desc);
        else if(id==Instancing)c->DrawInstanced(3,2,0,0);
#ifndef API10
        else if(id==GS || id==SO || id==Occlusion || id==Predicate)special(frame,rt.Get(),bg);
#endif
        else if(id==CopyBox || id==UpdateBox) {
            c->OMSetRenderTargets(0,nullptr,nullptr);
            D(BOX) box={17,23,0,101,93,1};constexpr UINT w=84,h=70;
            uint32_t data[h][w+3];
            for(UINT y=0;y<h;y++)for(UINT x=0;x<w+3;x++)data[y][x]=0xd0500731u+x*0x100u+y;
            if(id==UpdateBox)c->UpdateSubresource(output.Get(),0,&box,data,sizeof(data[0]),0);
            else {auto src=texture(desc);c->UpdateSubresource(src.Get(),0,&box,data,sizeof(data[0]),0);
                c->CopySubresourceRegion(output.Get(),0,79,113,0,src.Get(),0,&box);}
        } else c->Draw(full?4:3,0);
        c->OMSetRenderTargets(0,nullptr,nullptr);
        frame.images.push_back(read(output.Get()));if(second)frame.images.push_back(read(second.Get()));
        CHECK(d->GetDeviceRemovedReason());return frame;
    }
};
}
Frame SCENE(Case id,bool warp){return Renderer(id,warp).run();}
