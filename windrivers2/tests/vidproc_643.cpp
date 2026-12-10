// SPDX-License-Identifier: MIT
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdlib>
#include "../src/um/osvgpu_test_adapter.hpp"

using Microsoft::WRL::ComPtr;
static bool step(const char *name,HRESULT hr)
{
    std::printf("RESULT %s=%08lx\n",name,(unsigned long)hr);
    std::fflush(stdout);
    return SUCCEEDED(hr);
}
static bool run()
{
    ComPtr<IDXGIFactory1> factory;
    ComPtr<IDXGIAdapter1> adapter;
    if (!step("factory",CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
    for (UINT n=0;;++n) {
        if (!step("enum-adapter",factory->EnumAdapters1(n,&adapter))) return false;
        DXGI_ADAPTER_DESC1 desc={};
        if (!step("adapter-desc",adapter->GetDesc1(&desc))) return false;
        if (desc.VendorId==0x10de && desc.DeviceId==0x26b1) break;
        adapter.Reset();
    }
    ComPtr<ID3D11Device> d;
    ComPtr<ID3D11DeviceContext> c;
    const D3D_FEATURE_LEVEL levels[]={D3D_FEATURE_LEVEL_10_1,D3D_FEATURE_LEVEL_10_0};
    if (!step("VIDEO_SUPPORT",D3D11CreateDevice(adapter.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,
        D3D11_CREATE_DEVICE_VIDEO_SUPPORT|D3D11_CREATE_DEVICE_BGRA_SUPPORT,levels,2,D3D11_SDK_VERSION,
        &d,nullptr,&c)) || !osvgpu_test_adapter_identity(d.Get(),adapter.Get())) return false;
    ComPtr<ID3D11VideoDevice> vd;
    ComPtr<ID3D11VideoContext> vc;
    if(!step("video-device",d.As(&vd)) || !step("video-context",c.As(&vc))) return false;
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc={};
    desc.InputFrameFormat=D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    desc.InputWidth=desc.OutputWidth=desc.InputHeight=desc.OutputHeight=16;
    desc.InputFrameRate=desc.OutputFrameRate={60,1};
    ComPtr<ID3D11VideoProcessorEnumerator> e;
    if (!step("enumerator",vd->CreateVideoProcessorEnumerator(&desc,&e))) return false;
    D3D11_VIDEO_PROCESSOR_CAPS caps={};
    UINT flags=0;
    if (!step("caps",e->GetVideoProcessorCaps(&caps)) || !caps.RateConversionCapsCount ||
        !step("BGRA",e->CheckVideoProcessorFormat(DXGI_FORMAT_B8G8R8A8_UNORM,&flags)) || !(flags&1) ||
        !step("NV12",e->CheckVideoProcessorFormat(DXGI_FORMAT_NV12,&flags)) || !(flags&2)) return false;
    D3D11_VIDEO_PROCESSOR_RATE_CONVERSION_CAPS rate={};
    if (!step("rate-0",e->GetVideoProcessorRateConversionCaps(0,&rate))) return false;
    ComPtr<ID3D11VideoProcessor> processor;
    if (!step("processor-0",vd->CreateVideoProcessor(e.Get(),0,&processor))) return false;
    const UINT bars[]={0xffff0000,0xff00ff00,0xff0000ff,0xffffffff};
    UINT pixels[256];
    for(UINT i=0;i<256;++i) pixels[i]=bars[(i%16)/4];
    D3D11_TEXTURE2D_DESC t={};
    t.Width=t.Height=16; t.MipLevels=t.ArraySize=t.SampleDesc.Count=1;
    t.Format=DXGI_FORMAT_B8G8R8A8_UNORM; t.BindFlags=D3D11_BIND_RENDER_TARGET;
    D3D11_SUBRESOURCE_DATA init={pixels,64,1024};
    ComPtr<ID3D11Texture2D> in,out,read;
    if (!step("BGRA-texture",d->CreateTexture2D(&t,&init,&in))) return false;
    t.Format=DXGI_FORMAT_NV12;
    if (!step("NV12-texture",d->CreateTexture2D(&t,nullptr,&out))) return false;
    t.BindFlags=0; t.Usage=D3D11_USAGE_STAGING; t.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    if (!step("NV12-staging",d->CreateTexture2D(&t,nullptr,&read))) return false;
    ComPtr<ID3D11VideoProcessorInputView> iv;
    ComPtr<ID3D11VideoProcessorOutputView> ov;
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC id={};
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC od={};
    id.ViewDimension=D3D11_VPIV_DIMENSION_TEXTURE2D;
    od.ViewDimension=D3D11_VPOV_DIMENSION_TEXTURE2D;
    if (!step("input-view",vd->CreateVideoProcessorInputView(in.Get(),e.Get(),&id,&iv)) ||
        !step("output-view",vd->CreateVideoProcessorOutputView(out.Get(),e.Get(),&od,&ov))) return false;
    RECT rect={0,0,16,16};
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE input={},output={};
    output.YCbCr_Matrix=1; output.Nominal_Range=1;
    vc->VideoProcessorSetStreamSourceRect(processor.Get(),0,TRUE,&rect);
    vc->VideoProcessorSetStreamDestRect(processor.Get(),0,TRUE,&rect);
    vc->VideoProcessorSetOutputTargetRect(processor.Get(),TRUE,&rect);
    vc->VideoProcessorSetStreamColorSpace(processor.Get(),0,&input);
    vc->VideoProcessorSetOutputColorSpace(processor.Get(),&output);
    D3D11_VIDEO_PROCESSOR_STREAM stream={};
    stream.Enable=TRUE; stream.pInputSurface=iv.Get();
    if (!step("blt",vc->VideoProcessorBlt(processor.Get(),ov.Get(),0,1,&stream))) return false;
    c->CopyResource(read.Get(),out.Get());
    D3D11_MAPPED_SUBRESOURCE map={};
    if (!step("map",c->Map(read.Get(),0,D3D11_MAP_READ,0,&map))) return false;
    static const int expected[][3]={{63,102,240},{173,42,26},{32,240,118},{235,128,128}};
    unsigned bad[2]={};
    if(!map.pData || map.RowPitch<16) { c->Unmap(read.Get(),0); return false; }
    for(unsigned y=0;y<24;++y) for(unsigned x=0;x<16;++x) {
        int got=((const BYTE*)map.pData)[size_t(y)*map.RowPitch+x];
        if(std::abs(got-expected[x/4][y<16?0:1+x%2])>1) ++bad[y>=16];
    }
    c->Unmap(read.Get(),0);
    printf("RESULT luma-mismatches=%u\nRESULT chroma-mismatches=%u\n",bad[0],bad[1]);
    return !bad[0] && !bad[1];
}
int main()
{
    bool ok=run();
    puts(ok?"RESULT vidproc_643 PASS":"RESULT vidproc_643 FAIL");
    return ok?0:1;
}
