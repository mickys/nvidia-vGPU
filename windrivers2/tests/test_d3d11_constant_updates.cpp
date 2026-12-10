// SPDX-License-Identifier: MIT
#include "functional.hpp"
static void test(Fixture &f){
    auto dynamic=f.buffer(16,D3D11_BIND_CONSTANT_BUFFER,nullptr,true);
    for(UINT i=0;i<1000;i++){
        float color[]={(i&255)/255.f,((i>>8)+1)/255.f,(i%7)/255.f,1};
        ID3D11Buffer *cb=(i%2)?dynamic.Get():f.constants.Get();
        if(i%2){
            D3D11_MAPPED_SUBRESOURCE m={};OK(f.c->Map(cb,0,D3D11_MAP_WRITE_DISCARD,0,&m));
            std::memcpy(m.pData,color,sizeof(color));f.c->Unmap(cb,0);
        }else f.c->UpdateSubresource(cb,0,nullptr,color,0,0);
        f.c->PSSetConstantBuffers(0,1,&cb);f.viewport(float(i%width),float(i/width),1,1);f.draw();
    }
    f.snapshot();
    for(int i=0;i<1000;i++)f.expect(i%width,i/width,{i&255,(i>>8)+1,i%7,255},0);
}
int main(){return run("d3d11-constant-updates",test);}
