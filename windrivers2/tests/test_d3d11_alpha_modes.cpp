// SPDX-License-Identifier: MIT
#include "functional.hpp"
static void test(Fixture &f){
    struct Mode { D3D11_BLEND src,dst; Pixel expected; };
    const Mode modes[]={
        {D3D11_BLEND_SRC_ALPHA,D3D11_BLEND_INV_SRC_ALPHA,{64,64,32,128}},
        {D3D11_BLEND_ONE,D3D11_BLEND_INV_SRC_ALPHA,{128,64,32,128}},
        {D3D11_BLEND_ONE,D3D11_BLEND_ONE,{128,128,64,128}}};
    for(auto m:modes){
        f.clear(0,.5f,.25f,1);f.params(.5f,0,0,.5f);
        D3D11_BLEND_DESC b={};auto &r=b.RenderTarget[0];r.BlendEnable=TRUE;
        r.SrcBlend=m.src;r.DestBlend=m.dst;r.BlendOp=r.BlendOpAlpha=D3D11_BLEND_OP_ADD;
        r.SrcBlendAlpha=D3D11_BLEND_ONE;r.DestBlendAlpha=D3D11_BLEND_ZERO;r.RenderTargetWriteMask=15;
        ComPtr<ID3D11BlendState> state;OK(f.d->CreateBlendState(&b,&state));
        f.c->OMSetBlendState(state.Get(),nullptr,~0u);f.draw();f.snapshot();f.expect(20,12,m.expected);
    }
}
int main(){return run("d3d11-alpha-modes",test);}
