// SPDX-License-Identifier: MIT
// Verify backing by clearing and reading every pixel of increasing surface sizes.
#include <windows.h>
#include <d3d10.h>
#include <stdio.h>
#include <string.h>
#include "osvgpu_test_adapter.hpp"
int main(int argc, char **argv)
{
 setvbuf(stdout,nullptr,_IONBF,0);IDXGIFactory *f=nullptr;IDXGIAdapter *a=nullptr;
 if(FAILED(CreateDXGIFactory(__uuidof(IDXGIFactory),(void **)&f)))return 1;
 for(UINT i=0;;i++){IDXGIAdapter *c=nullptr;HRESULT h=f->EnumAdapters(i,&c);
  if(h==DXGI_ERROR_NOT_FOUND)break;if(FAILED(h))return 1;DXGI_ADAPTER_DESC desc={};
  if(FAILED(c->GetDesc(&desc)))return 1;if(desc.VendorId==0x10de && desc.DeviceId==0x26b1){a=c;break;}c->Release();}
 if(!a)return 1;ID3D10Device *d=nullptr;
 if(FAILED(D3D10CreateDevice(a,D3D10_DRIVER_TYPE_HARDWARE,nullptr,D3D10_CREATE_DEVICE_SINGLETHREADED,D3D10_SDK_VERSION,&d)))return 1;
 if(!osvgpu_test_adapter_identity(d,a))return 1;
 const bool wide=argc==2 && !strcmp(argv[1],"--wide");
 const UINT sizes[][2]={{32,32},{800,600},{960,640},{1920,1080},{2048,2048},{2080,800},{8192,1},{1,8192}};
 const unsigned cases=wide?8:argc>1?5:3;
 unsigned index=0;
 for(const auto &size:sizes){if(index++>=cases)break;if(wide && index<=5)continue;D3D10_TEXTURE2D_DESC td={};td.Width=size[0];td.Height=size[1];
  td.MipLevels=td.ArraySize=td.SampleDesc.Count=1;td.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
  td.BindFlags=D3D10_BIND_RENDER_TARGET|D3D10_BIND_SHADER_RESOURCE;ID3D10Texture2D *t=nullptr;
  HRESULT h=d->CreateTexture2D(&td,nullptr,&t);
  printf("Surface %ux%u bytes=%u HRESULT=%08lx object=%u\n",td.Width,td.Height,((td.Width*4+255)&~255u)*td.Height,(unsigned long)h,t!=nullptr);
  if(FAILED(h)||!t)return 2;
  ID3D10RenderTargetView *rtv=nullptr;
  h=d->CreateRenderTargetView(t,nullptr,&rtv);
  printf("RTV HRESULT=%08lx object=%u\n",(unsigned long)h,rtv!=nullptr);
  if(FAILED(h)||!rtv)return 3;
  const float colour[4]={1,0,1,1};d->ClearRenderTargetView(rtv,colour);d->Flush();
  h=d->GetDeviceRemovedReason();printf("Clear removed=%08lx\n",(unsigned long)h);
  if(FAILED(h))return 4;
  td.Usage=D3D10_USAGE_STAGING;td.BindFlags=0;td.CPUAccessFlags=D3D10_CPU_ACCESS_READ;
  ID3D10Texture2D *readback=nullptr;h=d->CreateTexture2D(&td,nullptr,&readback);
  printf("Staging HRESULT=%08lx object=%u\n",(unsigned long)h,readback!=nullptr);
  if(FAILED(h)||!readback)return 5;
  d->CopyResource(readback,t);d->Flush();
  D3D10_MAPPED_TEXTURE2D mapped={};h=readback->Map(0,D3D10_MAP_READ,0,&mapped);
  printf("Map HRESULT=%08lx pitch=%u data=%u\n",(unsigned long)h,mapped.RowPitch,mapped.pData!=nullptr);
  if(FAILED(h)||!mapped.pData)return 6;
  unsigned errors=0;
  for(UINT y=0;y<td.Height;y++)for(UINT x=0;x<td.Width;x++){
   const DWORD got=((const DWORD*)((const BYTE*)mapped.pData+y*mapped.RowPitch))[x];
   if(got!=0xffff00ffu)errors++;
  }
  readback->Unmap(0);printf("Readback pixels=%u errors=%u\n",td.Width*td.Height,errors);
  readback->Release();rtv->Release();t->Release();if(errors)return 7;
 }
 printf("DeviceRemovedReason=%08lx\n",(unsigned long)d->GetDeviceRemovedReason());
 d->Release();a->Release();f->Release();return 0;
}
