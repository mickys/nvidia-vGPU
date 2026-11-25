#include <cstdio>
#include <cstdlib>
#include <d3d11shader.h>
#include "../src/um/osvgpu_gl_icd.cpp"
#include "production_gl_fragment.h"
static void check(bool ok,const char *why) {if(!ok){std::fprintf(stderr,"%s\n",why);std::exit(1);}}
int main() {
 HMODULE library=LoadLibraryExW(L"d3dcompiler_47.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);check(library!=nullptr,"compiler load");
 auto compile=reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(library,"D3DCompile"));
 auto reflect=reinterpret_cast<decltype(&D3DReflect)>(GetProcAddress(library,"D3DReflect"));check(compile && reflect,"compiler exports");
 const char *entries[]={"ps","sample_ps","decal_ps","replace_rgba_ps","replace_rgb_ps","blend_rgb_ps","blend_rgba_ps"};
 static_assert(ARRAYSIZE(entries)==static_cast<unsigned>(TextureMode::count));
 static_assert(offsetof(FragmentConstants,env_color)==176 && offsetof(FragmentConstants,line_pattern)==192 && sizeof(FragmentConstants)==208);
 unsigned total=0;
 for(unsigned dimension=0;dimension<2;++dimension) for(unsigned mode=0;mode<ARRAYSIZE(entries);++mode) for(unsigned flags=0;flags<32;++flags) {
  const D3D_SHADER_MACRO macros[]={{"TEXTURE_1D",dimension?"1":"0"},{"STIPPLE",flags&1?"1":"0"},{"USE_FOG",flags&2?"1":"0"},{"ALPHA_TEST",flags&4?"1":"0"},{"TWO_SIDED",flags&8?"1":"0"},{"LINE_STIPPLE",flags&16?"1":"0"},{nullptr,nullptr}};
  ID3DBlob *code=nullptr,*errors=nullptr;
  HRESULT hr=compile(production_gl_shader,sizeof(production_gl_shader)-1,nullptr,macros,nullptr,entries[mode],"ps_4_0",0,0,&code,&errors);
  if(FAILED(hr)){std::fprintf(stderr,"%s dimension=%u flags=%u HRESULT=%lx\n",entries[mode],dimension+1,flags,(unsigned long)hr);if(errors)std::fwrite(errors->GetBufferPointer(),1,errors->GetBufferSize(),stderr);}
  if(errors) errors->Release();
  check(SUCCEEDED(hr)&&code,"production shader compile");
  if(mode>=1) {
   ID3D11ShaderReflection *reflection=nullptr;check(SUCCEEDED(reflect(code->GetBufferPointer(),code->GetBufferSize(),IID_ID3D11ShaderReflection,reinterpret_cast<void**>(&reflection))),"shader reflection");
   D3D11_SHADER_INPUT_BIND_DESC binding={};
   check(SUCCEEDED(reflection->GetResourceBindingDescByName("image",&binding)) && binding.Type==D3D_SIT_TEXTURE &&
         binding.BindPoint==0 && binding.BindCount==1 && binding.Dimension==(dimension?D3D_SRV_DIMENSION_TEXTURE1D:D3D_SRV_DIMENSION_TEXTURE2D),
         "production shader texture dimension and binding match selected target");
   if(mode>=5) {
    auto *buffer=reflection->GetConstantBufferByName("Fragment");D3D11_SHADER_BUFFER_DESC bd={};D3D11_SHADER_VARIABLE_DESC vd={};
    check(SUCCEEDED(buffer->GetDesc(&bd)) && bd.Size==sizeof(FragmentConstants),"Fragment cbuffer size");
    check(SUCCEEDED(buffer->GetVariableByName("envColor")->GetDesc(&vd)) && vd.StartOffset==offsetof(FragmentConstants,env_color) && vd.Size==16,"envColor cbuffer offset");
   }
   reflection->Release();
  }
  code->Release();++total;
 }
 ID3DBlob *vertex=nullptr;check(SUCCEEDED(compile(production_gl_shader,sizeof(production_gl_shader)-1,nullptr,nullptr,nullptr,"vs","vs_4_0",0,0,&vertex,nullptr)),"production vertex compile");vertex->Release();FreeLibrary(library);
 std::printf("PASS %u production pixel variants for 1D/2D targets including line stipple, reflected SRV dimension/binding, vertex shader and cbuffer layout\n",total);
}
