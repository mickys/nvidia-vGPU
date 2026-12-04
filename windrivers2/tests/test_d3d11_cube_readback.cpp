// SPDX-License-Identifier: MIT
// Bound FP16 cube Sample, six face centres, compared with WARP (#353/#360).
// Default compares the vGPU to WARP. --reference warp|basic-render (or
// --warp-only) validates the reference implementation against the expected pixels.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "d3d11_picture_probe.hpp"
static void check(HRESULT hr, const char *what)
{
    if (FAILED(hr)) {
        std::fprintf(stderr, "%s: 0x%08lx\n", what, static_cast<unsigned long>(hr));
        probe_result(stdout, what, false);
        std::exit(probe_finish(stdout, 2));
    }
}
static const char shader[] = R"(
struct V { float4 p : SV_Position; float3 d : TEXCOORD0; };
V vs(float2 p : POSITION, float3 d : TEXCOORD0) { V o; o.p=float4(p,0,1); o.d=d; return o; }
TextureCube<float4> tex : register(t0); SamplerState smp : register(s0);
float4 ps(V i) : SV_Target { return tex.Sample(smp,i.d); }
)";
struct Vertex { float x,y,dx,dy,dz; };
static std::vector<unsigned> render(probe_adapter adapter)
{
 ID3D11Device *d = nullptr;
 ID3D11DeviceContext *c = nullptr;
 const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0;
 const HRESULT created = probe_d3d11_create(adapter, 0, &level, 1, &d, &c);
 if (SUCCEEDED(created)) probe_result(stdout, "device creation", true);
 check(created, "device creation");
 // Each 4x4 face is a different exactly representable RGBA half-float colour.
 static const unsigned short colours[6][4]={{0x3c00,0,0,0x3c00},{0,0x3c00,0,0x3c00},{0,0,0x3c00,0x3c00},{0x3c00,0x3c00,0,0x3c00},{0x3c00,0,0x3c00,0x3c00},{0,0x3c00,0x3c00,0x3c00}};
 unsigned short pixels[6][4*4*4]; D3D11_SUBRESOURCE_DATA init[6]={};
 for (unsigned f=0;f<6;f++) { for(unsigned i=0;i<16;i++) std::memcpy(&pixels[f][i*4],colours[f],8); init[f].pSysMem=pixels[f]; init[f].SysMemPitch=32; init[f].SysMemSlicePitch=128; }
 D3D11_TEXTURE2D_DESC td={4,4,1,6,DXGI_FORMAT_R16G16B16A16_FLOAT,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE,0,D3D11_RESOURCE_MISC_TEXTURECUBE};
 ID3D11Texture2D *cube=nullptr; check(d->CreateTexture2D(&td,init,&cube),"cube");
 D3D11_SHADER_RESOURCE_VIEW_DESC sd={}; sd.Format=td.Format; sd.ViewDimension=D3D11_SRV_DIMENSION_TEXTURECUBE; sd.TextureCube.MostDetailedMip=0; sd.TextureCube.MipLevels=1;
 ID3D11ShaderResourceView *srv=nullptr; check(d->CreateShaderResourceView(cube,&sd,&srv),"cube SRV");
 td={48,8,1,1,DXGI_FORMAT_R8G8B8A8_UNORM,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_RENDER_TARGET,0,0};
 ID3D11Texture2D *target=nullptr,*staging=nullptr; ID3D11RenderTargetView *rtv=nullptr;
 check(d->CreateTexture2D(&td,nullptr,&target),"target"); check(d->CreateRenderTargetView(target,nullptr,&rtv),"RTV"); td.Usage=D3D11_USAGE_STAGING; td.BindFlags=0; td.CPUAccessFlags=D3D11_CPU_ACCESS_READ; check(d->CreateTexture2D(&td,nullptr,&staging),"staging");
 ID3DBlob *vbcode=nullptr,*pbcode=nullptr; check(D3DCompile(shader,sizeof(shader)-1,nullptr,nullptr,nullptr,"vs","vs_4_0",0,0,&vbcode,nullptr),"compile VS"); check(D3DCompile(shader,sizeof(shader)-1,nullptr,nullptr,nullptr,"ps","ps_4_0",0,0,&pbcode,nullptr),"compile PS");
 ID3D11VertexShader *vs=nullptr; ID3D11PixelShader *ps=nullptr; check(d->CreateVertexShader(vbcode->GetBufferPointer(),vbcode->GetBufferSize(),nullptr,&vs),"VS"); check(d->CreatePixelShader(pbcode->GetBufferPointer(),pbcode->GetBufferSize(),nullptr,&ps),"PS");
 D3D11_INPUT_ELEMENT_DESC el[2]={{"POSITION",0,DXGI_FORMAT_R32G32_FLOAT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0},{"TEXCOORD",0,DXGI_FORMAT_R32G32B32_FLOAT,0,8,D3D11_INPUT_PER_VERTEX_DATA,0}}; ID3D11InputLayout *layout=nullptr; check(d->CreateInputLayout(el,2,vbcode->GetBufferPointer(),vbcode->GetBufferSize(),&layout),"layout");
 static const float dirs[6][3]={{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}}; Vertex v[24]; unsigned short ix[36];
 for(unsigned f=0;f<6;f++) { float l=-1.0f+f/3.0f, r=-1.0f+(f+1)/3.0f; for(unsigned j=0;j<4;j++) v[4*f+j]={j&1?r:l,j&2?-1.0f:1.0f,dirs[f][0],dirs[f][1],dirs[f][2]}; unsigned short q[6]={0,1,2,2,1,3}; for(unsigned j=0;j<6;j++) ix[6*f+j]=4*f+q[j]; }
 D3D11_BUFFER_DESC bd={sizeof(v),D3D11_USAGE_IMMUTABLE,D3D11_BIND_VERTEX_BUFFER,0,0,0}; D3D11_SUBRESOURCE_DATA bi={v,0,0}; ID3D11Buffer *vertices=nullptr,*indices=nullptr; check(d->CreateBuffer(&bd,&bi,&vertices),"vertices"); bd.ByteWidth=sizeof(ix); bd.BindFlags=D3D11_BIND_INDEX_BUFFER; bi.pSysMem=ix; check(d->CreateBuffer(&bd,&bi,&indices),"indices");
 D3D11_SAMPLER_DESC samp={}; samp.Filter=D3D11_FILTER_MIN_MAG_MIP_POINT; samp.AddressU=samp.AddressV=samp.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP; samp.MaxAnisotropy=1; samp.ComparisonFunc=D3D11_COMPARISON_NEVER; samp.MaxLOD=D3D11_FLOAT32_MAX; ID3D11SamplerState *ss=nullptr; check(d->CreateSamplerState(&samp,&ss),"sampler");
 D3D11_RASTERIZER_DESC rd={}; rd.FillMode=D3D11_FILL_SOLID; rd.CullMode=D3D11_CULL_NONE; rd.DepthClipEnable=TRUE; ID3D11RasterizerState *rs=nullptr; check(d->CreateRasterizerState(&rd,&rs),"rasterizer");
 float clear[4]={0.2f,0.4f,0.6f,0.8f}; UINT stride=sizeof(Vertex),offset=0; D3D11_VIEWPORT vp={0,0,48,8,0,1}; c->ClearRenderTargetView(rtv,clear); c->OMSetRenderTargets(1,&rtv,nullptr); c->RSSetViewports(1,&vp); c->RSSetState(rs); c->IASetInputLayout(layout); c->IASetVertexBuffers(0,1,&vertices,&stride,&offset); c->IASetIndexBuffer(indices,DXGI_FORMAT_R16_UINT,0); c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST); c->VSSetShader(vs,nullptr,0); c->PSSetShader(ps,nullptr,0); c->PSSetShaderResources(0,1,&srv); c->PSSetSamplers(0,1,&ss); c->DrawIndexed(36,0,0); c->CopyResource(staging,target);
 D3D11_MAPPED_SUBRESOURCE map={}; check(c->Map(staging,0,D3D11_MAP_READ,0,&map),"map"); std::vector<unsigned> out(48*8); for(unsigned y=0;y<8;y++) std::memcpy(&out[y*48],(char*)map.pData+y*map.RowPitch,48*4); c->Unmap(staging,0); check(d->GetDeviceRemovedReason(),"device removed");
 const HRESULT drained = probe_d3d11_drain(d, c, 5000);
 if (FAILED(drained)) {
     std::fprintf(stderr, "D3D11 drain failed: 0x%08lx\n", static_cast<unsigned long>(drained));
     probe_result(stdout, "cube pixels", false);
     std::exit(probe_finish(stdout, 2));
 }
 c->ClearState(); rs->Release(); ss->Release(); indices->Release(); vertices->Release(); layout->Release(); ps->Release(); vs->Release(); pbcode->Release(); vbcode->Release(); staging->Release(); rtv->Release(); target->Release(); srv->Release(); cube->Release(); c->Release(); d->Release(); return out;
}
int main(int argc, char **argv)
{
 probe_options options;
 if (!parse_picture_probe(argc, argv, options))
     return probe_finish(stdout, 2);
 const bool only = options.adapter != PROBE_OURS;
 std::setvbuf(stdout, nullptr, _IONBF, 0);
 const auto ref = render(only ? options.adapter : PROBE_WARP);
 std::vector<unsigned> actual;
 if (!only) actual = render(PROBE_OURS);
 const unsigned expected[6]={0xff0000ff,0xff00ff00,0xffff0000,0xff00ffff,0xffff00ff,0xffffff00}; unsigned bad=0,diff=0;
 for(unsigned y=0;y<8;y++) for(unsigned x=0;x<48;x++) { unsigned i=y*48+x; if(ref[i]!=expected[x/8]) { if(bad<8) std::printf("WARP (%u,%u)=%08x expected=%08x\n",x,y,ref[i],expected[x/8]); bad++; } if(!only && actual[i]!=ref[i]) { if(diff<8) std::printf("vGPU (%u,%u)=%08x WARP=%08x\n",x,y,actual[i],ref[i]); diff++; } }
 std::printf("%s: WARP expected mismatches=%u vGPU differences=%u pixels=384%s\n",bad||diff?"FAIL":"PASS",bad,diff,only ? (options.adapter == PROBE_WARP ? " WARP-only" : " Basic Render-only") : "");
 const bool pass = bad == 0 && diff == 0;
 probe_result(stdout, "cube pixels", pass);
 return probe_finish(stdout, pass ? 0 : 1);
}
