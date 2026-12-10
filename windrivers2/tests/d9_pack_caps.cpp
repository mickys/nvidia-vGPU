#include "d9_pack.hpp"
#include <initializer_list>
// CheckDeviceState is the 9Ex cooperative-level API. ResetEx is legal while healthy.
// A classic windowed HAL provides the lost/not-reset state machine that 9Ex lacks.
// https://learn.microsoft.com/windows/win32/api/d3d9/nf-d3d9-idirect3ddevice9-reset
static void classic_reset(Fixture &f) {
    ComPtr<IDirect3D9> runtime;
    runtime.Attach(Direct3DCreate9(D3D_SDK_VERSION));
    if(!runtime) throw false;
    UINT adapter;
    HR(probe_d3d9_select(runtime.Get(),PROBE_OURS,&adapter));
    ComPtr<IDirect3DDevice9> device;
    auto params=f.pp;
    params.BackBufferWidth=32; params.BackBufferHeight=32;
    HR(runtime->CreateDevice(adapter,D3DDEVTYPE_HAL,f.window,D3DCREATE_HARDWARE_VERTEXPROCESSING,&params,&device));
    ComPtr<IDirect3DSurface9> held;
    HR(device->GetBackBuffer(0,0,D3DBACKBUFFER_TYPE_MONO,&held));
    params.BackBufferWidth=40; params.BackBufferHeight=40;
    auto attempt=params;
    HRESULT refused=device->Reset(&attempt);
    if(SUCCEEDED(refused)) throw false;
    HRESULT state=device->TestCooperativeLevel();
    printf("classic retained-buffer reset=%08lx cooperative=%08lx\n",(DWORD)refused,(DWORD)state);
    held.Reset();
    if(state!=D3DERR_DEVICELOST && state!=D3DERR_DEVICENOTRESET) throw false;
    for(int retry=0; state==D3DERR_DEVICELOST && retry<40; ++retry) {
        Sleep(25);
        state=device->TestCooperativeLevel();
    }
    if(state!=D3DERR_DEVICENOTRESET) throw false;
    HR(device->Reset(&params));
    HR(device->TestCooperativeLevel());
    HR(device->GetBackBuffer(0,0,D3DBACKBUFFER_TYPE_MONO,&held));
    D3DSURFACE_DESC desc;
    HR(held->GetDesc(&desc));
    if(desc.Width!=40 || desc.Height!=40) throw false;
}
static void test(Fixture &f) {
    D3DCAPS9 caps; HR(f.dev->GetDeviceCaps(&caps));
    printf("caps VS=%08lx PS=%08lx textureMax=%lux%lu blendStages=%lu streams=%lu zcmp=%08lx raster=%08lx\n",
           caps.VertexShaderVersion,caps.PixelShaderVersion,caps.MaxTextureWidth,caps.MaxTextureHeight,
           caps.MaxTextureBlendStages,caps.MaxStreams,caps.ZCmpCaps,caps.RasterCaps);
    D3DDISPLAYMODE mode; HR(f.api->GetAdapterDisplayMode(f.adapter,&mode));
    bool consistent=caps.AdapterOrdinal==f.adapter && caps.DeviceType==D3DDEVTYPE_HAL &&
                    caps.MaxTextureWidth>=16 && caps.MaxTextureHeight>=16 && caps.MaxStreams>=1;
    const D3DFORMAT formats[]={argb,D3DFMT_X8R8G8B8,D3DFMT_R5G6B5,D3DFMT_A8,D3DFMT_L8,D3DFMT_A16B16G16R16F,D3DFMT_D24S8};
    for(auto fmt:formats) for(DWORD usage:{0ul,(DWORD)D3DUSAGE_RENDERTARGET,(DWORD)D3DUSAGE_DEPTHSTENCIL}) {
        HRESULT query=f.api->CheckDeviceFormat(f.adapter,D3DDEVTYPE_HAL,mode.Format,usage,D3DRTYPE_TEXTURE,fmt);
        ComPtr<IDirect3DTexture9> tex;
        HRESULT create=f.dev->CreateTexture(16,16,1,usage,fmt,D3DPOOL_DEFAULT,&tex,nullptr);
        printf("texture fmt=%d usage=%08lx query=%08lx create=%08lx\n",fmt,usage,(DWORD)query,(DWORD)create);
        if(SUCCEEDED(query)!=SUCCEEDED(create)) consistent=false;
    }
    f.pixel(16,16,black);
    ComPtr<IDirect3DSurface9> back;
    HR(f.dev->GetBackBuffer(0,0,D3DBACKBUFFER_TYPE_MONO,&back));
    HR(f.dev->SetRenderTarget(0,back.Get())); back.Reset(); f.target.Reset(); f.read.Reset();
    HRESULT state=f.dev->CheckDeviceState(f.window);
    printf("pre-reset CheckDeviceState=%08lx\n",(DWORD)state);
    if(state!=D3DERR_DEVICELOST && state!=D3DERR_DEVICEHUNG) HR(state);
    f.pp.BackBufferWidth=48; f.pp.BackBufferHeight=48;
    HR(f.dev->ResetEx(&f.pp,nullptr)); HR(f.dev->CheckDeviceState(f.window));
    HR(f.dev->GetBackBuffer(0,0,D3DBACKBUFFER_TYPE_MONO,&back));
    D3DSURFACE_DESC desc; HR(back->GetDesc(&desc));
    if(desc.Width!=48 || desc.Height!=48) throw false;
    f.targets(false); HR(f.dev->Clear(0,nullptr,D3DCLEAR_TARGET,green,1,0)); f.pixel(16,16,green);
    classic_reset(f);
    if(!consistent) throw false;
}
int main(){return run("d9-pack-caps",false,test);}
