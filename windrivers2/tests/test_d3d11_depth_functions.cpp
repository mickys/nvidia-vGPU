// SPDX-License-Identifier: MIT
#include "functional.hpp"
static void test(Fixture &f){
    auto t=f.texture(DXGI_FORMAT_D32_FLOAT,D3D11_BIND_DEPTH_STENCIL);
    ComPtr<ID3D11DepthStencilView> ds;OK(f.d->CreateDepthStencilView(t.Get(),nullptr,&ds));f.bind(f.target.Get(),ds.Get());
    // Bits correspond to incoming 0.5 greater than, equal to, or less than the clear value.
    const unsigned masks[]={0,4,2,6,1,5,3,7};
    for(int fn=1;fn<=8;fn++){
        D3D11_DEPTH_STENCIL_DESC state={};state.DepthEnable=TRUE;state.DepthFunc=(D3D11_COMPARISON_FUNC)fn;
        f.depthState(state,0);
        for(int i=0;i<3;i++){
            f.clear();f.c->ClearDepthStencilView(ds.Get(),D3D11_CLEAR_DEPTH,.25f*(i+1),0);
            f.draw();f.snapshot();f.expect(20,12,(masks[fn-1]&(1u<<i))?Pixel{255,0,0,255}:Pixel{});
        }
    }
}
int main(){return run("d3d11-depth-functions",test);}
