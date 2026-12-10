// https://learn.microsoft.com/en-us/windows/win32/api/d3d9/nf-d3d9-idirect3ddevice9-updatesurface
#include "d9_pack.hpp"
static void test(Fixture &f) {
    struct Format {D3DFORMAT fmt; int bytes; DWORD a,b,expectedA,expectedB;};
    const Format cases[]={
        {argb,4,0x65345678,0x87aabbcc,0x65345678,0x87aabbcc},
        {D3DFMT_X8R8G8B8,4,0x00345678,0x00aabbcc,0xff345678,0xffaabbcc},
        {D3DFMT_R5G6B5,2,0xf800,0x07e0,red,green},
        {D3DFMT_A8,1,0x40,0xc0,0x40404040,0xc0c0c0c0},
        {D3DFMT_L8,1,0x40,0xc0,0xff404040,0xffc0c0c0}};
    for(const Format &c:cases) {
        printf("format=%u\n",(unsigned)c.fmt);
        ComPtr<IDirect3DTexture9> src,dst;
        ComPtr<IDirect3DSurface9> from,to;
        HR(f.dev->CreateTexture(2,2,1,0,c.fmt,D3DPOOL_SYSTEMMEM,&src,nullptr));
        HR(f.dev->CreateTexture(2,2,1,0,c.fmt,D3DPOOL_DEFAULT,&dst,nullptr));
        D3DLOCKED_RECT lock;
        HR(src->LockRect(0,&lock,nullptr,0));
        for(int y=0;y<2;++y) for(int x=0;x<2;++x)
            memcpy((BYTE*)lock.pBits+lock.Pitch*y+x*c.bytes,y?&c.b:&c.a,c.bytes);
        HR(src->UnlockRect(0));
        HR(f.dev->UpdateTexture(src.Get(),dst.Get()));
        f.texture(dst.Get());
        if(c.fmt==D3DFMT_A8) f.stage(D3DTSS_COLORARG1,D3DTA_TEXTURE|D3DTA_ALPHAREPLICATE);
        f.rect(0,0,16,32,white,.5f,.25f,.25f); f.pixel(8,8,c.expectedA,0,true);
        f.rect(16,0,32,32,white,.5f,.75f,.75f); f.pixel(24,8,c.expectedB,0,true);
        HR(f.dev->SetTexture(0,nullptr));
        HR(src->GetSurfaceLevel(0,&from)); HR(dst->GetSurfaceLevel(0,&to));
        RECT row={0,1,2,2}; POINT origin={0,0};
        HR(f.dev->UpdateSurface(from.Get(),&row,to.Get(),&origin));
        HR(f.dev->SetTexture(0,dst.Get()));
        f.rect(0,0,16,32,white,.5f,.25f,.25f); f.pixel(8,8,c.expectedB,0,true);
        HR(f.dev->SetTexture(0,nullptr));
    }
}
int main(){return run("d9-pack-upload",false,test);}
