// SPDX-License-Identifier: MIT
#include "functional.hpp"
static void test(Fixture &f){
    auto ds=f.depth();
    const struct {D3D11_STENCIL_OP op;BYTE initial,expected;} cases[]={
        {D3D11_STENCIL_OP_KEEP,40,40},{D3D11_STENCIL_OP_ZERO,40,0},{D3D11_STENCIL_OP_REPLACE,40,73},
        {D3D11_STENCIL_OP_INCR_SAT,255,255},{D3D11_STENCIL_OP_DECR_SAT,0,0},
        {D3D11_STENCIL_OP_INVERT,40,215},{D3D11_STENCIL_OP_INCR,255,0},{D3D11_STENCIL_OP_DECR,0,255}};
    for(auto item:cases){
        D3D11_DEPTH_STENCIL_DESC s={};s.DepthFunc=D3D11_COMPARISON_ALWAYS;s.StencilEnable=TRUE;
        s.StencilReadMask=s.StencilWriteMask=255;
        s.FrontFace={D3D11_STENCIL_OP_KEEP,D3D11_STENCIL_OP_KEEP,item.op,D3D11_COMPARISON_ALWAYS};s.BackFace=s.FrontFace;
        f.c->ClearDepthStencilView(ds.Get(),D3D11_CLEAR_STENCIL,1,item.initial);f.depthState(s,73);f.draw();
        s.FrontFace.StencilFunc=D3D11_COMPARISON_EQUAL;s.FrontFace.StencilPassOp=D3D11_STENCIL_OP_KEEP;s.BackFace=s.FrontFace;
        f.clear();f.depthState(s,item.expected);f.draw();f.snapshot();f.expect(20,12,{255,0,0,255});
        f.clear();f.depthState(s,item.expected^1);f.draw();f.snapshot();f.expect(20,12,{});
    }
}
int main(){return run("d3d11-stencil-ops",test);}
