#include "d9_pack.hpp"
static void test(Fixture &f) {
    HR(f.dev->Clear(0,nullptr,D3DCLEAR_TARGET,blue,1,0));
    f.stage(D3DTSS_ALPHAOP,D3DTOP_SELECTARG1); f.stage(D3DTSS_ALPHAARG1,D3DTA_DIFFUSE);
    f.stage(D3DTSS_COLOROP,D3DTOP_SELECTARG1); f.stage(D3DTSS_COLORARG1,D3DTA_DIFFUSE);
    f.state(D3DRS_ALPHABLENDENABLE,TRUE);
    f.state(D3DRS_SRCBLEND,D3DBLEND_SRCALPHA); f.state(D3DRS_DESTBLEND,D3DBLEND_INVSRCALPHA);
    f.state(D3DRS_ALPHATESTENABLE,TRUE); f.state(D3DRS_ALPHAFUNC,D3DCMP_GREATER); f.state(D3DRS_ALPHAREF,127);
    f.rect(0,0,16,32,0x7fff0000); f.rect(16,0,32,32,0x80ff0000);
    f.pixel(8,16,blue); f.pixel(24,16,0xff80007f,1);
}
int main(){return run("d9-pack-alpha",false,test);}
