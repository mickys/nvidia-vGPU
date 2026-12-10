#include "d9_pack.hpp"
// SM2 token streams assembled offline from the instructions alongside each array.
static const DWORD vs[]={0xfffe0200,
    0x0200001f,0x80000000,0x900f0000, // dcl_position v0
    0x03000002,0xc00f0000,0x90e40000,0xa0e40000, // add oPos, v0, c0
    0x0000ffff};
static const DWORD ps[]={0xffff0200,
    0x02000001,0x800f0800,0xa0e40000, // mov oC0, c0
    0x0000ffff};
static void test(Fixture &f) {
    ComPtr<IDirect3DVertexDeclaration9> decl;
    ComPtr<IDirect3DVertexShader9> vertex;
    ComPtr<IDirect3DPixelShader9> fragment;
    D3DVERTEXELEMENT9 layout[]={{0,0,D3DDECLTYPE_FLOAT4,D3DDECLMETHOD_DEFAULT,D3DDECLUSAGE_POSITION,0},D3DDECL_END()};
    HR(f.dev->CreateVertexDeclaration(layout,&decl)); HR(f.dev->SetVertexDeclaration(decl.Get()));
    HR(f.dev->CreateVertexShader(vs,&vertex)); HR(f.dev->CreatePixelShader(ps,&fragment));
    HR(f.dev->SetVertexShader(vertex.Get())); HR(f.dev->SetPixelShader(fragment.Get()));
    const float vertices[][4]={{-1,-1,.5,1},{0,-1,.5,1},{-1,1,.5,1}};
    const float translate[]={1,0,0,0}, color[]={.25f,.5f,.75f,1};
    HR(f.dev->SetVertexShaderConstantF(0,translate,1));
    HR(f.dev->SetPixelShaderConstantF(0,color,1));
    HR(f.dev->BeginScene());
    HR(f.dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST,1,vertices,sizeof(vertices[0])));
    HR(f.dev->EndScene()); f.pixel(20,24,0xff4080bf,1); f.pixel(4,24,black);
}
int main(){return run("d9-pack-shader",false,test);}
