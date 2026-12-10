// SPDX-License-Identifier: MIT
#include "d3d9_shader_frame.hpp"

static int check_fixed_frame()
{
    HWND window=CreateWindowA("STATIC","fixed function",WS_OVERLAPPEDWINDOW,
        0,0,64,64,nullptr,nullptr,nullptr,nullptr);
    FrameObject<IDirect3D9> runtime{Direct3DCreate9(D3D_SDK_VERSION)};
    FrameObject<IDirect3DDevice9> dev;
    D3DPRESENT_PARAMETERS pp{};
    pp.Windowed=TRUE; pp.SwapEffect=D3DSWAPEFFECT_DISCARD; pp.hDeviceWindow=window;
    pp.BackBufferFormat=D3DFMT_X8R8G8B8; pp.BackBufferWidth=pp.BackBufferHeight=32;
#define CHECK_HR(expr) do { HRESULT hr=(expr); if (FAILED(hr)) { \
    fprintf(stderr,"%s returned %08lx\n",#expr,(unsigned long)hr); return 1; } } while (0)
    CHECK_HR(probe_d3d9_create(runtime.p,PROBE_OURS,window,D3DCREATE_HARDWARE_VERTEXPROCESSING,&pp,&dev.p));
    FrameObject<IDirect3DSurface9> rt,read;
    CHECK_HR(dev->CreateRenderTarget(32,32,D3DFMT_A8R8G8B8,D3DMULTISAMPLE_NONE,0,FALSE,&rt.p,nullptr));
    CHECK_HR(dev->SetRenderTarget(0,rt.p));
    D3DMATRIX identity{}; for (int i=0;i<4;++i) identity.m[i][i]=1;
    D3DMATRIX world=identity,view=identity,projection=identity;
    world._11=.5f; view._41=.25f; projection._22=.5f;
    CHECK_HR(dev->SetTransform(D3DTS_WORLD,&world));
    CHECK_HR(dev->SetTransform(D3DTS_VIEW,&view));
    CHECK_HR(dev->SetTransform(D3DTS_PROJECTION,&projection));
    CHECK_HR(dev->SetFVF(D3DFVF_XYZ|D3DFVF_NORMAL|D3DFVF_DIFFUSE|D3DFVF_TEX1));
    D3DLIGHT9 light{}; light.Type=D3DLIGHT_DIRECTIONAL;
    light.Direction.z=1; light.Diffuse={1,1,1,1};
    D3DMATERIAL9 mat{}; mat.Diffuse={1,1,1,1};
    CHECK_HR(dev->SetMaterial(&mat));
    CHECK_HR(dev->SetLight(0,&light)); CHECK_HR(dev->LightEnable(0,TRUE));
    CHECK_HR(dev->SetRenderState(D3DRS_LIGHTING,TRUE));
    CHECK_HR(dev->SetRenderState(D3DRS_COLORVERTEX,TRUE));
    CHECK_HR(dev->SetRenderState(D3DRS_DIFFUSEMATERIALSOURCE,D3DMCS_COLOR1));
    CHECK_HR(dev->SetRenderState(D3DRS_CULLMODE,D3DCULL_NONE));
    CHECK_HR(dev->SetRenderState(D3DRS_ZENABLE,FALSE));
    FrameObject<IDirect3DTexture9> tex;
    CHECK_HR(dev->CreateTexture(1,1,1,D3DUSAGE_DYNAMIC,D3DFMT_A8R8G8B8,D3DPOOL_DEFAULT,&tex.p,nullptr));
    D3DLOCKED_RECT lock{};
    CHECK_HR(tex->LockRect(0,&lock,nullptr,0));
    *static_cast<DWORD *>(lock.pBits)=0xffff80ff;
    CHECK_HR(tex->UnlockRect(0)); CHECK_HR(dev->SetTexture(0,tex.p));
    CHECK_HR(dev->SetTextureStageState(0,D3DTSS_COLOROP,D3DTOP_MODULATE));
    struct Vertex {float x,y,z,nx,ny,nz;DWORD color;float u,v;};
    Vertex v[]={{-1,1,.5f,0,0,-1,0xff00ff00,0,0},{1,1,.5f,0,0,-1,0xff00ff00,1,0},
        {-1,-1,.5f,0,0,-1,0xff00ff00,0,1},{1,-1,.5f,0,0,-1,0xff00ff00,1,1}};
    CHECK_HR(dev->Clear(0,nullptr,D3DCLEAR_TARGET,0xff000010,1,0));
    CHECK_HR(dev->BeginScene());
    CHECK_HR(dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP,2,v,sizeof(Vertex)));
    CHECK_HR(dev->EndScene());
    CHECK_HR(dev->CreateOffscreenPlainSurface(32,32,D3DFMT_A8R8G8B8,D3DPOOL_SYSTEMMEM,&read.p,nullptr));
    CHECK_HR(dev->GetRenderTargetData(rt.p,read.p)); CHECK_HR(read->LockRect(&lock,nullptr,D3DLOCK_READONLY));
    unsigned wrong=0;
    for (int y=0;y<32;++y) {
        auto row=reinterpret_cast<const DWORD *>(static_cast<const BYTE *>(lock.pBits)+y*lock.Pitch);
        for (int x=0;x<32;++x) wrong+=row[x]!=(x>=12 && x<28 && y>=8 && y<24 ? 0xff008000u : 0xff000010u);
    }
    CHECK_HR(read->UnlockRect());
    printf("wrong=%u\n",wrong);
    return wrong!=0;
}
int main() {return d3d9_verdict("d3d9-shader-frame-fixedlight",check_fixed_frame()==0);}
