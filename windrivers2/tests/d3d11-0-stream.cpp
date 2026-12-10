// SPDX-License-Identifier: MIT
#include <d3d11.h>
#include "d3d10-device-common.hpp"
#include "d3d11-0-test.hpp"

static ComPtr<ID3DBlob> compile(const char *source, const char *profile)
{
    ComPtr<ID3DBlob> code;
    check(D3DCompile(source, strlen(source), nullptr, nullptr, nullptr, "main", profile,
        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, nullptr), profile);
    return code;
}

template<class T>
static T result(ID3D11DeviceContext *ctx, ID3D11Asynchronous *query)
{
    T value{};
    const ULONGLONG deadline = GetTickCount64() + 3000;
    do {
        HRESULT hr = ctx->GetData(query, &value, sizeof(value), 0);
        if (hr == S_OK) return value;
        check(hr, "GetData");
        Sleep(1);
    } while (GetTickCount64() < deadline);
    throw E_FAIL;
}

static void run()
{
    if (!select_11_0()) throw E_FAIL;
    auto adapter = find_adapter();
    ComPtr<ID3D11Device> d;
    ComPtr<ID3D11DeviceContext> ctx;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0;
    check(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, &level, 1,
        D3D11_SDK_VERSION, &d, nullptr, &ctx), "CreateDevice");
    if (!using_11_0()) throw E_FAIL;

    auto vc = compile("float4 main(float4 p:POSITION):SV_Position{return p;}", "vs_4_0");
    auto gc = compile("struct V{float4 p:SV_Position;}; [maxvertexcount(3)] void main("
        "triangle V v[3],inout TriangleStream<V> s){s.Append(v[0]);s.Append(v[1]);s.Append(v[2]);}", "gs_4_0");
    auto pc = compile("float4 main():SV_Target{return float4(1,0,0,1);}", "ps_4_0");
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11GeometryShader> gs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11InputLayout> layout;
    const UINT stride=16, offset=0;
    D3D11_SO_DECLARATION_ENTRY so={0,"SV_Position",0,0,4,0};
    D3D11_INPUT_ELEMENT_DESC element={"POSITION",0,DXGI_FORMAT_R32G32B32A32_FLOAT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0};
    check(d->CreateVertexShader(vc->GetBufferPointer(),vc->GetBufferSize(),nullptr,&vs),"VS");
    check(d->CreateInputLayout(&element,1,vc->GetBufferPointer(),vc->GetBufferSize(),&layout),"layout");
    check(d->CreateGeometryShaderWithStreamOutput(gc->GetBufferPointer(),gc->GetBufferSize(),
        &so,1,&stride,1,0,nullptr,&gs),"GS with SO");
    check(d->CreatePixelShader(pc->GetBufferPointer(),pc->GetBufferSize(),nullptr,&ps),"PS");
    const float vertices[][4]={{-1,-1,0,1},{-1,3,0,1},{3,-1,0,1}};
    D3D11_BUFFER_DESC bd={sizeof(vertices),D3D11_USAGE_DEFAULT,D3D11_BIND_VERTEX_BUFFER,0,0,0};
    D3D11_SUBRESOURCE_DATA init={vertices,0,0};
    ComPtr<ID3D11Buffer> vb,out,read;
    check(d->CreateBuffer(&bd,&init,&vb),"VB");
    bd.BindFlags |= D3D11_BIND_STREAM_OUTPUT;
    check(d->CreateBuffer(&bd,nullptr,&out),"SO buffer");
    bd.BindFlags=0; bd.Usage=D3D11_USAGE_STAGING; bd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    check(d->CreateBuffer(&bd,nullptr,&read),"SO staging");
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->IASetInputLayout(layout.Get());
    ctx->IASetVertexBuffers(0,1,vb.GetAddressOf(),&stride,&offset);
    ctx->VSSetShader(vs.Get(),nullptr,0);
    ctx->GSSetShader(gs.Get(),nullptr,0);
    ctx->SOSetTargets(1,out.GetAddressOf(),&offset);
    D3D11_QUERY_DESC queryDesc={D3D11_QUERY_SO_STATISTICS,0};
    ComPtr<ID3D11Query> stats,occ;
    ComPtr<ID3D11Predicate> overflow;
    check(d->CreateQuery(&queryDesc,&stats),"SO stats");
    queryDesc.Query=D3D11_QUERY_SO_OVERFLOW_PREDICATE;
    check(d->CreatePredicate(&queryDesc,&overflow),"SO overflow");
    queryDesc.Query=D3D11_QUERY_OCCLUSION;
    check(d->CreateQuery(&queryDesc,&occ),"occlusion");
    ctx->Begin(stats.Get()); ctx->Begin(overflow.Get());
    ctx->Draw(3,0); ctx->Draw(3,0);
    ctx->End(overflow.Get()); ctx->End(stats.Get());
    ctx->SOSetTargets(0,nullptr,nullptr);
    ctx->GSSetShader(nullptr,nullptr,0);
    auto counts=result<D3D11_QUERY_DATA_SO_STATISTICS>(ctx.Get(),stats.Get());
    if (counts.NumPrimitivesWritten!=1 || counts.PrimitivesStorageNeeded!=2 ||
        !result<BOOL>(ctx.Get(),overflow.Get())) throw E_FAIL;
    ctx->CopyResource(read.Get(),out.Get());
    D3D11_MAPPED_SUBRESOURCE map{};
    check(ctx->Map(read.Get(),0,D3D11_MAP_READ,0,&map),"map SO");
    bool same=!memcmp(map.pData,vertices,sizeof(vertices));
    ctx->Unmap(read.Get(),0);
    if (!same) throw E_FAIL;

    D3D11_TEXTURE2D_DESC td={32,32,1,1,DXGI_FORMAT_R8G8B8A8_UNORM,{1,0},
        D3D11_USAGE_DEFAULT,D3D11_BIND_RENDER_TARGET,0,0};
    ComPtr<ID3D11Texture2D> rt, staging;
    ComPtr<ID3D11RenderTargetView> view;
    check(d->CreateTexture2D(&td,nullptr,&rt),"target");
    check(d->CreateRenderTargetView(rt.Get(),nullptr,&view),"RTV");
    td.Usage=D3D11_USAGE_STAGING; td.BindFlags=0; td.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    check(d->CreateTexture2D(&td,nullptr,&staging),"staging");
    ctx->IASetVertexBuffers(0,1,out.GetAddressOf(),&stride,&offset);
    ctx->PSSetShader(ps.Get(),nullptr,0);
    ctx->OMSetRenderTargets(1,view.GetAddressOf(),nullptr);
    const D3D11_VIEWPORT viewport={0,0,32,32,0,1};
    ctx->RSSetViewports(1,&viewport);
    const float blue[]={0,0,1,1};
    D3D11_FEATURE_DATA_THREADING threading{};
    check(d->CheckFeatureSupport(D3D11_FEATURE_THREADING,&threading,sizeof(threading)),"threading caps");
    if (threading.DriverCommandLists) throw E_FAIL;
    ComPtr<ID3D11DeviceContext> deferred;
    ComPtr<ID3D11CommandList> list;
    check(d->CreateDeferredContext(0,&deferred),"emulated deferred context");
    deferred->ClearRenderTargetView(view.Get(),blue);
    check(deferred->FinishCommandList(FALSE,&list),"finish emulated list");
    ctx->ExecuteCommandList(list.Get(),TRUE);
    const BOOL skip_values[] = {TRUE,FALSE};
    for (BOOL skip : skip_values) {
        ctx->Begin(occ.Get());
        ctx->SetPredication(overflow.Get(),skip);
        ctx->DrawAuto();
        ctx->SetPredication(nullptr,FALSE);
        ctx->End(occ.Get());
        if (result<UINT64>(ctx.Get(),occ.Get())!=(skip?0u:1024u)) throw E_FAIL;
        ctx->CopyResource(staging.Get(),rt.Get());
        check(ctx->Map(staging.Get(),0,D3D11_MAP_READ,0,&map),"map target");
        UINT pixel;
        memcpy(&pixel,static_cast<BYTE *>(map.pData)+16*map.RowPitch+16*4,4);
        ctx->Unmap(staging.Get(),0);
        if (pixel!=(skip?0xffff0000u:0xff0000ffu)) throw E_FAIL;
    }
    check(d->GetDeviceRemovedReason(),"device status");
}

int main()
{
    try { run(); puts("RESULT d3d11-0-stream PASS"); return 0; }
    catch (HRESULT) { puts("RESULT d3d11-0-stream FAIL"); return 1; }
}
