// SPDX-License-Identifier: MIT
#include "functional.hpp"
static void test(Fixture &f){
    const unsigned colors[]={0xff0000ff,0xff00ff00,0xffff0000,0xff00ffff,0xffff00ff,0xffffff00};
    const float dirs[][3]={{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
    D3D11_SUBRESOURCE_DATA sub[6]={};for(int i=0;i<6;i++)sub[i]={colors+i,4,0};
    auto cube=f.texture(DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_SHADER_RESOURCE,1,1,1,6,D3D11_RESOURCE_MISC_TEXTURECUBE,sub);
    f.sample(cube.Get(),1);f.ps(bc_face);
    for(int i=0;i<6;i++){
        f.params(dirs[i][0],dirs[i][1],dirs[i][2],0);f.draw();f.snapshot();
        int rgb=(int)(colors[i]&0xffffff);f.expect(20,12,{rgb&255,(rgb>>8)&255,rgb>>16,255});
    }
}
int main(){return run("d3d11-cube-faces",test);}
