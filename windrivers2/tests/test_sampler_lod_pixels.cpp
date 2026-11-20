// SPDX-License-Identifier: MIT
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstring>
#include <cwchar>

using Microsoft::WRL::ComPtr;

struct Pixel { BYTE rgba[4]; };

static constexpr Pixel colors[] = {{{255, 0, 0, 255}}, {{0, 255, 0, 255}}};
static constexpr UINT tile = 32;
static constexpr UINT texture_size = 8;

// One screen pixel advances exactly gradient UV units on each axis.
static const char shaders[] = R"(
cbuffer Parameters : register(b0) { float gradient; };
Texture2D<float4> tex : register(t0);
SamplerState sampler_lod : register(s0);

float4 vs(uint id : SV_VertexID) : SV_Position
{
    return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1);
}
float4 ps(float4 pos : SV_Position) : SV_Target
{
    return tex.SampleGrad(sampler_lod, pos.xy * gradient,
                          float2(gradient, 0), float2(0, gradient));
}
)";

struct Case {
    const char *name;
    float gradient, min_lod, max_lod, bias;
    UINT mip;
};

static constexpr Case cases[] = {
    {"grad-lod0",              1.0f / texture_size, 0, 2,  0, 0},
    {"grad-lod1",              2.0f / texture_size, 0, 2,  0, 1},
    {"raise-min",              1.0f / texture_size, 1, 2,  0, 1},
    {"lower-max",              2.0f / texture_size, 0, 0,  0, 0},
    {"bias-positive",          1.0f / texture_size, 0, 2, +1, 1},
    {"bias-negative",          2.0f / texture_size, 0, 2, -1, 0},
    {"bias-positive-capped",   1.0f / texture_size, 0, 0, +1, 0},
    {"bias-negative-floored",  2.0f / texture_size, 1, 2, -1, 1},
};
static constexpr UINT width = tile * (sizeof(cases) / sizeof(cases[0]));

static bool check(const char *step, HRESULT hr)
{
    if (FAILED(hr))
        std::fprintf(stderr, "%s failed (0x%08lx)\n", step, static_cast<unsigned long>(hr));
    return SUCCEEDED(hr);
}

#define CHECK(call) do { if (!check(#call, (call))) return 1; } while (0)

static HRESULT compile(const char *entry, const char *profile, ID3DBlob **code)
{
    ComPtr<ID3DBlob> errors;
    const HRESULT hr = D3DCompile(shaders, sizeof(shaders) - 1, nullptr, nullptr, nullptr,
                                  entry, profile, D3DCOMPILE_ENABLE_STRICTNESS, 0,
                                  code, &errors);
    if (errors)
        std::fputs(static_cast<const char *>(errors->GetBufferPointer()), stderr);
    return hr;
}

int main(int argc, char **argv)
{
    const bool wine = argc == 2 && !std::strcmp(argv[1], "--wine-llvmpipe");
    if (argc != 1 && !wine) {
        std::fprintf(stderr, "Usage: %s [--wine-llvmpipe]\n", argv[0]);
        return 2;
    }

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    const D3D_FEATURE_LEVEL requested = D3D_FEATURE_LEVEL_11_0;
    CHECK(D3D11CreateDevice(nullptr, wine ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP,
                            nullptr, 0, &requested, 1, D3D11_SDK_VERSION,
                            &device, nullptr, &ctx));
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC adapter_desc = {};
    CHECK(device.As(&dxgi));
    CHECK(dxgi->GetAdapter(&adapter));
    CHECK(adapter->GetDesc(&adapter_desc));
    std::printf("backend=%s adapter=%ls vendor=%04x device=%04x\n",
                wine ? "Wine D3D11" : "WARP", adapter_desc.Description,
                adapter_desc.VendorId, adapter_desc.DeviceId);
    if (wine && !std::wcsstr(adapter_desc.Description, L"llvmpipe")) {
        std::fputs("Wine software reference requires an llvmpipe adapter\n", stderr);
        return 1;
    }

    ComPtr<ID3DBlob> code;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    CHECK(compile("vs", "vs_5_0", &code));
    CHECK(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vs));
    CHECK(compile("ps", "ps_5_0", &code));
    CHECK(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &ps));

    Pixel mip0[texture_size * texture_size];
    Pixel mip1[texture_size * texture_size / 4];
    for (auto &pixel : mip0)
        pixel = colors[0];
    for (auto &pixel : mip1)
        pixel = colors[1];

    const D3D11_SUBRESOURCE_DATA data[] = {
        {mip0, texture_size * sizeof(Pixel), 0},
        {mip1, texture_size / 2 * sizeof(Pixel), 0},
    };
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = desc.Height = texture_size;
    desc.MipLevels = 2;
    desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> texture, target, staging;
    ComPtr<ID3D11ShaderResourceView> view;
    CHECK(device->CreateTexture2D(&desc, data, &texture));
    CHECK(device->CreateShaderResourceView(texture.Get(), nullptr, &view));
    desc.Width = width;
    desc.Height = tile;
    desc.MipLevels = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11RenderTargetView> rtv;
    CHECK(device->CreateTexture2D(&desc, nullptr, &target));
    CHECK(device->CreateRenderTargetView(target.Get(), nullptr, &rtv));
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(device->CreateTexture2D(&desc, nullptr, &staging));

    const D3D11_BUFFER_DESC buffer_desc = {16, D3D11_USAGE_DEFAULT,
                                          D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    ComPtr<ID3D11Buffer> params;
    CHECK(device->CreateBuffer(&buffer_desc, nullptr, &params));
    const float clear[] = {0, 0, 1, 1};
    ctx->ClearRenderTargetView(rtv.Get(), clear);
    ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs.Get(), nullptr, 0);
    ctx->PSSetShader(ps.Get(), nullptr, 0);
    ctx->PSSetShaderResources(0, 1, view.GetAddressOf());
    ctx->PSSetConstantBuffers(0, 1, params.GetAddressOf());

    D3D11_VIEWPORT viewport = {0, 0, tile, tile, 0, 1};
    for (const Case &test : cases) {
        D3D11_SAMPLER_DESC sampler_desc = {};
        sampler_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        sampler_desc.AddressU = sampler_desc.AddressV = sampler_desc.AddressW =
            D3D11_TEXTURE_ADDRESS_CLAMP;
        sampler_desc.MaxAnisotropy = 1;
        sampler_desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sampler_desc.MinLOD = test.min_lod;
        sampler_desc.MaxLOD = test.max_lod;
        sampler_desc.MipLODBias = test.bias;
        ComPtr<ID3D11SamplerState> sampler;
        CHECK(device->CreateSamplerState(&sampler_desc, &sampler));
        const float values[4] = {test.gradient};
        ctx->UpdateSubresource(params.Get(), 0, nullptr, values, 0, 0);
        ctx->RSSetViewports(1, &viewport);
        ctx->PSSetSamplers(0, 1, sampler.GetAddressOf());
        ctx->Draw(3, 0);
        viewport.TopLeftX += tile;
    }

    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    ctx->CopyResource(staging.Get(), target.Get());
    D3D11_MAPPED_SUBRESOURCE map = {};
    CHECK(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map));
    Pixel pixels[tile][width];
    if (!map.pData || map.RowPitch < sizeof(pixels[0])) {
        ctx->Unmap(staging.Get(), 0);
        std::fputs("Invalid RGBA8 staging map\n", stderr);
        return 1;
    }
    for (UINT y = 0; y < tile; ++y)
        std::memcpy(pixels[y], static_cast<const BYTE *>(map.pData) + y * map.RowPitch,
                    sizeof(pixels[y]));
    ctx->Unmap(staging.Get(), 0);
    CHECK(device->GetDeviceRemovedReason());

    bool pass = true;
    UINT left = 0;
    for (const Case &test : cases) {
        UINT matches = 0;
        for (const auto &row : pixels)
            for (UINT x = left; x < left + tile; ++x)
                if (!std::memcmp(&row[x], &colors[test.mip], sizeof(Pixel)))
                    ++matches;
        const BYTE *actual = pixels[tile / 2][left + tile / 2].rgba;
        std::printf("%s shader=SampleGrad gradient=%g min=%g max=%g bias=%+g mip=%u "
                    "center=%02x%02x%02x%02x matches=%u/%u\n",
                    test.name, test.gradient, test.min_lod, test.max_lod, test.bias, test.mip,
                    actual[0], actual[1], actual[2], actual[3], matches, tile * tile);
        pass = pass && matches == tile * tile;
        left += tile;
    }

    std::FILE *image = std::fopen("sampler-lod.ppm", "wb");
    if (!image) {
        std::perror("sampler-lod.ppm");
        return 1;
    }
    std::fprintf(image, "P6\n%u %u\n255\n", width, tile);
    for (const auto &row : pixels)
        for (const auto &pixel : row)
            std::fwrite(pixel.rgba, 1, 3, image);
    const bool write_ok = !std::ferror(image);
    return std::fclose(image) == 0 && write_ok && pass ? 0 : 1;
}
