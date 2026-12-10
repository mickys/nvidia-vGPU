// SPDX-License-Identifier: MIT
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>
#include "../src/um/osvgpu_test_adapter.hpp"
#include "convert660_shader.h"

using Microsoft::WRL::ComPtr;
static bool ok(HRESULT hr,const char *step)
{
    if (FAILED(hr)) std::printf("RESULT %s=%08lx\n",step,(unsigned long)hr);
    return SUCCEEDED(hr);
}
static const char shaders[] =
    "Texture2D image:register(t0); SamplerState smp:register(s0);"
    "cbuffer params:register(b0){float dx;};\n#define TEX(p) image.Sample(smp,p).rgb\n"
    CONVERT660_SHADER
    "struct V{float4 pos:SV_Position;float2 uv:TEXCOORD0;};"
    "V vs(uint n:SV_VertexID){V v;float2 p=float2(n==2?2:0,n==1?-1:1);"
    "v.pos=float4(p.x*2-1,1-p.y*2,0,1);v.uv=p;return v;}"
    "float ypass(V v):SV_Target{return ycode(v.uv);}"
    "float2 uvpass(V v):SV_Target{return uvcode(v.uv);}";
static bool compile(const char *entry,const char *model,ComPtr<ID3DBlob>& code)
{
    ComPtr<ID3DBlob> error;
    HRESULT hr=D3DCompile(shaders,sizeof(shaders)-1,"convert660",nullptr,nullptr,entry,model,
                          D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&error);
    if (FAILED(hr) && error) std::fwrite(error->GetBufferPointer(),1,error->GetBufferSize(),stderr);
    return ok(hr,entry);
}
struct frame {
    ComPtr<ID3D11ShaderResourceView> source;
    std::vector<unsigned char> expected;
};
static const UINT bars[]={0xffffffff,0xffffff00,0xff00ffff,0xff00ff00,
                           0xffff00ff,0xffff0000,0xff0000ff,0xff000000};
static UINT rgb(int x,int y,int w,int h,int phase)
{
    x=std::max(0,std::min(w-1,x));
    return bars[((8*x/w)+(y>=h/2 ? 3 : 0)+phase)%8];
}
static double channel(UINT pixel,int bit) { return ((pixel>>bit)&255)/255.0; }
static bool prepare(ID3D11Device *d,int w,int h,int phase,frame &f)
{
    std::vector<UINT> pixels(w*h);
    f.expected.resize(w*h*3/2);
    for(int y=0;y<h;++y) for(int x=0;x<w;++x) {
        UINT color=rgb(x,y,w,h,phase);
        pixels[y*w+x]=color;
        double l=.2126*channel(color,16)+.7152*channel(color,8)+.0722*channel(color,0);
        f.expected[y*w+x]=(unsigned char)std::lround(16+219*l);
        if ((x|y)&1) continue;
        double c[3]={};
        for(int dy=0;dy<=1;++dy) for(int offset=-1;offset<=1;++offset) {
            UINT q=rgb(x+offset,y+dy,w,h,phase);
            double wt=(offset==0?.5:.25)*.5;
            for(int k=0;k<3;++k) c[k]+=wt*channel(q,16-8*k);
        }
        l=.2126*c[0]+.7152*c[1]+.0722*c[2];
        size_t at=w*h+y/2*w+x;
        f.expected[at]=(unsigned char)std::lround(128+112*(c[2]-l)/.9278);
        f.expected[at+1]=(unsigned char)std::lround(128+112*(c[0]-l)/.7874);
    }
    D3D11_TEXTURE2D_DESC t={};
    t.Width=w;t.Height=h;t.ArraySize=t.MipLevels=t.SampleDesc.Count=1;
    t.Format=DXGI_FORMAT_B8G8R8A8_UNORM;t.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init={pixels.data(),UINT(w*4),0};
    ComPtr<ID3D11Texture2D> input;
    return ok(d->CreateTexture2D(&t,&init,&input),"BGRA") &&
        ok(d->CreateShaderResourceView(input.Get(),nullptr,&f.source),"BGRA-SRV");
}
static bool run(ID3D11Device *d,ID3D11DeviceContext *ctx,int w,int h)
{
    frame frames[2];
    if (!prepare(d,w,h,0,frames[0]) || !prepare(d,w,h,4,frames[1])) return false;
    D3D11_TEXTURE2D_DESC t={};
    t.Width=w;t.Height=h;t.Format=DXGI_FORMAT_NV12;t.ArraySize=t.MipLevels=t.SampleDesc.Count=1;
    t.BindFlags=D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> video,stage;
    if (!ok(d->CreateTexture2D(&t,nullptr,&video),"NV12")) return false;
    t.Usage=D3D11_USAGE_STAGING;t.BindFlags=0;t.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    if (!ok(d->CreateTexture2D(&t,nullptr,&stage),"staging")) return false;
    ComPtr<ID3D11RenderTargetView> views[2];
    ComPtr<ID3D11PixelShader> ps[2];
    bool sm5=d->GetFeatureLevel()>=D3D_FEATURE_LEVEL_11_0;
    for(int p=0;p<2;++p) {
        D3D11_RENDER_TARGET_VIEW_DESC v={};
        v.Format=p?DXGI_FORMAT_R8G8_UNORM:DXGI_FORMAT_R8_UNORM;
        v.ViewDimension=D3D11_RTV_DIMENSION_TEXTURE2D;
        ComPtr<ID3DBlob> blob;
        if(!ok(d->CreateRenderTargetView(video.Get(),&v,&views[p]),p?"UV-RTV":"Y-RTV") ||
           !compile(p?"uvpass":"ypass",sm5?"ps_5_0":"ps_4_0",blob) ||
           !ok(d->CreatePixelShader(blob->GetBufferPointer(),blob->GetBufferSize(),nullptr,&ps[p]),"PS")) return false;
        const float neutral[]={p?.5f:0.f,p?.5f:0.f,0,1};
        ctx->ClearRenderTargetView(views[p].Get(),neutral);
    }
    ComPtr<ID3DBlob> vsblob;ComPtr<ID3D11VertexShader> vs;
    if (!compile("vs",sm5?"vs_5_0":"vs_4_0",vsblob) ||
        !ok(d->CreateVertexShader(vsblob->GetBufferPointer(),vsblob->GetBufferSize(),nullptr,&vs),"VS")) return false;
    D3D11_SAMPLER_DESC samp={};
    samp.Filter=D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    samp.AddressU=samp.AddressV=samp.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.ComparisonFunc=D3D11_COMPARISON_NEVER;samp.MaxAnisotropy=1;samp.MaxLOD=D3D11_FLOAT32_MAX;
    ComPtr<ID3D11SamplerState> sampler;
    if (!ok(d->CreateSamplerState(&samp,&sampler),"sampler")) return false;
    const float constants[4]={1.0f/w,0,0,0};
    D3D11_BUFFER_DESC b={};b.ByteWidth=sizeof(constants);b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
    D3D11_SUBRESOURCE_DATA init={constants,0,0};ComPtr<ID3D11Buffer> cb;
    if (!ok(d->CreateBuffer(&b,&init,&cb),"constants")) return false;
    ctx->VSSetShader(vs.Get(),nullptr,0);ctx->PSSetConstantBuffers(0,1,cb.GetAddressOf());
    ctx->PSSetSamplers(0,1,sampler.GetAddressOf());
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    LARGE_INTEGER frequency; QueryPerformanceFrequency(&frequency);
    std::array<double,120> ms{};
    for(size_t n=0;n<ms.size();++n) {
        frame &f=frames[n%2];
        LARGE_INTEGER start,end;QueryPerformanceCounter(&start);
        ctx->PSSetShaderResources(0,1,f.source.GetAddressOf());
        for(int p=0;p<2;++p) {
            D3D11_VIEWPORT vp={0,0,float(w>>p),float(h>>p),0,1};
            ctx->RSSetViewports(1,&vp);ctx->PSSetShader(ps[p].Get(),nullptr,0);
            ctx->OMSetRenderTargets(1,views[p].GetAddressOf(),nullptr);ctx->Draw(3,0);
        }
        ctx->OMSetRenderTargets(0,nullptr,nullptr);ctx->CopyResource(stage.Get(),video.Get());
        D3D11_MAPPED_SUBRESOURCE map={};
        if (!ok(ctx->Map(stage.Get(),0,D3D11_MAP_READ,0,&map),"Map")) return false;
        QueryPerformanceCounter(&end);
        ms[n]=1000.0*(end.QuadPart-start.QuadPart)/frequency.QuadPart;
        bool pass=map.pData && map.RowPitch>=UINT(w);
        for(int y=0;pass && y<h+h/2;++y) for(int x=0;x<w;++x) {
            int got=((const BYTE*)map.pData)[size_t(y)*map.RowPitch+x],want=f.expected[y*w+x];
            if (std::abs(got-want)>1) {
                std::printf("RESULT mismatch frame=%u row=%d byte=%d got=%d want=%d\n",unsigned(n),y,x,got,want);
                pass=false;break;
            }
        }
        ctx->Unmap(stage.Get(),0);if (!pass) return false;
    }
    std::sort(ms.begin(),ms.end());
    std::printf("RESULT %dx%d frames=120 p50_ms=%.3f p95_ms=%.3f\n",w,h,ms[59],ms[113]);
    ctx->ClearState();return true;
}
static bool benchmark(bool warp)
{
    ComPtr<IDXGIFactory1> factory;ComPtr<IDXGIAdapter1> adapter;
    if (!warp) {
        if (!ok(CreateDXGIFactory1(IID_PPV_ARGS(&factory)),"factory")) return false;
        for (UINT n=0;;++n) {
            if (!ok(factory->EnumAdapters1(n,&adapter),"adapter")) return false;
            DXGI_ADAPTER_DESC1 desc={};
            if (!ok(adapter->GetDesc1(&desc),"description")) return false;
            if (desc.VendorId==0x10de && desc.DeviceId==0x26b1) break;
            adapter.Reset();
        }
    }
    ComPtr<ID3D11Device> d;ComPtr<ID3D11DeviceContext> ctx;
    const D3D_FEATURE_LEVEL levels[]={D3D_FEATURE_LEVEL_11_0,D3D_FEATURE_LEVEL_10_1,D3D_FEATURE_LEVEL_10_0};
    if (!ok(D3D11CreateDevice(adapter.Get(),warp?D3D_DRIVER_TYPE_WARP:D3D_DRIVER_TYPE_UNKNOWN,
        nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,levels,3,D3D11_SDK_VERSION,&d,nullptr,&ctx),"device") ||
        (!warp && !osvgpu_test_adapter_identity(d.Get(),adapter.Get()))) return false;
    std::printf("RESULT device=%s feature_level=%04x\n",warp?"WARP":"vgpu",d->GetFeatureLevel());
    return run(d.Get(),ctx.Get(),1920,1080) && run(d.Get(),ctx.Get(),1280,720);
}
int main(int argc,char **argv)
{
    bool warp=argc==2 && !std::strcmp(argv[1],"--warp");
    bool pass=(argc==1 || warp) && benchmark(warp);
    std::printf("RESULT convert660 %s\n",pass?"PASS":"FAIL");return pass?0:1;
}
