// Typed Buffer<float4/uint4/int>.Load: subrange, rebind and updates with exact readback.
#include <windows.h>
#include <d3d10.h>
#include <d3dcompiler.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "osvgpu_test_adapter.hpp"
#define CHECK(x) do{HRESULT hr=(x);if(FAILED(hr)){printf("%s=%08lx\n",#x,(unsigned long)hr);return 1;}}while(0)
int main(int argc,char **argv)
{
 setvbuf(stdout,nullptr,_IONBF,0);
 bool r8=argc==2 && (!strcmp(argv[1],"--r8") || !strcmp(argv[1],"--r8-warp"));
 bool r16s=argc==2 && (!strcmp(argv[1],"--r16s") || !strcmp(argv[1],"--r16s-warp"));
 bool rg16u=argc==2 && (!strcmp(argv[1],"--rg16u") || !strcmp(argv[1],"--rg16u-warp"));
 bool rg32f=argc==2 && (!strcmp(argv[1],"--rg32f") || !strcmp(argv[1],"--rg32f-warp"));
 bool warp=argc==2 && (!strcmp(argv[1],"--warp") || !strcmp(argv[1],"--r8-warp") || !strcmp(argv[1],"--r16s-warp") ||
  !strcmp(argv[1],"--rg16u-warp") || !strcmp(argv[1],"--rg32f-warp"));
 if(argc!=1 && !warp && !r8 && !r16s && !rg16u && !rg32f)return 2;
 // These modes view the same 512 KiB, as Direct2D does in DWM and LogonUI:
 // 262144 R16_SINT, 131072 R16G16_UINT or 65536 R32G32_FLOAT elements.
 const bool integer=r8||r16s||rg16u||rg32f;
 const UINT elements=rg32f?65536u:rg16u?131072u:r16s?262144u:524288u;
 HMODULE compiler=LoadLibraryExW(L"d3dcompiler_47.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
 if(!compiler)return 1;decltype(&D3DCompile) compile=nullptr;
 FARPROC proc=GetProcAddress(compiler,"D3DCompile");static_assert(sizeof(proc)==sizeof(compile));
 memcpy(&compile,&proc,sizeof(compile));if(!compile)return 1;
 const char float_shader[]="Buffer<float4> values:register(t3);"
 "float4 vs(uint id:SV_VertexID):SV_Position {return float4(id==2?3:-1,id==1?3:-1,0,1);}"
 "float4 ps(float4 p:SV_Position):SV_Target {return values.Load((uint)p.x);}";
 const char byte_shader[]="Buffer<uint4> values:register(t3);"
 "float4 vs(uint id:SV_VertexID):SV_Position {return float4(id==2?3:-1,id==1?3:-1,0,1);}"
 "float4 ps(float4 p:SV_Position):SV_Target {uint4 v=values.Load((uint)p.x);return float4(v.x/255.0,v.y,v.z,v.w);}";
 // The output bytes carry the low and high byte and the sign, so a wrong width,
 // conversion or sign extension shows.
 const char short_shader[]="Buffer<int> values:register(t3);"
 "float4 vs(uint id:SV_VertexID):SV_Position {return float4(id==2?3:-1,id==1?3:-1,0,1);}"
 "float4 ps(float4 p:SV_Position):SV_Target {int v=values.Load((uint)p.x);"
 "return float4((v&255)/255.0,((v>>8)&255)/255.0,v<0?1.0:0.0,1.0);}";
 // Both 16-bit channels, each as its two bytes.
 const char pair_shader[]="Buffer<uint2> values:register(t3);"
 "float4 vs(uint id:SV_VertexID):SV_Position {return float4(id==2?3:-1,id==1?3:-1,0,1);}"
 "float4 ps(float4 p:SV_Position):SV_Target {uint2 v=values.Load((uint)p.x);"
 "return float4(v.x&255,v.x>>8,v.y&255,v.y>>8)/255.0;}";
 // Two floats, quantised to the same four palette channels.
 const char float2_shader[]="Buffer<float2> values:register(t3);"
 "float4 vs(uint id:SV_VertexID):SV_Position {return float4(id==2?3:-1,id==1?3:-1,0,1);}"
 "float4 ps(float4 p:SV_Position):SV_Target {float2 v=values.Load((uint)p.x);return float4(v.x,v.y,1-v.x,1);}";
 const char *shader=rg32f?float2_shader:rg16u?pair_shader:r16s?short_shader:r8?byte_shader:float_shader;
 ID3DBlob *vc=nullptr,*pc=nullptr;
 CHECK(compile(shader,strlen(shader),nullptr,nullptr,nullptr,"vs","vs_4_0",0,0,&vc,nullptr));
 CHECK(compile(shader,strlen(shader),nullptr,nullptr,nullptr,"ps","ps_4_0",0,0,&pc,nullptr));
 IDXGIFactory *factory=nullptr;IDXGIAdapter *adapter=nullptr;
 if(!warp){CHECK(CreateDXGIFactory(__uuidof(IDXGIFactory),(void **)&factory));
  for(UINT i=0;;i++){IDXGIAdapter *candidate=nullptr;HRESULT enum_status=factory->EnumAdapters(i,&candidate);
   if(enum_status==DXGI_ERROR_NOT_FOUND)break;CHECK(enum_status);DXGI_ADAPTER_DESC desc={};CHECK(candidate->GetDesc(&desc));
   if(desc.VendorId==0x10de && desc.DeviceId==0x26b1){adapter=candidate;break;}candidate->Release();}
  if(!adapter)return 1;
 }
 ID3D10Device *d=nullptr;CHECK(D3D10CreateDevice(adapter,warp?D3D10_DRIVER_TYPE_WARP:D3D10_DRIVER_TYPE_HARDWARE,
 nullptr,D3D10_CREATE_DEVICE_SINGLETHREADED,D3D10_SDK_VERSION,&d));
 if(!warp && !osvgpu_test_adapter_identity(d,adapter))return 1;
 ID3D10VertexShader *vs=nullptr;ID3D10PixelShader *ps=nullptr;
 CHECK(d->CreateVertexShader(vc->GetBufferPointer(),vc->GetBufferSize(),&vs));
 CHECK(d->CreatePixelShader(pc->GetBufferPointer(),pc->GetBufferSize(),&ps));
 float data[16][4]={};uint32_t palette[4]={0xff0000ff,0xff00ff00,0xffff0000,0xffffffff};
 auto fill=[&](unsigned rotate){for(unsigned i=0;i<16;i++){uint32_t c=palette[(i+rotate)%4];
  for(unsigned k=0;k<4;k++)data[i][k]=float((c>>(8*k))&255)/255.0f;}};
 BYTE *bytes=integer?(BYTE *)HeapAlloc(GetProcessHeap(),0,524288):nullptr;
 if(integer && !bytes)return 1;
 const BYTE byte_palette[4]={0,1,127,255};
 const int16_t short_palette[4]={-32768,-1,1,12345};
 const uint32_t pair_palette[4]={0x80010000u,0x1234ffffu,0x00ff0100u,0xffffabcdu};
 auto fill_bytes=[&](unsigned rotate){if(r8)for(UINT i=0;i<524288;++i)bytes[i]=byte_palette[(i+rotate)%4];
  if(r16s)for(UINT i=0;i<262144;++i)memcpy(bytes+2*i,&short_palette[(i+rotate)%4],2);
  if(rg16u)for(UINT i=0;i<131072;++i){const uint32_t v=pair_palette[(i+rotate)%4];memcpy(bytes+4*i,&v,4);}
  if(rg32f)for(UINT i=0;i<65536;++i){const float v[2]={float((i+rotate)%4==1||(i+rotate)%4==3),float((i+rotate)%4>=2)};
   memcpy(bytes+8*i,v,8);}};
 fill(0);fill_bytes(0);D3D10_BUFFER_DESC bd={};bd.ByteWidth=integer?524288:sizeof(data);bd.BindFlags=D3D10_BIND_SHADER_RESOURCE;
 D3D10_SUBRESOURCE_DATA initial={integer?(void *)bytes:(void *)data,0,0};ID3D10Buffer *buffer=nullptr;
 CHECK(d->CreateBuffer(&bd,&initial,&buffer));
 D3D10_SHADER_RESOURCE_VIEW_DESC sd={};
 sd.Format=rg32f?DXGI_FORMAT_R32G32_FLOAT:rg16u?DXGI_FORMAT_R16G16_UINT:r16s?DXGI_FORMAT_R16_SINT:r8?DXGI_FORMAT_R8_UINT:
  DXGI_FORMAT_R32G32B32A32_FLOAT;
 sd.ViewDimension=D3D10_SRV_DIMENSION_BUFFER;sd.Buffer.ElementOffset=5;sd.Buffer.ElementWidth=4;
 ID3D10ShaderResourceView *view=nullptr,*other=nullptr;CHECK(d->CreateShaderResourceView(buffer,&sd,&view));
 sd.Buffer.ElementOffset=integer?elements-4:10;CHECK(d->CreateShaderResourceView(buffer,&sd,&other));
 ID3D10ShaderResourceView *full=nullptr;
 if(integer){sd.Buffer.ElementOffset=0;sd.Buffer.ElementWidth=elements;CHECK(d->CreateShaderResourceView(buffer,&sd,&full));}
 D3D10_TEXTURE2D_DESC td={};td.Width=4;td.Height=8;td.MipLevels=td.ArraySize=1;
 td.Format=DXGI_FORMAT_R8G8B8A8_UNORM;td.SampleDesc.Count=1;td.BindFlags=D3D10_BIND_RENDER_TARGET;
 ID3D10Texture2D *target=nullptr,*staging=nullptr;CHECK(d->CreateTexture2D(&td,nullptr,&target));
 td.BindFlags=0;td.Usage=D3D10_USAGE_STAGING;td.CPUAccessFlags=D3D10_CPU_ACCESS_READ;
 CHECK(d->CreateTexture2D(&td,nullptr,&staging));ID3D10RenderTargetView *rtv=nullptr;
 CHECK(d->CreateRenderTargetView(target,nullptr,&rtv));
 D3D10_DEPTH_STENCIL_DESC dd={};dd.DepthFunc=D3D10_COMPARISON_ALWAYS;ID3D10DepthStencilState *depth=nullptr;
 CHECK(d->CreateDepthStencilState(&dd,&depth));d->OMSetDepthStencilState(depth,0);
 D3D10_RASTERIZER_DESC rd={};rd.FillMode=D3D10_FILL_SOLID;rd.CullMode=D3D10_CULL_NONE;rd.DepthClipEnable=TRUE;
 ID3D10RasterizerState *raster=nullptr;CHECK(d->CreateRasterizerState(&rd,&raster));d->RSSetState(raster);
 D3D10_VIEWPORT vp={0,0,4,8,0,1};d->RSSetViewports(1,&vp);d->OMSetRenderTargets(1,&rtv,nullptr);
 d->VSSetShader(vs);d->PSSetShader(ps);d->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
 for(unsigned test=0;test<(integer?5u:4u);test++){
  const char *names[]={"subrange5","rebind10","original5","updated5",
   rg32f?"full65536":rg16u?"full131072":r16s?"full262144":"full524288"};
  if(test==3){fill(1);fill_bytes(1);d->UpdateSubresource(buffer,0,nullptr,integer?(void *)bytes:(void *)data,0,0);CHECK(d->GetDeviceRemovedReason());}
  ID3D10ShaderResourceView *selected=test==4?full:test==1?other:view;d->PSSetShaderResources(3,1,&selected);
  const float clear[4]={.5f,.5f,.5f,1};d->ClearRenderTargetView(rtv,clear);d->Draw(3,0);
  CHECK(d->GetDeviceRemovedReason());d->CopyResource(staging,target);d->Flush();
  D3D10_MAPPED_TEXTURE2D map={};CHECK(staging->Map(0,D3D10_MAP_READ,0,&map));unsigned bad=0;
  for(unsigned y=0;y<8;y++)for(unsigned x=0;x<4;x++){
   uint32_t got=((uint32_t *)((char *)map.pData+y*map.RowPitch))[x];
   UINT first=test==4?0:test==1?(integer?elements-4:10):5;
   uint32_t expected=r8?0xff000000u|byte_palette[(x+first+(test>=3?1:0))%4]:
       palette[(x+first+(test==3?1:0))%4];
   if(r16s){const int16_t v=short_palette[(x+first+(test>=3?1:0))%4];const uint32_t u=(uint16_t)v;
    expected=0xff000000u|(v<0?0x00ff0000u:0u)|(u&0xff00u)|(u&0xffu);}
   // R8G8B8A8 stores x's two bytes then y's, the little-endian element itself.
   if(rg16u)expected=pair_palette[(x+first+(test>=3?1:0))%4];
   if(rg32f){const unsigned k=(x+first+(test>=3?1:0))%4;const bool a=k==1||k==3,b=k>=2;
    expected=0xff000000u|(a?0u:0x00ff0000u)|(b?0xff00u:0u)|(a?0xffu:0u);}
   if(got!=expected){if(bad<4)printf("Mismatch x%u y%u got%08x expected%08x\n",x,y,got,expected);bad++;}}
  staging->Unmap(0);printf("BufferCase=%s pixels=32 errors=%u\n",names[test],bad);if(bad)return 2;
 }
 CHECK(d->GetDeviceRemovedReason());d->ClearState();raster->Release();depth->Release();rtv->Release();
 if(full)full->Release();if(bytes)HeapFree(GetProcessHeap(),0,bytes);
 staging->Release();target->Release();other->Release();view->Release();buffer->Release();ps->Release();vs->Release();
 d->Release();if(adapter)adapter->Release();if(factory)factory->Release();pc->Release();vc->Release();FreeLibrary(compiler);
 printf("Typed buffer matrix: %u cases passed format=%s backend=%s\n",integer?5u:4u,
  rg32f?"R32G32_FLOAT":rg16u?"R16G16_UINT":r16s?"R16_SINT":r8?"R8_UINT":"FLOAT4",warp?"WARP":"OSVGPU");return 0;
}
