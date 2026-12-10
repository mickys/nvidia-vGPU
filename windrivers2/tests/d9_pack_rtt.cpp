// https://learn.microsoft.com/en-us/windows/win32/api/d3d9/nf-d3d9-idirect3ddevice9-stretchrect
#include "d9_pack.hpp"
static void test(Fixture &f) {
    ComPtr<IDirect3DTexture9> tex;
    ComPtr<IDirect3DSurface9> level,copy;
    HR(f.dev->CreateTexture(32,32,1,D3DUSAGE_RENDERTARGET,argb,D3DPOOL_DEFAULT,&tex,nullptr));
    HR(tex->GetSurfaceLevel(0,&level));
    HR(f.dev->SetRenderTarget(0,level.Get())); HR(f.dev->Clear(0,nullptr,D3DCLEAR_TARGET,blue,1,0));
    f.rect(0,0,16,32,red);
    HR(f.dev->SetRenderTarget(0,f.target.Get())); f.texture(tex.Get());
    f.rect(0,0,16,32,white,.5f,.25f); f.rect(16,0,32,32,white,.5f,.75f);
    f.pixel(8,16,red); f.pixel(24,16,blue);
    HR(f.dev->SetTexture(0,nullptr));
    HR(f.dev->CreateRenderTarget(32,32,argb,D3DMULTISAMPLE_NONE,0,FALSE,&copy,nullptr));
    HR(f.dev->ColorFill(copy.Get(),nullptr,green));
    RECT left={0,0,16,32},right={16,0,32,32};
    HR(f.dev->StretchRect(f.target.Get(),&left,copy.Get(),&right,D3DTEXF_POINT));
    HR(f.dev->StretchRect(copy.Get(),nullptr,f.target.Get(),nullptr,D3DTEXF_NONE));
    f.pixel(8,16,green); f.pixel(24,16,red);
}
int main(){return run("d9-pack-rtt",false,test);}
