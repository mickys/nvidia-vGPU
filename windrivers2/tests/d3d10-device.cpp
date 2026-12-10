// SPDX-License-Identifier: MIT
#include <d3d10_1.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstring>
#include "native_harness/harness.h"

using Microsoft::WRL::ComPtr;

static void check(HRESULT hr, const char *operation)
{
    if (FAILED(hr)) {
        std::fprintf(stderr, "%s failed (0x%08lx)\n", operation, (unsigned long)hr);
        throw hr;
    }
}

static ComPtr<IDXGIAdapter> find_adapter()
{
    ComPtr<IDXGIFactory> factory;
    check(CreateDXGIFactory(IID_PPV_ARGS(factory.GetAddressOf())), "CreateDXGIFactory");
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter> adapter;
        check(factory->EnumAdapters(i, &adapter), "EnumAdapters for OSVGPU");
        DXGI_ADAPTER_DESC desc;
        check(adapter->GetDesc(&desc), "GetDesc");
        if (probe_adapter_matches(PROBE_OURS, desc.Description, desc.VendorId, desc.DeviceId, false))
            return adapter;
    }
}

static ComPtr<ID3DBlob> compile(const char *entry, const char *profile)
{
    static const char source[] = R"(
        Texture2D image; SamplerState pointSampler;
        struct Vertex { float4 position : SV_Position; float2 uv : TEXCOORD0; };
        Vertex vs(float4 v : POSITION) {
            Vertex o; o.position = float4(v.xy, 0, 1); o.uv = v.zw; return o;
        }
        float4 ps(Vertex v) : SV_Target { return image.Sample(pointSampler, v.uv); }
    )";
    ComPtr<ID3DBlob> result;
    check(D3DCompile(source, sizeof(source)-1, nullptr, nullptr, nullptr, entry, profile,
                     0, 0, &result, nullptr), entry);
    return result;
}

static int run()
{
    auto adapter = find_adapter();
    ComPtr<ID3D10Device1> device;
    HMODULE runtime = LoadLibraryExW(L"d3d10_1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!runtime) check(HRESULT_FROM_WIN32(GetLastError()), "Load d3d10_1.dll");
    FARPROC symbol = GetProcAddress(runtime, "D3D10CreateDevice1");
    if (!symbol) check(HRESULT_FROM_WIN32(GetLastError()), "Find D3D10CreateDevice1");
    decltype(&D3D10CreateDevice1) create;
    static_assert(sizeof(create) == sizeof(symbol));
    std::memcpy(&create, &symbol, sizeof(create));
    check(create(adapter.Get(), D3D10_DRIVER_TYPE_HARDWARE, nullptr, 0,
          D3D10_FEATURE_LEVEL_10_0, D3D10_1_SDK_VERSION, &device), "D3D10CreateDevice1");

    const float quad[][4] = {{-1,1,0,0},{1,1,1,0},{-1,-1,0,1},{1,-1,1,1}};
    D3D10_BUFFER_DESC bd = {sizeof(quad), D3D10_USAGE_IMMUTABLE, D3D10_BIND_VERTEX_BUFFER, 0, 0};
    D3D10_SUBRESOURCE_DATA data = {quad, 0, 0};
    ComPtr<ID3D10Buffer> vb;
    check(device->CreateBuffer(&bd, &data, &vb), "CreateBuffer");
    auto vsCode = compile("vs", "vs_4_0");
    auto psCode = compile("ps", "ps_4_0");
    ComPtr<ID3D10VertexShader> vs;
    ComPtr<ID3D10PixelShader> ps;
    ComPtr<ID3D10InputLayout> layout;
    D3D10_INPUT_ELEMENT_DESC element = {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT,
                                        0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0};
    check(device->CreateInputLayout(&element, 1, vsCode->GetBufferPointer(),
          vsCode->GetBufferSize(), &layout), "CreateInputLayout");
    check(device->CreateVertexShader(vsCode->GetBufferPointer(), vsCode->GetBufferSize(), &vs), "VS");
    check(device->CreatePixelShader(psCode->GetBufferPointer(), psCode->GetBufferSize(), &ps), "PS");

    const UINT colors[] = {0xff0000ff, 0xff00ff00, 0xffff0000, 0xffffffff};
    data = {colors, 8, 0};
    D3D10_TEXTURE2D_DESC td = {2, 2, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1,0},
                               D3D10_USAGE_DEFAULT, D3D10_BIND_SHADER_RESOURCE, 0, 0};
    ComPtr<ID3D10Texture2D> texture, target, staging;
    ComPtr<ID3D10ShaderResourceView> srv;
    ComPtr<ID3D10RenderTargetView> rtv;
    check(device->CreateTexture2D(&td, &data, &texture), "CreateTexture");
    check(device->CreateShaderResourceView(texture.Get(), nullptr, &srv), "CreateSRV");
    td.Width = td.Height = 64;
    td.BindFlags = D3D10_BIND_RENDER_TARGET;
    check(device->CreateTexture2D(&td, nullptr, &target), "CreateTarget");
    check(device->CreateRenderTargetView(target.Get(), nullptr, &rtv), "CreateRTV");
    td.Usage = D3D10_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    check(device->CreateTexture2D(&td, nullptr, &staging), "CreateStaging");
    D3D10_SAMPLER_DESC sd = {D3D10_FILTER_MIN_MAG_MIP_POINT, D3D10_TEXTURE_ADDRESS_CLAMP,
        D3D10_TEXTURE_ADDRESS_CLAMP, D3D10_TEXTURE_ADDRESS_CLAMP, 0, 1, D3D10_COMPARISON_NEVER,
        {}, 0, D3D10_FLOAT32_MAX};
    ComPtr<ID3D10SamplerState> sampler;
    check(device->CreateSamplerState(&sd, &sampler), "CreateSampler");
    const float clear[] = {1, 0, 1, 1};
    const UINT stride = sizeof(quad[0]), offset = 0;
    D3D10_VIEWPORT vp = {0, 0, 32, 32, 0, 1};
    device->ClearRenderTargetView(rtv.Get(), clear);
    device->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
    device->RSSetViewports(1, &vp);
    device->IASetInputLayout(layout.Get());
    device->IASetVertexBuffers(0, 1, vb.GetAddressOf(), &stride, &offset);
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    device->VSSetShader(vs.Get());
    device->PSSetShader(ps.Get());
    device->PSSetSamplers(0, 1, sampler.GetAddressOf());
    device->PSSetShaderResources(0, 1, srv.GetAddressOf());
    device->Draw(4, 0);
    device->ClearState();
    device->CopyResource(staging.Get(), target.Get());
    D3D10_MAPPED_TEXTURE2D mapped;
    check(staging->Map(0, D3D10_MAP_READ, 0, &mapped), "Map staging");
    UINT mismatches = 0;
    for (UINT y = 0; y < 64; ++y) {
        auto row = reinterpret_cast<const UINT *>(static_cast<const BYTE *>(mapped.pData) + y * mapped.RowPitch);
        for (UINT x = 0; x < 64; ++x) {
            UINT expected = x < 32 && y < 32 ? colors[(y / 16) * 2 + x / 16] : 0xffff00ff;
            mismatches += row[x] != expected;
        }
    }
    staging->Unmap(0);
    check(device->GetDeviceRemovedReason(), "device status");
    if (mismatches) {
        std::fprintf(stderr, "%u of 4096 pixels differed\n", mismatches);
        return 1;
    }
    std::puts("PASS");
    return 0;
}

int main()
{
    try { return run(); }
    catch (HRESULT) { return 2; }
}
