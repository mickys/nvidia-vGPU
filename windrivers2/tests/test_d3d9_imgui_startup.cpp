// SPDX-License-Identifier: MIT
#include "d3d9_shader_frame.hpp"

#define REQUIRE(call) do { HRESULT hr=(call); if (FAILED(hr)) { \
    fprintf(stderr,"%s returned %08lx\n",#call,(unsigned long)hr); return false; } } while (0)

struct GuiVertex { float x,y,z; DWORD color; float u,v,u1,v1; };

static bool frame(IDirect3DDevice9 *dev, UINT width, UINT height)
{
    FrameObject<IDirect3DVertexBuffer9> vb;
    FrameObject<IDirect3DIndexBuffer9> ib;
    FrameObject<IDirect3DTexture9> font, overlay;
    const bool two_stages=width!=32;
    FrameObject<IDirect3DStateBlock9> block;
    const DWORD fvf=D3DFVF_XYZ|D3DFVF_DIFFUSE|D3DFVF_TEX2;
    const GuiVertex vertices[]={{}, {0,0,.5f,0x80ffffff,0,0,.75f,.5f},{16,0,.5f,0x80ffffff,1,0,.75f,.5f},
        {0,16,.5f,0x80ffffff,0,1,.75f,.5f},{16,16,.5f,0x80ffffff,1,1,.75f,.5f}};
    const WORD indices[]={0,1,2,2,1,3};
    const UINT primitives=two_stages ? 65535 : 2;
    const UINT index_bytes=primitives*3*sizeof(WORD);
    REQUIRE(dev->CreateVertexBuffer(sizeof(vertices),D3DUSAGE_DYNAMIC|D3DUSAGE_WRITEONLY,
        fvf,D3DPOOL_DEFAULT,&vb.p,nullptr));
    REQUIRE(dev->CreateIndexBuffer(index_bytes,D3DUSAGE_DYNAMIC|D3DUSAGE_WRITEONLY,
        D3DFMT_INDEX16,D3DPOOL_DEFAULT,&ib.p,nullptr));
    REQUIRE(dev->CreateTexture(1,1,1,D3DUSAGE_DYNAMIC,D3DFMT_A8R8G8B8,D3DPOOL_DEFAULT,&font.p,nullptr));
    D3DLOCKED_RECT lock={};
    REQUIRE(font->LockRect(0,&lock,nullptr,0));
    *static_cast<DWORD *>(lock.pBits)=0xff00ff00;
    REQUIRE(font->UnlockRect(0));
    if (two_stages) {
        REQUIRE(dev->CreateTexture(2,1,1,D3DUSAGE_DYNAMIC,D3DFMT_A8R8G8B8,D3DPOOL_DEFAULT,&overlay.p,nullptr));
        REQUIRE(overlay->LockRect(0,&lock,nullptr,0));
        DWORD *texels=static_cast<DWORD *>(lock.pBits);
        texels[0]=0xff0000ff; texels[1]=0xffff0000;
        REQUIRE(overlay->UnlockRect(0));
    }
    REQUIRE(dev->Clear(0,nullptr,D3DCLEAR_TARGET|D3DCLEAR_ZBUFFER,0xff000000,1,0));
    REQUIRE(dev->CreateStateBlock(D3DSBT_ALL,&block.p));
    REQUIRE(block->Capture());
    void *data;
    REQUIRE(vb->Lock(0,sizeof(vertices),&data,D3DLOCK_DISCARD)); memcpy(data,vertices,sizeof(vertices));
    REQUIRE(vb->Unlock()); REQUIRE(ib->Lock(0,index_bytes,&data,D3DLOCK_DISCARD));
    memset(data,0,index_bytes);
    memcpy(static_cast<BYTE *>(data)+index_bytes-sizeof(indices),indices,sizeof(indices)); REQUIRE(ib->Unlock());
    REQUIRE(dev->BeginScene());
    REQUIRE(dev->SetVertexShader(nullptr)); REQUIRE(dev->SetPixelShader(nullptr));
    REQUIRE(dev->SetStreamSource(0,vb.p,0,sizeof(GuiVertex))); REQUIRE(dev->SetIndices(ib.p));
    REQUIRE(dev->SetFVF(fvf));
    D3DMATRIX identity{}; for (int i=0;i<4;++i) identity.m[i][i]=1;
    D3DMATRIX proj=identity;
    proj._11=2.f/width; proj._22=-2.f/height;
    proj._41=-1.f-1.f/width; proj._42=1.f+1.f/height;
    REQUIRE(dev->SetTransform(D3DTS_WORLD,&identity)); REQUIRE(dev->SetTransform(D3DTS_VIEW,&identity));
    REQUIRE(dev->SetTransform(D3DTS_PROJECTION,&proj));
    REQUIRE(dev->SetRenderState(D3DRS_ZENABLE,FALSE)); REQUIRE(dev->SetRenderState(D3DRS_LIGHTING,FALSE));
    REQUIRE(dev->SetRenderState(D3DRS_CULLMODE,D3DCULL_NONE));
    REQUIRE(dev->SetRenderState(D3DRS_ALPHABLENDENABLE,TRUE));
    REQUIRE(dev->SetRenderState(D3DRS_SRCBLEND,D3DBLEND_SRCALPHA));
    REQUIRE(dev->SetRenderState(D3DRS_DESTBLEND,D3DBLEND_INVSRCALPHA));
    REQUIRE(dev->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE,TRUE));
    REQUIRE(dev->SetRenderState(D3DRS_SRCBLENDALPHA,D3DBLEND_ONE));
    REQUIRE(dev->SetRenderState(D3DRS_DESTBLENDALPHA,D3DBLEND_INVSRCALPHA));
    D3DVIEWPORT9 vp={0,0,width,height,0.f,1.f};
    REQUIRE(dev->SetViewport(&vp));
    REQUIRE(dev->SetRenderState(D3DRS_ZWRITEENABLE,FALSE));
    REQUIRE(dev->SetRenderState(D3DRS_SHADEMODE,D3DSHADE_GOURAUD));
    REQUIRE(dev->SetTexture(0,font.p));
    REQUIRE(dev->SetSamplerState(0,D3DSAMP_MINFILTER,D3DTEXF_LINEAR));
    REQUIRE(dev->SetSamplerState(0,D3DSAMP_MAGFILTER,D3DTEXF_LINEAR));
    REQUIRE(dev->SetSamplerState(0,D3DSAMP_ADDRESSU,D3DTADDRESS_CLAMP));
    REQUIRE(dev->SetSamplerState(0,D3DSAMP_ADDRESSV,D3DTADDRESS_CLAMP));
    REQUIRE(dev->SetTextureStageState(1,D3DTSS_COLOROP,D3DTOP_DISABLE));
    REQUIRE(dev->SetTextureStageState(1,D3DTSS_ALPHAOP,D3DTOP_DISABLE));
    REQUIRE(dev->SetTextureStageState(0,D3DTSS_COLOROP,D3DTOP_MODULATE));
    REQUIRE(dev->SetTextureStageState(0,D3DTSS_COLORARG2,D3DTA_DIFFUSE));
    REQUIRE(dev->SetTextureStageState(0,D3DTSS_ALPHAOP,D3DTOP_MODULATE));
    REQUIRE(dev->SetTextureStageState(0,D3DTSS_ALPHAARG2,D3DTA_DIFFUSE));
    REQUIRE(dev->SetRenderState(D3DRS_SCISSORTESTENABLE,TRUE));
    RECT cut={4,4,12,12}; REQUIRE(dev->SetScissorRect(&cut));
    if (two_stages) {
        REQUIRE(dev->SetTexture(1,overlay.p));
        REQUIRE(dev->SetSamplerState(1,D3DSAMP_MAGFILTER,D3DTEXF_POINT));
        REQUIRE(dev->SetSamplerState(1,D3DSAMP_MINFILTER,D3DTEXF_POINT));
        REQUIRE(dev->SetTextureStageState(1,D3DTSS_TEXCOORDINDEX,1));
        REQUIRE(dev->SetTextureStageState(1,D3DTSS_COLORARG1,D3DTA_TEXTURE));
        REQUIRE(dev->SetTextureStageState(1,D3DTSS_COLORARG2,D3DTA_CURRENT));
        REQUIRE(dev->SetTextureStageState(1,D3DTSS_COLOROP,D3DTOP_ADD));
        REQUIRE(dev->SetTextureStageState(1,D3DTSS_ALPHAARG2,D3DTA_CURRENT));
        REQUIRE(dev->SetTextureStageState(1,D3DTSS_ALPHAOP,D3DTOP_SELECTARG2));
    }
    REQUIRE(dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST,1,0,4,0,primitives));
    REQUIRE(block->Apply()); REQUIRE(dev->EndScene());
    FrameObject<IDirect3DSurface9> back,read;
    REQUIRE(dev->GetBackBuffer(0,0,D3DBACKBUFFER_TYPE_MONO,&back.p));
    D3DSURFACE_DESC desc; REQUIRE(back->GetDesc(&desc));
    REQUIRE(dev->CreateOffscreenPlainSurface(width,height,desc.Format,D3DPOOL_SYSTEMMEM,&read.p,nullptr));
    REQUIRE(dev->GetRenderTargetData(back.p,read.p)); REQUIRE(read->LockRect(&lock,nullptr,D3DLOCK_READONLY));
    unsigned wrong=0;
    for (UINT y=0;y<height;++y) {
        auto row=reinterpret_cast<const DWORD *>(static_cast<const BYTE *>(lock.pBits)+lock.Pitch*y);
        for (UINT x=0;x<width;++x) {
            unsigned rgb=row[x]&0xffffff;
            if (x>=4 && x<12 && y>=4 && y<12) wrong+=two_stages ? (rgb!=0x808000 && rgb!=0x7f7f00) : (rgb!=0x8000 && rgb!=0x7f00);
            else wrong+=rgb!=0;
        }
    }
    REQUIRE(read->UnlockRect()); REQUIRE(dev->Present(nullptr,nullptr,nullptr,nullptr));
    REQUIRE(dev->TestCooperativeLevel());
    printf("imgui-style frame %ux%u wrong=%u\n",width,height,wrong);
    return wrong==0;
}

static bool replay()
{
    HWND window=CreateWindowA("STATIC","imgui startup",WS_POPUP,0,0,32,32,nullptr,nullptr,nullptr,nullptr);
    FrameObject<IDirect3D9> runtime{Direct3DCreate9(D3D_SDK_VERSION)};
    if (!window || !runtime.p) return false;
    UINT adapter=0;
    REQUIRE(probe_d3d9_select(runtime.p,PROBE_OURS,&adapter));
    D3DCAPS9 caps{}; D3DDISPLAYMODE mode{};
    REQUIRE(runtime->GetDeviceCaps(adapter,D3DDEVTYPE_HAL,&caps));
    REQUIRE(runtime->GetAdapterDisplayMode(adapter,&mode));
    REQUIRE(runtime->CheckDepthStencilMatch(adapter,D3DDEVTYPE_HAL,mode.Format,mode.Format,D3DFMT_D16));
    printf("DevCaps=%08lx RasterCaps=%08lx MiscCaps=%08lx intervals=%08lx texture=%lux%lu streams=%lu stride=%lu\n",
        (unsigned long)caps.DevCaps,(unsigned long)caps.RasterCaps,(unsigned long)caps.PrimitiveMiscCaps,
        (unsigned long)caps.PresentationIntervals,(unsigned long)caps.MaxTextureWidth,(unsigned long)caps.MaxTextureHeight,
        (unsigned long)caps.MaxStreams,(unsigned long)caps.MaxStreamStride);
    if (caps.MaxPrimitiveCount<65535 || caps.MaxTextureBlendStages<2 || caps.MaxSimultaneousTextures<2 ||
        !(caps.DevCaps&D3DDEVCAPS_HWTRANSFORMANDLIGHT) || !(caps.RasterCaps&D3DPRASTERCAPS_SCISSORTEST) ||
        !(caps.PrimitiveMiscCaps&D3DPMISCCAPS_SEPARATEALPHABLEND) ||
        !(caps.PresentationIntervals&D3DPRESENT_INTERVAL_ONE)) return false;
    D3DPRESENT_PARAMETERS pp{}; pp.hDeviceWindow=window; pp.Windowed=TRUE; pp.SwapEffect=D3DSWAPEFFECT_DISCARD;
    pp.EnableAutoDepthStencil=TRUE; pp.AutoDepthStencilFormat=D3DFMT_D16; pp.PresentationInterval=D3DPRESENT_INTERVAL_ONE;
    pp.BackBufferWidth=pp.BackBufferHeight=32;
    FrameObject<IDirect3DDevice9> dev;
    REQUIRE(runtime->CreateDevice(adapter,D3DDEVTYPE_HAL,window,D3DCREATE_HARDWARE_VERTEXPROCESSING,&pp,&dev.p));
    if (!frame(dev.p,32,32)) return false;
    pp.BackBufferFormat=D3DFMT_UNKNOWN; pp.BackBufferWidth=48; pp.BackBufferHeight=40;
    REQUIRE(dev->Reset(&pp)); REQUIRE(dev->TestCooperativeLevel());
    return frame(dev.p,48,40);
}

int main() { return d3d9_verdict("d3d9-imgui-startup",replay()); }
