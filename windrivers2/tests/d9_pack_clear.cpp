// https://learn.microsoft.com/en-us/windows/win32/api/d3d9/nf-d3d9-idirect3ddevice9-clear
#include "d9_pack.hpp"
static void test(Fixture &f) {
    DWORD flags=D3DCLEAR_TARGET|D3DCLEAR_ZBUFFER|D3DCLEAR_STENCIL;
    HR(f.dev->Clear(0,nullptr,flags,blue,1,0));
    D3DRECT rects[]={{4,4,12,16},{20,4,28,16}};
    HR(f.dev->Clear(2,rects,flags,red,.25f,3));
    f.pixel(4,4,red); f.pixel(27,15,red); f.pixel(12,8,blue);
    f.state(D3DRS_ZENABLE,TRUE); f.state(D3DRS_ZFUNC,D3DCMP_LESS);
    f.rect(0,0,32,32,green);
    f.pixel(8,8,red); f.pixel(16,8,green);
    f.state(D3DRS_ZENABLE,FALSE); f.state(D3DRS_STENCILENABLE,TRUE);
    f.state(D3DRS_STENCILFUNC,D3DCMP_EQUAL); f.state(D3DRS_STENCILREF,3);
    f.rect(0,0,32,32,white);
    f.pixel(8,8,white); f.pixel(24,8,white); f.pixel(16,8,green);
}
int main(){return run("d9-pack-clear",true,test);}
