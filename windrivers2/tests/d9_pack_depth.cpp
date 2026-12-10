// https://learn.microsoft.com/en-us/windows/win32/direct3d9/depth-bias
#include "d9_pack.hpp"
// Microsoft Learn, Depth Bias (Direct3D 9): offset = slope * slopeBias + constantBias.
static void test(Fixture &f) {
    f.state(D3DRS_ZENABLE,TRUE);
    f.state(D3DRS_ZFUNC,D3DCMP_ALWAYS); f.rect(0,0,32,32,blue);
    f.state(D3DRS_ZWRITEENABLE,FALSE);
    const D3DCMPFUNC funcs[]={D3DCMP_NEVER,D3DCMP_LESS,D3DCMP_EQUAL,D3DCMP_LESSEQUAL,
        D3DCMP_GREATER,D3DCMP_NOTEQUAL,D3DCMP_GREATEREQUAL,D3DCMP_ALWAYS};
    const int mask[]={0,1,2,3,4,5,6,7};
    for(int row=0;row<8;++row) {
        f.state(D3DRS_ZFUNC,funcs[row]);
        for(int col=0;col<3;++col) {
            f.rect(col*8,row*4,col*8+8,row*4+4,green,.25f*(col+1));
            f.pixel(col*8+3,row*4+2,(mask[row]&(1<<col))?green:blue);
        }
    }
    f.state(D3DRS_ZFUNC,D3DCMP_LESS);
    for(int i=0;i<2;++i) {
        float bias=i?.125f:-.125f; DWORD bits; memcpy(&bits,&bias,4);
        f.state(D3DRS_DEPTHBIAS,bits); f.rect(24,i*16,32,i*16+16,red);
        f.pixel(28,8+i*16,i?blue:red);
    }
}
int main(){return run("d9-pack-depth",true,test);}
