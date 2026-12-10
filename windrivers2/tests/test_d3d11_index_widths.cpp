// SPDX-License-Identifier: MIT
#include "functional.hpp"
static void test(Fixture &f){
    const float p[]={0,0,-.8f,-.8f,.8f,-.8f,0,.8f}, data[]={0,0,1,0};
    auto vb=f.buffer(sizeof(p),D3D11_BIND_VERTEX_BUFFER,p),attrs=f.buffer(sizeof(data),D3D11_BIND_VERTEX_BUFFER,data);
    f.geometry(vb.Get(),attrs.Get());
    const unsigned short narrow[]={0,1,2};const unsigned wide[]={2,3,4};
    auto a=f.buffer(sizeof(narrow),D3D11_BIND_INDEX_BUFFER,narrow),b=f.buffer(sizeof(wide),D3D11_BIND_INDEX_BUFFER,wide);
    for(int i=0;i<2;i++){
        f.clear();f.c->IASetIndexBuffer(i?b.Get():a.Get(),i?DXGI_FORMAT_R32_UINT:DXGI_FORMAT_R16_UINT,0);
        f.c->DrawIndexed(3,0,i?-1:1);f.snapshot();f.expect(20,7,{0,255,0,255});f.expect(0,0,{});
    }
}
int main(){return run("d3d11-index-widths",test);}
