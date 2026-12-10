// https://learn.microsoft.com/en-us/windows/win32/direct3d9/rasterization-rules
#include "d9_pack.hpp"
static void test(Fixture &f) {
    struct Vertex {float x,y,z,w; DWORD color;};
    Vertex v[]={{0,0,.5,1,red},{32,0,.5,1,green},{0,32,.5,1,blue}};
    HR(f.dev->SetFVF(D3DFVF_XYZRHW|D3DFVF_DIFFUSE));
    HR(f.dev->BeginScene());
    HR(f.dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST,1,v,sizeof(Vertex)));
    HR(f.dev->EndScene());
    f.pixel(8,8,0xff804040,2); f.pixel(28,28,black);
}
int main(){return run("d9-pack-triangle",false,test);}
