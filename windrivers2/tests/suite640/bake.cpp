// SPDX-License-Identifier: MIT
// Run next to a Microsoft D3DCompiler_47 DLL, from the shaders.hlsl directory.
// Redirect stdout to bytecode.hpp. The guest executable embeds this output.
#include <d3dcompiler.h>
#include <cstdio>
int main() {
    struct Shader { const char *entry,*profile; };
    const Shader shaders[]={{"vertex","vs_4_0"},{"transformed","vs_4_0"},{"instances","vs_4_0"},
        {"maskColor","ps_4_0"},{"solid","ps_4_0"},{"colors","ps_4_0"},{"uniformColor","ps_4_0"},{"pairColor","ps_4_0"},
        {"point2x2","ps_4_0"},{"sampled","ps_4_0"},{"mip","ps_4_0"},{"layer","ps_4_0"},{"face","ps_4_0"},
        {"loaded","ps_4_0"},{"passthrough","gs_4_0"}};
    puts("// Generated from shaders.hlsl by bake.cpp using Microsoft D3DCompiler_47.");
    for(auto s:shaders) {
        ID3DBlob *code=nullptr,*err=nullptr;
        HRESULT hr=D3DCompileFromFile(L"shaders.hlsl",nullptr,nullptr,s.entry,s.profile,
            D3DCOMPILE_ENABLE_STRICTNESS|D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&err);
        if(err) {fwrite(err->GetBufferPointer(),1,err->GetBufferSize(),stderr);err->Release();}
        if(FAILED(hr)) return 1;
        printf("static const unsigned char bc_%s[] = {",s.entry);
        auto p=static_cast<const unsigned char*>(code->GetBufferPointer());
        for(size_t i=0;i<code->GetBufferSize();i++) printf("%s0x%02x,",i%16?"":"\n",p[i]);
        puts("\n};");code->Release();
    }
}
