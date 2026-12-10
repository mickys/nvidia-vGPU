// SPDX-License-Identifier: MIT
#pragma once
#include "native_harness/d3d.h"
#include <wrl/client.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
using Microsoft::WRL::ComPtr;
inline void check(HRESULT hr,const char *op,int line) {
    if (FAILED(hr)) { std::printf("line %d %s hr=%08lx\n",line,op,(unsigned long)hr); throw false; }
}
#define HR(call) check((call),#call,__LINE__)
constexpr DWORD black=0xff000000, red=0xffff0000, green=0xff00ff00, blue=0xff0000ff, white=0xffffffff;
constexpr D3DFORMAT argb=D3DFMT_A8R8G8B8;
struct Screen {float x,y,z,w; DWORD color; float u,v;};
struct Fixture {
    HWND window=nullptr;
    ComPtr<IDirect3D9Ex> api;
    ComPtr<IDirect3DDevice9Ex> dev;
    ComPtr<IDirect3DSurface9> target,read,depth;
    UINT adapter=0;
    D3DPRESENT_PARAMETERS pp={};
    ~Fixture() { if(window) { depth.Reset();read.Reset();target.Reset();dev.Reset();DestroyWindow(window); } }
    void targets(bool withDepth) {
        HR(dev->CreateRenderTarget(32,32,argb,D3DMULTISAMPLE_NONE,0,FALSE,&target,nullptr));
        HR(dev->SetRenderTarget(0,target.Get()));
        HR(dev->CreateOffscreenPlainSurface(32,32,argb,D3DPOOL_SYSTEMMEM,&read,nullptr));
        if(withDepth) {
            HR(dev->CreateDepthStencilSurface(32,32,D3DFMT_D24S8,D3DMULTISAMPLE_NONE,0,FALSE,&depth,nullptr));
            HR(dev->SetDepthStencilSurface(depth.Get()));
        }
        HR(dev->Clear(0,nullptr,D3DCLEAR_TARGET,black,1,0));
        state(D3DRS_ZENABLE,FALSE); state(D3DRS_LIGHTING,FALSE); state(D3DRS_CULLMODE,D3DCULL_NONE);
    }
    void init(bool withDepth) {
        HR(Direct3DCreate9Ex(D3D_SDK_VERSION,&api));
        HR(probe_d3d9_select(api.Get(),PROBE_OURS,&adapter));
        window=CreateWindowA("STATIC","D3D9 pack",WS_POPUP|WS_VISIBLE,0,0,32,32,nullptr,nullptr,GetModuleHandleA(nullptr),nullptr);
        if(!window) throw false;
        pp.Windowed=TRUE; pp.hDeviceWindow=window; pp.SwapEffect=D3DSWAPEFFECT_DISCARD;
        pp.BackBufferWidth=32; pp.BackBufferHeight=32; pp.BackBufferFormat=D3DFMT_UNKNOWN;
        HR(api->CreateDeviceEx(adapter,D3DDEVTYPE_HAL,window,D3DCREATE_HARDWARE_VERTEXPROCESSING,&pp,nullptr,&dev));
        if(!probe_d3d9_verify(dev.Get(),PROBE_OURS,adapter)) throw false;
        targets(withDepth);
    }
    void state(D3DRENDERSTATETYPE key,DWORD value) { HR(dev->SetRenderState(key,value)); }
    void stage(D3DTEXTURESTAGESTATETYPE key,DWORD value) { HR(dev->SetTextureStageState(0,key,value)); }
    void sampler(D3DSAMPLERSTATETYPE key,DWORD value) { HR(dev->SetSamplerState(0,key,value)); }
    void rect(float l,float t,float r,float b,DWORD color,float z=.5f,float u=.5f,float v=.5f) {
        Screen vertices[]={{l,t,z,1,color,u,v},{r,t,z,1,color,u,v},{l,b,z,1,color,u,v},{r,b,z,1,color,u,v}};
        HR(dev->SetFVF(D3DFVF_XYZRHW|D3DFVF_DIFFUSE|D3DFVF_TEX1));
        HR(dev->BeginScene());
        HR(dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP,2,vertices,sizeof(Screen)));
        HR(dev->EndScene());
    }
    void pixel(int x,int y,DWORD expected,int tolerance=0,bool alpha=false) {
        HR(dev->GetRenderTargetData(target.Get(),read.Get()));
        D3DLOCKED_RECT lock={};
        HR(read->LockRect(&lock,nullptr,D3DLOCK_READONLY));
        DWORD got;
        memcpy(&got,(BYTE*)lock.pBits+y*lock.Pitch+4*x,4);
        HR(read->UnlockRect());
        for(int shift=0; shift<(alpha?32:24);shift+=8) {
            if(abs(int((got>>shift)&255)-int((expected>>shift)&255))>tolerance) {
                printf("pixel (%d,%d) actual=%08lx expected=%08lx tolerance=%d\n",x,y,got,expected,tolerance);
                throw false;
            }
        }
    }
    void texture(IDirect3DTexture9 *tex) {
        HR(dev->SetTexture(0,tex));
        stage(D3DTSS_COLORARG1,D3DTA_TEXTURE); stage(D3DTSS_COLORARG2,D3DTA_DIFFUSE);
        stage(D3DTSS_COLOROP,D3DTOP_SELECTARG1);
        stage(D3DTSS_ALPHAARG1,D3DTA_TEXTURE); stage(D3DTSS_ALPHAOP,D3DTOP_SELECTARG1);
        sampler(D3DSAMP_MINFILTER,D3DTEXF_POINT); sampler(D3DSAMP_MAGFILTER,D3DTEXF_POINT);
    }
};
inline int run(const char *name,bool depth,void (*test)(Fixture&)) {
    bool pass=false;
    try { Fixture f; f.init(depth); test(f); pass=true; } catch(bool) {}
    printf("RESULT %s %s\n",name,pass?"PASS":"FAIL");
    return pass?0:1;
}
