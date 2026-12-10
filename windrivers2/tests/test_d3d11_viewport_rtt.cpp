// SPDX-License-Identifier: MIT
#include "functional.hpp"
static void test(Fixture &f){
    auto t=f.texture(DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE);
    ComPtr<ID3D11RenderTargetView> rt;OK(f.d->CreateRenderTargetView(t.Get(),nullptr,&rt));f.bind(rt.Get());
    const float zero[4]={};f.c->ClearRenderTargetView(rt.Get(),zero);
    const D3D11_VIEWPORT vps[]={{0,0,20,25,0,1},{20,0,20,25,0,1}};
    const D3D11_RECT rects[]={{2,3,10,20},{28,5,39,22}};
    f.raster(true);f.c->RSSetViewports(2,vps);f.c->RSSetScissorRects(2,rects);
    ComPtr<ID3D11GeometryShader> gs;OK(f.d->CreateGeometryShader(bc_route,sizeof(bc_route),nullptr,&gs));
    f.c->GSSetShader(gs.Get(),nullptr,0);f.draw();
    f.c->GSSetShader(nullptr,nullptr,0);f.viewport();f.raster();f.bind(f.target.Get());
    f.clear(0,0,1,1);f.sample(t.Get());f.params(0,0,0,0);f.ps(bc_sample2d);f.draw();f.snapshot();
    for(UINT y=0;y<height;y++)for(UINT x=0;x<width;x++){
        bool inside=(x>=2&&x<10&&y>=3&&y<20)||(x>=28&&x<39&&y>=5&&y<22);
        f.expect(x,y,inside?Pixel{255,0,0,255}:Pixel{},0);
    }
}
int main(){return run("d3d11-viewport-rtt",test);}
