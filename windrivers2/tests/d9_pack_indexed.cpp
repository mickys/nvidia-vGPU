#include "d9_pack.hpp"
static void test(Fixture &f) {
    struct Vertex {float x,y,z; DWORD color;};
    Vertex vertices[]={{8,8,.5,red},{-1,-1,.5,green},{1,-1,.5,green},{-1,1,.5,green}};
    WORD indices[]={2,3,1};
    ComPtr<IDirect3DVertexBuffer9> vb;
    ComPtr<IDirect3DIndexBuffer9> ib;
    DWORD fmt=D3DFVF_XYZ|D3DFVF_DIFFUSE;
    HR(f.dev->CreateVertexBuffer(sizeof(vertices),0,fmt,D3DPOOL_DEFAULT,&vb,nullptr));
    HR(f.dev->CreateIndexBuffer(sizeof(indices),0,D3DFMT_INDEX16,D3DPOOL_DEFAULT,&ib,nullptr));
    void *p;
    HR(vb->Lock(0,0,&p,0)); memcpy(p,vertices,sizeof(vertices)); HR(vb->Unlock());
    HR(ib->Lock(0,0,&p,0)); memcpy(p,indices,sizeof(indices)); HR(ib->Unlock());
    D3DMATRIX world={},view={},proj={};
    world._11=world._22=world._33=world._44=1;
    view=proj=world; world._41=1; view._42=1; proj._11=proj._22=.5f;
    HR(f.dev->SetTransform(D3DTS_WORLD,&world)); HR(f.dev->SetTransform(D3DTS_VIEW,&view));
    HR(f.dev->SetTransform(D3DTS_PROJECTION,&proj));
    HR(f.dev->SetStreamSource(0,vb.Get(),0,sizeof(Vertex))); HR(f.dev->SetIndices(ib.Get()));
    HR(f.dev->SetFVF(fmt)); HR(f.dev->BeginScene());
    HR(f.dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST,0,1,3,0,1)); HR(f.dev->EndScene());
    f.pixel(20,12,green); f.pixel(29,3,black); f.pixel(12,12,black); f.pixel(20,20,black);
}
int main(){return run("d9-pack-indexed",false,test);}
