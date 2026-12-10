// https://learn.microsoft.com/en-us/windows/win32/direct3d9/texture-blending-operations-and-arguments
#include "d9_pack.hpp"
static void test(Fixture &f) {
    ComPtr<IDirect3DTexture9> src,tex;
    HR(f.dev->CreateTexture(2,1,1,0,argb,D3DPOOL_SYSTEMMEM,&src,nullptr));
    HR(f.dev->CreateTexture(2,1,1,0,argb,D3DPOOL_DEFAULT,&tex,nullptr));
    D3DLOCKED_RECT lock; HR(src->LockRect(0,&lock,nullptr,0));
    DWORD colors[]={0xff804000,blue}; memcpy(lock.pBits,colors,sizeof(colors)); HR(src->UnlockRect(0));
    HR(f.dev->UpdateTexture(src.Get(),tex.Get())); f.texture(tex.Get());
    f.sampler(D3DSAMP_ADDRESSU,D3DTADDRESS_WRAP);
    f.rect(0,0,32,32,white,.5f,1.25f); f.pixel(16,16,colors[0]);
    f.sampler(D3DSAMP_ADDRESSU,D3DTADDRESS_CLAMP);
    f.rect(0,0,32,32,white,.5f,1.25f); f.pixel(16,16,blue);
    f.stage(D3DTSS_COLOROP,D3DTOP_MODULATE);
    f.rect(0,0,32,32,0xff808000,.5f,.25f); f.pixel(16,16,0xff402000,1);
    f.stage(D3DTSS_COLOROP,D3DTOP_ADD);
    f.rect(0,0,32,32,0xffc01020,.5f,.25f); f.pixel(16,16,0xffff5020,1);
    f.stage(D3DTSS_COLOROP,D3DTOP_SELECTARG1);
    f.sampler(D3DSAMP_MAGFILTER,D3DTEXF_LINEAR); f.sampler(D3DSAMP_MINFILTER,D3DTEXF_LINEAR);
    f.rect(0,0,32,32,white); f.pixel(16,16,0xff402080,2);
}
int main(){return run("d9-pack-texture",false,test);}
