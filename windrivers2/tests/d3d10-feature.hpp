// SPDX-License-Identifier: MIT
#pragma once
#include "d3d10-device-common.hpp"
#include <array>

enum class Feature { geometry, stream_output, msaa, instanced, indexed_instanced,
    array, cube, level101, coverage, queries };

static ComPtr<ID3DBlob> shader(const char *source, const char *profile)
{
    ComPtr<ID3DBlob> blob, errors;
    HRESULT hr = D3DCompile(source, std::strlen(source), nullptr, nullptr, nullptr, "main",
                            profile, 0, 0, &blob, &errors);
    if (FAILED(hr) && errors) std::fprintf(stderr, "%s\n", (char *)errors->GetBufferPointer());
    check(hr, profile);
    return blob;
}

static void require(bool ok, const char *message)
{
    if (!ok) check(E_FAIL, message);
}

static void wait_query(ID3D10Query *query, void *data, UINT size)
{
    const ULONGLONG start = GetTickCount64();
    HRESULT hr;
    while ((hr = query->GetData(data, size, 0)) == S_FALSE) {
        require(GetTickCount64() - start < 5000, "query timeout");
        Sleep(1);
    }
    check(hr, "GetData");
}

static void feature_test(Feature feature)
{
    const bool gs = feature == Feature::geometry || feature == Feature::stream_output;
    const bool instanced = feature == Feature::instanced || feature == Feature::indexed_instanced;
    const bool multisampled = feature == Feature::msaa || feature == Feature::coverage;
    if (feature == Feature::geometry) SetEnvironmentVariableW(L"OSVGPU_GEOMETRY_DRAW_QUALIFY", L"1");
    auto level = feature == Feature::level101 ? D3D10_FEATURE_LEVEL_10_1 : D3D10_FEATURE_LEVEL_10_0;
    auto d = create_device(level);
    require(d->GetFeatureLevel() == level, "feature level");

    // An oversized clockwise triangle covers exactly the viewport.
    float vertices[][4] = {{-1,1,0,1},{3,1,0,1},{-1,-3,0,1},{-1,1,0,1}};
    const char *vertex = "float4 main(float4 p:POSITION):SV_Position{return p;}";
    if (instanced) {
        vertices[1][0] = 1;
        vertices[2][1] = -1;
        vertex = "float4 main(float4 p:POSITION,uint id:SV_InstanceID):SV_Position"
                 "{p.x=p.x*0.5-0.5+id;return p;}";
    }
    auto vsCode = shader(vertex, "vs_4_0");
    ComPtr<ID3D10VertexShader> vs;
    check(d->CreateVertexShader(vsCode->GetBufferPointer(), vsCode->GetBufferSize(), &vs), "VS");
    const char *pixel = "float4 main():SV_Target{return float4(1,0,0,1);}";
    if (feature == Feature::coverage)
        pixel = "float4 main(float4 p:SV_Position):SV_Target{return float4(1,0,0,p.x<8?0:1);}";
    if (feature == Feature::array)
        pixel = "Texture2DArray t;SamplerState s;float4 main(float4 p:SV_Position):SV_Target"
                "{return t.Sample(s,float3(0.5,0.5,p.x<8?0:1));}";
    if (feature == Feature::cube)
        pixel = "TextureCube t;SamplerState s;float4 main(float4 p:SV_Position):SV_Target"
                "{return t.Sample(s,float3(p.x<8?1:-1,0,0));}";
    auto psCode = shader(pixel, "ps_4_0");
    ComPtr<ID3D10PixelShader> ps;
    check(d->CreatePixelShader(psCode->GetBufferPointer(), psCode->GetBufferSize(), &ps), "PS");
    ComPtr<ID3D10InputLayout> layout;
    D3D10_INPUT_ELEMENT_DESC element = {"POSITION",0,DXGI_FORMAT_R32G32B32A32_FLOAT,0,0,
                                         D3D10_INPUT_PER_VERTEX_DATA,0};
    check(d->CreateInputLayout(&element, 1, vsCode->GetBufferPointer(), vsCode->GetBufferSize(),
                               &layout), "input layout");
    D3D10_BUFFER_DESC bd = {sizeof(vertices), D3D10_USAGE_IMMUTABLE, D3D10_BIND_VERTEX_BUFFER,0,0};
    if (feature == Feature::indexed_instanced) std::memcpy(vertices[0], vertices[1], 16);
    D3D10_SUBRESOURCE_DATA data = {vertices,0,0};
    ComPtr<ID3D10Buffer> vb, indices, captured, capturedRead;
    check(d->CreateBuffer(&bd, &data, &vb), "vertex buffer");
    const UINT stride = 16, offset = 0;
    d->IASetInputLayout(layout.Get());
    d->IASetVertexBuffers(0,1,vb.GetAddressOf(),&stride,&offset);
    d->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    d->VSSetShader(vs.Get());
    d->PSSetShader(ps.Get());
    ComPtr<ID3D10GeometryShader> geometry;
    if (gs) {
        auto code = shader("struct V{float4 pos:SV_Position;};[maxvertexcount(3)] void main(triangle V p[3],"
            "inout TriangleStream<V> stream){stream.Append(p[0]);stream.Append(p[1]);"
            "stream.Append(p[2]);}", "gs_4_0");
        if (feature == Feature::stream_output) {
            D3D10_SO_DECLARATION_ENTRY decl = {"SV_Position",0,0,4,0};
            check(d->CreateGeometryShaderWithStreamOutput(code->GetBufferPointer(),code->GetBufferSize(),
                &decl,1,16,&geometry),"GS with stream output");
            bd.ByteWidth = 3 * sizeof(vertices[0]);
            bd.Usage = D3D10_USAGE_DEFAULT;
            bd.BindFlags = D3D10_BIND_STREAM_OUTPUT | D3D10_BIND_VERTEX_BUFFER;
            check(d->CreateBuffer(&bd,nullptr,&captured),"SO buffer");
            bd.Usage = D3D10_USAGE_STAGING;
            bd.BindFlags = 0;
            bd.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
            check(d->CreateBuffer(&bd,nullptr,&capturedRead),"SO staging");
            d->SOSetTargets(1,captured.GetAddressOf(),&offset);
        } else {
            check(d->CreateGeometryShader(code->GetBufferPointer(),code->GetBufferSize(),&geometry),"GS");
        }
        d->GSSetShader(geometry.Get());
    }
    ComPtr<ID3D10Texture2D> texture;
    ComPtr<ID3D10ShaderResourceView> view;
    ComPtr<ID3D10SamplerState> sampler;
    if (feature == Feature::array || feature == Feature::cube) {
        const bool cube = feature == Feature::cube;
        D3D10_TEXTURE2D_DESC td = {4,4,1,cube?6u:2u,cube?DXGI_FORMAT_R16G16B16A16_FLOAT:
            DXGI_FORMAT_R8G8B8A8_UNORM,{1,0},D3D10_USAGE_DEFAULT,D3D10_BIND_SHADER_RESOURCE,
            0,cube?UINT(D3D10_RESOURCE_MISC_TEXTURECUBE):0u};
        std::array<std::array<UINT64,16>,6> faces{};
        std::array<D3D10_SUBRESOURCE_DATA,6> init{};
        for (UINT i=0;i<td.ArraySize;++i) {
            const UINT color=i==0?0xff0000ff:0xff00ff00;
            faces[i].fill(cube?(i==0?0x3c00000000003c00ull:0x3c0000003c000000ull):
                          (UINT64(color)<<32)|color);
            init[i]={faces[i].data(),cube?32u:16u,0};
        }
        check(d->CreateTexture2D(&td,init.data(),&texture),"sample texture");
        check(d->CreateShaderResourceView(texture.Get(),nullptr,&view),"SRV");
        D3D10_SAMPLER_DESC sd = {D3D10_FILTER_MIN_MAG_MIP_POINT,D3D10_TEXTURE_ADDRESS_CLAMP,
            D3D10_TEXTURE_ADDRESS_CLAMP,D3D10_TEXTURE_ADDRESS_CLAMP,0,1,D3D10_COMPARISON_NEVER,{},0,D3D10_FLOAT32_MAX};
        check(d->CreateSamplerState(&sd,&sampler),"sampler");
        d->PSSetSamplers(0,1,sampler.GetAddressOf());
        d->PSSetShaderResources(0,1,view.GetAddressOf());
    }
    D3D10_TEXTURE2D_DESC td = {32,32,1,1,DXGI_FORMAT_R8G8B8A8_UNORM,{multisampled?4u:1u,0},
                               D3D10_USAGE_DEFAULT,D3D10_BIND_RENDER_TARGET,0,0};
    ComPtr<ID3D10Texture2D> target, resolved, staging;
    ComPtr<ID3D10RenderTargetView> rtv;
    check(d->CreateTexture2D(&td,nullptr,&target),"render target");
    check(d->CreateRenderTargetView(target.Get(),nullptr,&rtv),"RTV");
    td.SampleDesc.Count = 1;
    if (multisampled) check(d->CreateTexture2D(&td,nullptr,&resolved),"resolve target");
    td.Usage=D3D10_USAGE_STAGING;
    td.BindFlags=0;
    td.CPUAccessFlags=D3D10_CPU_ACCESS_READ;
    check(d->CreateTexture2D(&td,nullptr,&staging),"staging");
    const float blue[]={0,0,1,1};
    d->ClearRenderTargetView(rtv.Get(),blue);
    d->OMSetRenderTargets(1,rtv.GetAddressOf(),nullptr);
    D3D10_VIEWPORT vp={0,0,16,16,0,1};
    d->RSSetViewports(1,&vp);
    ComPtr<ID3D10BlendState> blend;
    if (feature==Feature::coverage) {
        D3D10_BLEND_DESC desc={};
        desc.AlphaToCoverageEnable=TRUE;
        desc.SrcBlend=desc.SrcBlendAlpha=D3D10_BLEND_ONE;
        desc.DestBlend=desc.DestBlendAlpha=D3D10_BLEND_ZERO;
        desc.BlendOp=desc.BlendOpAlpha=D3D10_BLEND_OP_ADD;
        desc.RenderTargetWriteMask[0]=D3D10_COLOR_WRITE_ENABLE_ALL;
        check(d->CreateBlendState(&desc,&blend),"alpha coverage");
        d->OMSetBlendState(blend.Get(),nullptr,~0u);
    }
    if (feature==Feature::msaa) d->OMSetBlendState(nullptr,nullptr,3u);
    ComPtr<ID3D10Query> occlusion,event;
    if (feature==Feature::queries) {
        D3D10_QUERY_DESC q={D3D10_QUERY_EVENT,0};
        check(d->CreateQuery(&q,&event),"event");
        q.Query=D3D10_QUERY_OCCLUSION;
        check(d->CreateQuery(&q,&occlusion),"occlusion");
        occlusion->Begin();
    }
    if (feature==Feature::indexed_instanced) {
        const unsigned short elements[]={3,1,2};
        bd={sizeof(elements),D3D10_USAGE_IMMUTABLE,D3D10_BIND_INDEX_BUFFER,0,0};
        data={elements,0,0};
        check(d->CreateBuffer(&bd,&data,&indices),"index buffer");
        d->IASetIndexBuffer(indices.Get(),DXGI_FORMAT_R16_UINT,0);
        d->DrawIndexedInstanced(3,2,0,0,0);
    } else if (instanced) d->DrawInstanced(3,2,0,0);
    else d->Draw(3,0);
    if (occlusion) {
        occlusion->End();
        event->End();
        BOOL done=FALSE;
        UINT64 samples=0;
        wait_query(event.Get(),&done,sizeof(done));
        wait_query(occlusion.Get(),&samples,sizeof(samples));
        require(done && samples==256,"occlusion samples or event completion");
    }
    if (feature==Feature::geometry) {
        // A GS bypass would paint this second viewport red.
        auto code=shader("struct V{float4 pos:SV_Position;};[maxvertexcount(3)] "
            "void main(triangle V p[3],inout TriangleStream<V> s)"
            "{s.Append(p[0]);s.Append(p[1]);s.Append(p[1]);}", "gs_4_0");
        ComPtr<ID3D10GeometryShader> degenerate;
        check(d->CreateGeometryShader(code->GetBufferPointer(),code->GetBufferSize(),&degenerate),"degenerate GS");
        d->GSSetShader(degenerate.Get());
        vp.TopLeftX=16;
        d->RSSetViewports(1,&vp);
        d->Draw(3,0);
    }
    d->ClearState();
    if (captured) {
        d->CopyResource(capturedRead.Get(),captured.Get());
        void *bytes=nullptr;
        check(capturedRead->Map(D3D10_MAP_READ,0,&bytes),"map SO");
        const bool equal=!std::memcmp(bytes,vertices,3 * sizeof(vertices[0]));
        capturedRead->Unmap();
        require(equal,"stream output positions");
        d->ClearRenderTargetView(rtv.Get(),blue);
        d->OMSetRenderTargets(1,rtv.GetAddressOf(),nullptr);
        d->RSSetViewports(1,&vp);
        d->IASetInputLayout(layout.Get());
        d->IASetVertexBuffers(0,1,captured.GetAddressOf(),&stride,&offset);
        d->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        d->VSSetShader(vs.Get());
        d->PSSetShader(ps.Get());
        d->DrawAuto();
        d->ClearState();
    }
    if (resolved) d->ResolveSubresource(resolved.Get(),0,target.Get(),0,td.Format);
    d->CopyResource(staging.Get(),resolved?resolved.Get():target.Get());
    D3D10_MAPPED_TEXTURE2D map;
    check(staging->Map(0,D3D10_MAP_READ,0,&map),"map staging");
    UINT errors=0;
    for (UINT y=0;y<32;++y) {
        auto row=reinterpret_cast<const UINT *>(static_cast<const BYTE *>(map.pData)+y*map.RowPitch);
        for (UINT x=0;x<32;++x) {
            UINT expected=0xffff0000;
            if (x<16 && y<16) {
                bool drawn=!instanced || 2*(x%8)+y+1<16;
                if (feature==Feature::coverage && x<8) drawn=false;
                if (drawn) expected=view && x>=8?0xff00ff00:0xff0000ff;
                if (feature==Feature::msaa) expected=0xff800080;
            }
            errors+=row[x]!=expected;
        }
    }
    staging->Unmap(0);
    if (errors) std::fprintf(stderr,"%u of 1024 pixels differed\n",errors);
    require(!errors,"pixel readback");
    check(d->GetDeviceRemovedReason(),"device status");
}

static int run_feature(Feature feature,const char *name)
{
    try { feature_test(feature); }
    catch (HRESULT) { std::printf("RESULT %s FAIL\n",name); return 1; }
    std::printf("RESULT %s PASS\n",name);
    return 0;
}
