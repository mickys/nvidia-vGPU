#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <d3d11shader.h>
#include "../src/um/osvgpu_gl_icd.cpp"
#include "production_gl_fragment.h"
static void check(bool ok,const char *why) {if(!ok){std::fprintf(stderr,"%s\n",why);std::exit(1);}}
int main(int argc,char **argv) {
 bool smoke=false;unsigned first_logic=0,last_logic=2;
 if(argc==2) {
  if(!std::strcmp(argv[1],"--smoke"))smoke=true;
  else if(!std::strcmp(argv[1],"--logic=0"))last_logic=1;
  else if(!std::strcmp(argv[1],"--logic=1"))first_logic=1;
  else check(false,"unknown shader fixture option");
 } else check(argc==1,"unexpected shader fixture options");
 HMODULE library=LoadLibraryExW(L"d3dcompiler_47.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);check(library!=nullptr,"compiler load");
 auto compile=reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(library,"D3DCompile"));
 auto reflect=reinterpret_cast<decltype(&D3DReflect)>(GetProcAddress(library,"D3DReflect"));check(compile && reflect,"compiler exports");
 const char *entries[]={"ps","sample_ps","decal_ps","replace_rgba_ps","replace_rgb_ps","blend_rgb_ps","blend_rgba_ps","replace_alpha_ps","blend_intensity_ps"};
 static_assert(ARRAYSIZE(entries)==static_cast<unsigned>(TextureMode::count));
 static_assert(offsetof(FragmentConstants,env_color)==176 && offsetof(FragmentConstants,line_pattern)==192 && sizeof(FragmentConstants)==208);
 unsigned total=0;
 for(unsigned logic=first_logic;logic<last_logic;++logic) for(unsigned dimension=0;dimension<2;++dimension) for(unsigned clamp_s=0;clamp_s<2;++clamp_s) for(unsigned clamp_t=0;clamp_t<2;++clamp_t) for(unsigned min_linear=0;min_linear<3;++min_linear) for(unsigned mag_linear=0;mag_linear<2;++mag_linear) for(unsigned mode=0;mode<ARRAYSIZE(entries);++mode) for(unsigned flags=0;flags<32;++flags) {
  if(smoke && (clamp_s || clamp_t || min_linear || mag_linear || (flags!=1 && flags!=31))) continue;
  const D3D_SHADER_MACRO macros[]={{"LOGIC_FALLBACK",logic?"1":"0"},{"TEXTURE_1D",dimension?"1":"0"},{"CLAMP_S",clamp_s?"1":"0"},{"CLAMP_T",clamp_t?"1":"0"},{"MIN_LINEAR",min_linear==1?"1":"0"},{"HALF_CROSSOVER",min_linear==2&&mag_linear?"1":"0"},{"MAG_LINEAR",mag_linear?"1":"0"},{"STIPPLE",flags&1?"1":"0"},{"USE_FOG",flags&2?"1":"0"},{"ALPHA_TEST",flags&4?"1":"0"},{"TWO_SIDED",flags&8?"1":"0"},{"LINE_STIPPLE",flags&16?"1":"0"},{nullptr,nullptr}};
  ID3DBlob *code=nullptr,*errors=nullptr;
  HRESULT hr=compile(production_gl_shader,sizeof(production_gl_shader)-1,nullptr,macros,nullptr,entries[mode],"ps_4_0",0,0,&code,&errors);
  if(FAILED(hr)){std::fprintf(stderr,"%s logic=%u dimension=%u clamp=%u/%u filter=%u/%u flags=%u HRESULT=%lx\n",entries[mode],logic,dimension+1,clamp_s,clamp_t,min_linear,mag_linear,flags,(unsigned long)hr);if(errors)std::fwrite(errors->GetBufferPointer(),1,errors->GetBufferSize(),stderr);}
  if(errors) errors->Release();
  check(SUCCEEDED(hr)&&code,"production shader compile");
  if(mode>=1) {
   ID3D11ShaderReflection *reflection=nullptr;check(SUCCEEDED(reflect(code->GetBufferPointer(),code->GetBufferSize(),IID_ID3D11ShaderReflection,reinterpret_cast<void**>(&reflection))),"shader reflection");
   D3D11_SHADER_INPUT_BIND_DESC binding={};
   check(SUCCEEDED(reflection->GetResourceBindingDescByName("image",&binding)) && binding.Type==D3D_SIT_TEXTURE &&
         binding.BindPoint==0 && binding.BindCount==1 && binding.Dimension==(dimension?D3D_SRV_DIMENSION_TEXTURE1D:D3D_SRV_DIMENSION_TEXTURE2D),
         "production shader texture dimension and binding match selected target");
   {
    auto *buffer=reflection->GetConstantBufferByName("Fragment");D3D11_SHADER_BUFFER_DESC bd={};D3D11_SHADER_VARIABLE_DESC vd={};
    check(SUCCEEDED(buffer->GetDesc(&bd)) && bd.Size==sizeof(FragmentConstants),"textured Fragment cbuffer size");
    check(SUCCEEDED(buffer->GetVariableByName("textureFormat")->GetDesc(&vd)) && vd.StartOffset==offsetof(FragmentConstants,texture_format) && vd.Size==4,"logical texture format cbuffer offset");
   }
   if(mode==5 || mode==6 || mode==8) {
    auto *buffer=reflection->GetConstantBufferByName("Fragment");D3D11_SHADER_BUFFER_DESC bd={};D3D11_SHADER_VARIABLE_DESC vd={};
    check(SUCCEEDED(buffer->GetDesc(&bd)) && bd.Size==sizeof(FragmentConstants),"Fragment cbuffer size");
    check(SUCCEEDED(buffer->GetVariableByName("envColor")->GetDesc(&vd)) && vd.StartOffset==offsetof(FragmentConstants,env_color) && vd.Size==16,"envColor cbuffer offset");
   }
   reflection->Release();
  }
  if(logic) {
   ID3D11ShaderReflection *reflection=nullptr;check(SUCCEEDED(reflect(code->GetBufferPointer(),code->GetBufferSize(),IID_ID3D11ShaderReflection,reinterpret_cast<void**>(&reflection))),"logic shader reflection");
   D3D11_SHADER_INPUT_BIND_DESC binding={};
   check(SUCCEEDED(reflection->GetResourceBindingDescByName("previousColor",&binding)) && binding.BindPoint==1 && binding.Type==D3D_SIT_TEXTURE && binding.Dimension==D3D_SRV_DIMENSION_TEXTURE2D,"logic snapshot texture binding");
   check(SUCCEEDED(reflection->GetResourceBindingDescByName("Logic",&binding)) && binding.BindPoint==1 && binding.Type==D3D_SIT_CBUFFER,"logic cbuffer binding");
   auto *buffer=reflection->GetConstantBufferByName("Logic");D3D11_SHADER_BUFFER_DESC bd={};
   check(SUCCEEDED(buffer->GetDesc(&bd)) && bd.Size==sizeof(LogicConstants),"logic cbuffer layout");reflection->Release();
  }
  code->Release();++total;if(total%13824==0){std::printf("compiled and reflected %u variants\n",total);std::fflush(stdout);}
 }
 ID3DBlob *vertex=nullptr;check(SUCCEEDED(compile(production_gl_shader,sizeof(production_gl_shader)-1,nullptr,nullptr,nullptr,"vs","vs_4_0",0,0,&vertex,nullptr)),"production vertex compile");vertex->Release();FreeLibrary(library);
 std::printf("PASS %u production pixel variants for logic fallback range [%u,%u), 1D/2D, clamp and nearest/linear min/mag shader dimensions including reflected SRV binding, line stipple, vertex shader and cbuffer layout\n",total,first_logic,last_logic);
}
