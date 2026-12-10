// SPDX-License-Identifier: MIT
#include "functional.hpp"
static void test(Fixture &f){
    auto t=f.texture(DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE,4,4,3,1,D3D11_RESOURCE_MISC_GENERATE_MIPS);
    unsigned base[16];for(unsigned y=0;y<4;y++)for(unsigned x=0;x<4;x++)
        base[4*y+x]=0xff000000u+((x<2&&y<2 && ((x+y)%2==0))?255:0);
    f.c->UpdateSubresource(t.Get(),0,nullptr,base,16,0);
    ComPtr<ID3D11ShaderResourceView> view;OK(f.d->CreateShaderResourceView(t.Get(),nullptr,&view));
    f.c->GenerateMips(view.Get());f.c->PSSetShaderResources(0,1,view.GetAddressOf());f.ps(bc_sample2d);
    const int red[]={255,128,32};
    for(int lod=0;lod<3;lod++){f.params(0,0,0,(float)lod);f.draw();f.snapshot();f.expect(1,1,{red[lod],0,0,255});f.expect(38,23,{lod==2?32:0,0,0,255});}
}
int main(){return run("d3d11-generated-mips",test);}
