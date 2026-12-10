// SPDX-License-Identifier: MIT
#include "functional.hpp"
static void test(Fixture &f){
    const float p[]={-.36f,-.7f,.36f,-.7f,0,.7f},data[]={-.5f,1,0,0,.5f,0,1,0};
    auto vb=f.buffer(sizeof(p),D3D11_BIND_VERTEX_BUFFER,p),instances=f.buffer(sizeof(data),D3D11_BIND_VERTEX_BUFFER,data);
    f.geometry(vb.Get(),instances.Get());f.c->DrawInstanced(3,2,0,0);f.snapshot();
    f.expect(10,12,{255,0,0,255});f.expect(30,12,{0,255,0,255});f.expect(20,12,{});
}
int main(){return run("d3d11-instance-stream",test);}
