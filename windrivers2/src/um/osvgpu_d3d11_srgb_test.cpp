#include <windows.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cmath>
#include <cstring>
#include <cstdint>
#include "osvgpu_test_adapter.hpp"

using Microsoft::WRL::ComPtr;

static bool check(const char *step, HRESULT hr)
{
    printf("%s=0x%08lx\n", step, static_cast<unsigned long>(hr));
    return SUCCEEDED(hr);
}

#define CHECK(call) do { if (!check(#call, (call))) return 1; } while (0)

static bool read_pixel(ID3D11DeviceContext *ctx, ID3D11Texture2D *source,
    ID3D11Texture2D *staging, const char *label, bool bgra, const int expected[4], const uint32_t *packed = nullptr)
{
    ctx->CopyResource(staging, source);
    D3D11_MAPPED_SUBRESOURCE map = {};
    if (!check("Map", ctx->Map(staging, 0, D3D11_MAP_READ, 0, &map)))
        return false;
    const auto *p = static_cast<const unsigned char *>(map.pData) + 8 * map.RowPitch + 32;
    if (packed) {
        bool matches = true;
        uint32_t center = 0;
        for (UINT y = 0; y < 16; ++y) {
            for (UINT x = 0; x < 16; ++x) {
                uint32_t value;
                memcpy(&value, static_cast<const unsigned char *>(map.pData) +
                    y * map.RowPitch + x * sizeof(value), sizeof(value));
                matches &= value == *packed;
                if (x == 8 && y == 8) center = value;
            }
        }
        ctx->Unmap(staging, 0);
        printf("%s center=0x%08x expected=0x%08x all_pixels_match=%d\n",
            label, center, *packed, matches);
        return matches;
    }
    const int rgba[] = {p[bgra ? 2 : 0], p[1], p[bgra ? 0 : 2], p[3]};
    ctx->Unmap(staging, 0);
    bool matches = true;
    for (unsigned i = 0; i < 4; ++i)
        matches &= std::abs(rgba[i] - expected[i]) <= 1;
    printf("%s RGBA=%d,%d,%d,%d expected=%d,%d,%d,%d match=%d\n", label,
        rgba[0], rgba[1], rgba[2], rgba[3],
        expected[0], expected[1], expected[2], expected[3], matches);
    return matches;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc != 4 || (strcmp(argv[1], "hardware") && strcmp(argv[1], "warp")) ||
        (strcmp(argv[2], "rgba8") && strcmp(argv[2], "bgra8") && strcmp(argv[2], "rgb10a2")) ||
        (strcmp(argv[3], "typed") && strcmp(argv[3], "typeless")))
        return 2;
    const bool warp = !strcmp(argv[1], "warp");
    const bool bgra = !strcmp(argv[2], "bgra8");
    const bool typeless = !strcmp(argv[3], "typeless");
    const bool rgb10 = !strcmp(argv[2], "rgb10a2");
    if (rgb10 && typeless) return 2;
    printf("Backend=%s Family=%s Resource=%s\n", argv[1], argv[2], argv[3]);

    ComPtr<IDXGIFactory1> factory;
    CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter> adapter;
    if (warp) {
        ComPtr<IDXGIFactory4> factory4;
        CHECK(factory.As(&factory4));
        CHECK(factory4->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
    } else {
        for (UINT index = 0; factory->EnumAdapters(index, &adapter) == S_OK; ++index) {
            DXGI_ADAPTER_DESC desc = {};
            if (SUCCEEDED(adapter->GetDesc(&desc)) &&
                desc.VendorId == 0x10de && desc.DeviceId == 0x26b1) break;
            adapter.Reset();
        }
    }
    if (!adapter) return 1;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_1;
    CHECK(D3D11CreateDevice(warp ? nullptr : adapter.Get(),
        warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level, 1, D3D11_SDK_VERSION,
        &device, nullptr, &ctx));
    if (!osvgpu_test_adapter_identity(device.Get(), adapter.Get())) return 1;

    const DXGI_FORMAT unorm = rgb10 ? DXGI_FORMAT_R10G10B10A2_UNORM :
        bgra ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
    const DXGI_FORMAT view_format = rgb10 ? unorm :
        bgra ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    const DXGI_FORMAT raw = bgra ? DXGI_FORMAT_B8G8R8A8_TYPELESS : DXGI_FORMAT_R8G8B8A8_TYPELESS;
    if (rgb10) {
        UINT support, quality;
        CHECK(device->CheckFormatSupport(unorm, &support));
        CHECK(device->CheckMultisampleQualityLevels(unorm, 1, &quality));
        printf("FormatSupport=0x%08x SingleSampleQualityLevels=%u\n", support, quality);
        const UINT required = D3D11_FORMAT_SUPPORT_TEXTURE2D |
            D3D11_FORMAT_SUPPORT_RENDER_TARGET | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE;
        if ((support & required) != required || !quality) return 1;
    }
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = desc.Height = 16;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = typeless ? raw : view_format;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> source, target, staging;
    CHECK(device->CreateTexture2D(&desc, nullptr, &source));
    desc.Format = unorm;
    CHECK(device->CreateTexture2D(&desc, nullptr, &target));
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(device->CreateTexture2D(&desc, nullptr, &staging));

    D3D11_RENDER_TARGET_VIEW_DESC rv = {};
    rv.Format = view_format;
    rv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11RenderTargetView> encoded, linear;
    CHECK(device->CreateRenderTargetView(source.Get(), &rv, &encoded));
    CHECK(device->CreateRenderTargetView(target.Get(), nullptr, &linear));
    D3D11_SHADER_RESOURCE_VIEW_DESC sv = {};
    sv.Format = view_format;
    sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sv.Texture2D.MipLevels = 1;
    ComPtr<ID3D11ShaderResourceView> decoded, raw_view;
    CHECK(device->CreateShaderResourceView(source.Get(), &sv, &decoded));
    if (typeless) {
        sv.Format = unorm;
        CHECK(device->CreateShaderResourceView(source.Get(), &sv, &raw_view));
    }

    const float color[] = {0.25f, rgb10 ? 0.125f : 0.5f, 0.75f, 0.375f};
    const uint32_t clear_word = (1u << 30) | (767u << 20) | (128u << 10) | 256u;
    const uint32_t draw_word = (2u << 30) | (256u << 20) | (767u << 10) | 128u;
    const uint32_t sampled_word = (2u << 30) | (128u << 20) | (767u << 10) | 256u;
    const int encoded_bytes[] = {137, 188, 225, 96};
    const int linear_bytes[] = {64, 128, 191, 96};
    ctx->ClearRenderTargetView(encoded.Get(), color);
    bool ok = read_pixel(ctx.Get(), source.Get(), staging.Get(),
        rgb10 ? "RGB10A2 clear and copy" : "sRGB clear and raw copy",
        bgra, encoded_bytes, rgb10 ? &clear_word : nullptr);

    const char shader[] =
        "float4 vs(float4 p : POSITION) : SV_Position { return p; }"
        "float4 solid() : SV_Target { return float4(0.25,0.5,0.75,0.375); }"
        "Texture2D tex : register(t0); SamplerState samp : register(s0);"
        "float4 sample_tex() : SV_Target { return tex.Sample(samp, float2(0.5,0.5)); }"
        "float4 solid10() : SV_Target { return float4(0.125,0.75,0.25,0.625); }"
        "float4 sample10() : SV_Target { return tex.Sample(samp, float2(0.5,0.5)).bgra; }";
    ComPtr<ID3DBlob> vc, pc, tc;
    CHECK(D3DCompile(shader, sizeof(shader)-1, nullptr, nullptr, nullptr, "vs", "vs_4_0", 0, 0, &vc, nullptr));
    CHECK(D3DCompile(shader, sizeof(shader)-1, nullptr, nullptr, nullptr, rgb10 ? "solid10" : "solid", "ps_4_0", 0, 0, &pc, nullptr));
    CHECK(D3DCompile(shader, sizeof(shader)-1, nullptr, nullptr, nullptr, rgb10 ? "sample10" : "sample_tex", "ps_4_0", 0, 0, &tc, nullptr));
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> solid, sample;
    CHECK(device->CreateVertexShader(vc->GetBufferPointer(), vc->GetBufferSize(), nullptr, &vs));
    CHECK(device->CreatePixelShader(pc->GetBufferPointer(), pc->GetBufferSize(), nullptr, &solid));
    CHECK(device->CreatePixelShader(tc->GetBufferPointer(), tc->GetBufferSize(), nullptr, &sample));
    const D3D11_INPUT_ELEMENT_DESC pos = {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT,
        0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0};
    ComPtr<ID3D11InputLayout> input;
    CHECK(device->CreateInputLayout(&pos, 1, vc->GetBufferPointer(), vc->GetBufferSize(), &input));
    const float vertices[][4] = {{-1,1,0,1}, {3,1,0,1}, {-1,-3,0,1}};
    const D3D11_BUFFER_DESC bd = {sizeof(vertices), D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
    const D3D11_SUBRESOURCE_DATA data = {vertices, 0, 0};
    ComPtr<ID3D11Buffer> vb;
    CHECK(device->CreateBuffer(&bd, &data, &vb));
    const UINT stride = sizeof(vertices[0]), offset = 0;
    ctx->IASetVertexBuffers(0, 1, vb.GetAddressOf(), &stride, &offset);
    ctx->IASetInputLayout(input.Get());
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const D3D11_VIEWPORT viewport = {0,0,16,16,0,1};
    ctx->RSSetViewports(1, &viewport);
    ctx->VSSetShader(vs.Get(), nullptr, 0);
    ctx->PSSetShader(solid.Get(), nullptr, 0);
    ctx->OMSetRenderTargets(1, encoded.GetAddressOf(), nullptr);
    const float zero[4] = {};
    ctx->ClearRenderTargetView(encoded.Get(), zero);
    ctx->Draw(3, 0);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    ok &= read_pixel(ctx.Get(), source.Get(), staging.Get(),
        rgb10 ? "RGB10A2 draw and copy" : "sRGB draw and raw copy",
        bgra, encoded_bytes, rgb10 ? &draw_word : nullptr);

    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MaxAnisotropy = 1;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    ComPtr<ID3D11SamplerState> sampler;
    CHECK(device->CreateSamplerState(&sd, &sampler));
    ctx->PSSetSamplers(0, 1, sampler.GetAddressOf());
    ctx->PSSetShader(sample.Get(), nullptr, 0);
    ctx->PSSetShaderResources(0, 1, decoded.GetAddressOf());
    ctx->OMSetRenderTargets(1, linear.GetAddressOf(), nullptr);
    ctx->ClearRenderTargetView(linear.Get(), zero);
    ctx->Draw(3, 0);
    ok &= read_pixel(ctx.Get(), target.Get(), staging.Get(),
        rgb10 ? "RGB10A2 sample from render target" : "sRGB sample to UNORM",
        bgra, linear_bytes, rgb10 ? &sampled_word : nullptr);
    if (rgb10) {
        uint32_t pixels[16][16];
        for (auto &row : pixels)
            for (auto &pixel : row)
                pixel = draw_word;
        D3D11_SUBRESOURCE_DATA initial = {pixels, sizeof(pixels[0]), 0};
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.CPUAccessFlags = 0;
        ComPtr<ID3D11Texture2D> uploaded;
        ComPtr<ID3D11ShaderResourceView> uploaded_view;
        CHECK(device->CreateTexture2D(&desc, &initial, &uploaded));
        CHECK(device->CreateShaderResourceView(uploaded.Get(), &sv, &uploaded_view));
        ctx->PSSetShaderResources(0, 1, uploaded_view.GetAddressOf());
        ctx->ClearRenderTargetView(linear.Get(), zero);
        ctx->Draw(3, 0);
        ok &= read_pixel(ctx.Get(), target.Get(), staging.Get(),
            "RGB10A2 sample from immutable upload", bgra, linear_bytes, &sampled_word);
    }
    if (typeless) {
        ctx->PSSetShaderResources(0, 1, raw_view.GetAddressOf());
        ctx->Draw(3, 0);
        ok &= read_pixel(ctx.Get(), target.Get(), staging.Get(), "UNORM alias sample", bgra, encoded_bytes);
    }
    CHECK(device->GetDeviceRemovedReason());
    return ok ? 0 : 1;
}
