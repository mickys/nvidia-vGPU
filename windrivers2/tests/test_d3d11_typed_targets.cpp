// SPDX-License-Identifier: MIT
#include "functional.hpp"
static void test(Fixture &f){
    struct Format {DXGI_FORMAT fmt;Pixel sample;};
    const Format cases[]={
        {DXGI_FORMAT_R8_UNORM,{128,0,0,255}},{DXGI_FORMAT_R8G8_UNORM,{128,64,0,255}},
        {DXGI_FORMAT_R16_FLOAT,{128,0,0,255}},{DXGI_FORMAT_R16G16B16A16_FLOAT,{128,64,191,255}},
        {DXGI_FORMAT_R32_FLOAT,{128,0,0,255}},{DXGI_FORMAT_B8G8R8A8_UNORM,{128,64,191,255}},
        {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,{128,64,191,255}}};
    for(auto item:cases){
        auto t=f.texture(item.fmt,D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE);
        ComPtr<ID3D11RenderTargetView> rt;OK(f.d->CreateRenderTargetView(t.Get(),nullptr,&rt));
        f.bind(rt.Get());f.ps(bc_solid);f.params(.5f,.25f,.75f,1);f.draw();
        if(item.fmt==DXGI_FORMAT_R8G8B8A8_UNORM_SRGB||item.fmt==DXGI_FORMAT_B8G8R8A8_UNORM){
            auto stage=f.texture(item.fmt,0);f.c->CopyResource(stage.Get(),t.Get());
            D3D11_MAPPED_SUBRESOURCE m={};OK(f.c->Map(stage.Get(),0,D3D11_MAP_READ,0,&m));
            BYTE actual[4];memcpy(actual,(BYTE*)m.pData+12*m.RowPitch+20*4,4);f.c->Unmap(stage.Get(),0);
            Pixel raw=item.fmt==DXGI_FORMAT_B8G8R8A8_UNORM?Pixel{191,64,128,255}:Pixel{188,137,225,255};
            for(int i=0;i<4;i++)if(std::abs(actual[i]-raw[i])>1)throw false;
        }
        f.bind(f.target.Get());f.clear();f.sample(t.Get());f.ps(bc_sample2d);f.params(0,0,0,0);
        f.draw();f.snapshot();f.expect(20,12,item.sample);
    }
}
int main(){return run("d3d11-typed-targets",test);}
