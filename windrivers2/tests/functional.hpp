// SPDX-License-Identifier: MIT
#pragma once
#include "native_harness/d3d.h"
#include "functional_shaders.hpp"
#include <wrl/client.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
using Microsoft::WRL::ComPtr;
using Pixel=std::array<int,4>;
constexpr UINT width=40,height=25;
inline void check(HRESULT hr,const char *op){
    if(FAILED(hr)){std::fprintf(stderr,"%s hr=%08lx\n",op,(unsigned long)hr);throw false;}
}
#define OK(expr) check((expr),#expr)
struct Fixture {
    ComPtr<ID3D11Device> d;
    ComPtr<ID3D11DeviceContext> c;
    ComPtr<ID3D11Texture2D> output,stage;
    ComPtr<ID3D11RenderTargetView> target;
    ComPtr<ID3D11Buffer> constants;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11SamplerState> sampler;
    std::array<unsigned char,width*height*4> pixels;
    ComPtr<ID3D11Texture2D> texture(DXGI_FORMAT fmt,UINT bind,UINT w=width,UINT h=height,
            UINT levels=1,UINT slices=1,UINT misc=0,const D3D11_SUBRESOURCE_DATA *data=nullptr){
        D3D11_TEXTURE2D_DESC desc={};desc.Width=w;desc.Height=h;desc.Format=fmt;
        desc.MipLevels=levels;desc.ArraySize=slices;desc.SampleDesc.Count=1;
        desc.BindFlags=bind;desc.MiscFlags=misc;
        if(!bind){desc.Usage=D3D11_USAGE_STAGING;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;}
        ComPtr<ID3D11Texture2D> t;OK(d->CreateTexture2D(&desc,data,&t));return t;
    }
    ComPtr<ID3D11Buffer> buffer(UINT size,UINT bind,const void *data=nullptr,bool dynamic=false){
        D3D11_BUFFER_DESC b={};b.ByteWidth=size;b.BindFlags=bind;
        if(dynamic){b.Usage=D3D11_USAGE_DYNAMIC;b.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;}
        D3D11_SUBRESOURCE_DATA init={data,0,0};ComPtr<ID3D11Buffer> out;
        OK(d->CreateBuffer(&b,data?&init:nullptr,&out));return out;
    }
    void viewport(float x=0,float y=0,float w=width,float h=height){
        D3D11_VIEWPORT vp={x,y,w,h,0,1};c->RSSetViewports(1,&vp);
    }
    void raster(bool scissor=false){
        D3D11_RASTERIZER_DESC r={};r.FillMode=D3D11_FILL_SOLID;r.CullMode=D3D11_CULL_NONE;
        r.DepthClipEnable=TRUE;r.ScissorEnable=scissor;ComPtr<ID3D11RasterizerState> state;
        OK(d->CreateRasterizerState(&r,&state));c->RSSetState(state.Get());
    }
    void params(float r,float g,float b,float a){
        float v[]={r,g,b,a};c->UpdateSubresource(constants.Get(),0,nullptr,v,0,0);
    }
    template<size_t N> void ps(const unsigned char (&bytes)[N]){
        ComPtr<ID3D11PixelShader> shader;OK(d->CreatePixelShader(bytes,N,nullptr,&shader));c->PSSetShader(shader.Get(),nullptr,0);
    }
    void bind(ID3D11RenderTargetView *rt,ID3D11DepthStencilView *ds=nullptr){c->OMSetRenderTargets(1,&rt,ds);}
    void clear(float r=0,float g=0,float b=0,float a=0){float v[]={r,g,b,a};c->ClearRenderTargetView(target.Get(),v);}
    void sample(ID3D11Texture2D *t,UINT slot=0){
        ComPtr<ID3D11ShaderResourceView> view;OK(d->CreateShaderResourceView(t,nullptr,&view));
        c->PSSetShaderResources(slot,1,view.GetAddressOf());
    }
    void draw(){c->Draw(3,0);}
    void snapshot(){
        c->CopyResource(stage.Get(),output.Get());D3D11_MAPPED_SUBRESOURCE m={};
        OK(c->Map(stage.Get(),0,D3D11_MAP_READ,0,&m));
        for(UINT y=0;y<height;y++)std::memcpy(&pixels[y*width*4],(BYTE*)m.pData+y*m.RowPitch,width*4);
        c->Unmap(stage.Get(),0);
    }
    void expect(UINT x,UINT y,Pixel p,int tol=1){
        for(int k=0;k<4;k++){
            int actual=pixels[(y*width+x)*4+k];
            if(std::abs(actual-p[k])>tol){std::fprintf(stderr,"pixel(%u,%u)[%d]=%d expected=%d\n",x,y,k,actual,p[k]);throw false;}
        }
    }
    Fixture(){
        D3D_FEATURE_LEVEL level=D3D_FEATURE_LEVEL_11_0;
        OK(probe_d3d11_create(PROBE_OURS,0,&level,1,&d,&c));
        output=texture(DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_RENDER_TARGET);
        stage=texture(DXGI_FORMAT_R8G8B8A8_UNORM,0);
        OK(d->CreateRenderTargetView(output.Get(),nullptr,&target));bind(target.Get());clear();viewport();raster();
        OK(d->CreateVertexShader(bc_full,sizeof(bc_full),nullptr,&vs));c->VSSetShader(vs.Get(),nullptr,0);
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        constants=buffer(16,D3D11_BIND_CONSTANT_BUFFER);c->PSSetConstantBuffers(0,1,constants.GetAddressOf());
        params(1,0,0,1);ps(bc_solid);
        D3D11_SAMPLER_DESC s={};s.Filter=D3D11_FILTER_MIN_MAG_MIP_POINT;
        s.AddressU=s.AddressV=s.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;s.MaxLOD=D3D11_FLOAT32_MAX;
        s.ComparisonFunc=D3D11_COMPARISON_NEVER;s.MaxAnisotropy=1;
        OK(d->CreateSamplerState(&s,&sampler));c->PSSetSamplers(0,1,sampler.GetAddressOf());
    }
    ComPtr<ID3D11DepthStencilView> depth(){
        auto t=texture(DXGI_FORMAT_D24_UNORM_S8_UINT,D3D11_BIND_DEPTH_STENCIL);
        ComPtr<ID3D11DepthStencilView> v;OK(d->CreateDepthStencilView(t.Get(),nullptr,&v));bind(target.Get(),v.Get());return v;
    }
    void depthState(const D3D11_DEPTH_STENCIL_DESC &s,UINT ref){
        ComPtr<ID3D11DepthStencilState> state;OK(d->CreateDepthStencilState(&s,&state));c->OMSetDepthStencilState(state.Get(),ref);
    }
    void geometry(ID3D11Buffer *pos,ID3D11Buffer *data){
        D3D11_INPUT_ELEMENT_DESC elems[]={
          {"POSITION",0,DXGI_FORMAT_R32G32_FLOAT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0},
          {"INSTANCE",0,DXGI_FORMAT_R32G32B32A32_FLOAT,1,0,D3D11_INPUT_PER_INSTANCE_DATA,1}};
        ComPtr<ID3D11InputLayout> layout;OK(d->CreateInputLayout(elems,2,bc_geometry,sizeof(bc_geometry),&layout));
        ComPtr<ID3D11VertexShader> shader;OK(d->CreateVertexShader(bc_geometry,sizeof(bc_geometry),nullptr,&shader));
        c->IASetInputLayout(layout.Get());c->VSSetShader(shader.Get(),nullptr,0);
        ID3D11Buffer *bufs[]={pos,data};UINT strides[]={8,16},offsets[]={0,0};
        c->IASetVertexBuffers(0,2,bufs,strides,offsets);ps(bc_colored);
    }
};
inline int run(const char *name,void (*test)(Fixture&)){
    bool pass=false;
    try{Fixture f;test(f);pass=true;}catch(bool){}
    probe_result(stdout,name,pass);return probe_finish(stdout,pass?0:1);
}
