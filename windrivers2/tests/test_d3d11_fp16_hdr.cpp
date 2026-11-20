// SPDX-License-Identifier: MIT
// Minimal offscreen adaptation of the DirectX SDK HDRToneMappingCS11
// pixel path. Two flat-lit panels replace the scene, with fixed exposure,
// a per-channel Reinhard shoulder, and no luminance reduction or bloom.
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "../src/um/osvgpu_test_adapter.hpp"

using Microsoft::WRL::ComPtr;

static constexpr UINT width = 18, height = 11;
static constexpr DXGI_FORMAT hdr_format = DXGI_FORMAT_R16G16B16A16_FLOAT;
using HalfPixel = uint16_t[4];
using BgraPixel = uint8_t[4];

static bool check(const char *step, HRESULT hr)
{
    printf("%s=0x%08lx\n", step, static_cast<unsigned long>(hr));
    return SUCCEEDED(hr);
}
#define CHECK(call) do { if (!check(#call, (call))) return 1; } while (0)

template<typename Pixel>
static bool readback(ID3D11Device *device, ID3D11DeviceContext *ctx,
    ID3D11Texture2D *source, const Pixel (&expected)[2], const char *label)
{
    D3D11_TEXTURE2D_DESC desc = {};
    source->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (!check("Create staging", device->CreateTexture2D(&desc, nullptr, &staging))) return false;
    ctx->CopyResource(staging.Get(), source);
    D3D11_MAPPED_SUBRESOURCE map = {};
    if (!check("Map staging", ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) return false;
    bool ok = map.pData && map.RowPitch >= width * sizeof(Pixel);
    if (!ok) printf("%s invalid mapping, RowPitch=%u\n", label, map.RowPitch);
    for (UINT y = 0; ok && y < height; ++y) {
        const auto *row = static_cast<const uint8_t *>(map.pData) + y * map.RowPitch;
        for (UINT x = 0; x < width; ++x) {
            const Pixel &want = expected[x >= width / 2];
            Pixel got;
            memcpy(&got, row + x * sizeof(got), sizeof(got));
            if (memcmp(got, want, sizeof(got))) {
                printf("%s (%u,%u) got %x %x %x %x, expected %x %x %x %x\n",
                    label, x, y, got[0], got[1], got[2], got[3],
                    want[0], want[1], want[2], want[3]);
                ok = false;
                break;
            }
        }
    }
    ctx->Unmap(staging.Get(), 0);
    if (ok) printf("%s exact match for %u pixels\n", label, width * height);
    return ok;
}

struct Vertex {
    float position[4];
    HalfPixel color;
};
static_assert(sizeof(Vertex) == 24);

static constexpr char shader[] = R"(
struct SceneVertex {
    float4 position : SV_Position;
    float4 color : COLOR0;
};
SceneVertex scene_vs(float4 position : POSITION, float4 color : COLOR0) {
    SceneVertex result;
    result.position = position;
    result.color = color;
    return result;
}
float4 scene_ps(SceneVertex input) : SV_Target { return input.color; }
float4 tone_vs(float4 position : POSITION) : SV_Position { return position; }
Texture2D<float4> scene : register(t0);
SamplerState point_sampler : register(s0);
float4 tone_ps(float4 position : SV_Position) : SV_Target {
    float3 rgb = max(scene.Sample(point_sampler, position.xy / float2(18, 11)).rgb, 0.0);
    return float4(rgb / (1.0 + rgb), 1.0);
}
)";

static HRESULT compile(const char *entry, const char *profile, ID3DBlob **output)
{
    ComPtr<ID3DBlob> errors;
    const HRESULT hr = D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr,
        entry, profile, 0, 0, output, &errors);
    if (errors)
        fwrite(errors->GetBufferPointer(), 1, errors->GetBufferSize(), stderr);
    return hr;
}

static int run(const char *mode)
{
    const bool hardware = !strcmp(mode, "hardware");
    const bool warp = !strcmp(mode, "warp");
    if (!hardware && !warp &&
        !GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version")) {
        fprintf(stderr, "wine-software requires Wine with a software renderer\n");
        return 2;
    }
    ComPtr<IDXGIAdapter> adapter;
    if (hardware) {
        ComPtr<IDXGIFactory1> factory;
        CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
        for (UINT index = 0; factory->EnumAdapters(index, &adapter) == S_OK; ++index) {
            DXGI_ADAPTER_DESC desc = {};
            if (SUCCEEDED(adapter->GetDesc(&desc)) && desc.VendorId == 0x10de &&
                desc.DeviceId == 0x26b1) break;
            adapter.Reset();
        }
        if (!adapter) {
            fprintf(stderr, "Requested NVIDIA adapter missing\n");
            return 1;
        }
    }
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_1;
    CHECK(D3D11CreateDevice(adapter.Get(), hardware ? D3D_DRIVER_TYPE_UNKNOWN :
        warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &level, 1,
        D3D11_SDK_VERSION, &device, nullptr, &ctx));
    if (hardware) {
        if (!osvgpu_test_adapter_identity(device.Get(), adapter.Get())) return 1;
        if (!GetModuleHandleW(L"osvgpu-wddm-umd.dll")) {
            fprintf(stderr, "OSVGPU UMD is missing from the hardware process\n");
            return 1;
        }
    }

    UINT support = 0;
    CHECK(device->CheckFormatSupport(hdr_format, &support));
    constexpr UINT required = D3D11_FORMAT_SUPPORT_IA_VERTEX_BUFFER |
        D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_RENDER_TARGET |
        D3D11_FORMAT_SUPPORT_SHADER_SAMPLE;
    printf("FP16 FormatSupport=0x%08x Required=0x%08x\n", support, required);
    if ((support & required) != required) return 1;

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = hdr_format;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> hdr, output;
    CHECK(device->CreateTexture2D(&desc, nullptr, &hdr));
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    CHECK(device->CreateTexture2D(&desc, nullptr, &output));
    ComPtr<ID3D11RenderTargetView> hdr_rtv, output_rtv;
    CHECK(device->CreateRenderTargetView(hdr.Get(), nullptr, &hdr_rtv));
    CHECK(device->CreateRenderTargetView(output.Get(), nullptr, &output_rtv));
    ComPtr<ID3D11ShaderResourceView> hdr_srv;
    CHECK(device->CreateShaderResourceView(hdr.Get(), nullptr, &hdr_srv));

    ComPtr<ID3DBlob> scene_vs_code, scene_ps_code, tone_vs_code, tone_ps_code;
    CHECK(compile("scene_vs", "vs_4_0", &scene_vs_code));
    CHECK(compile("scene_ps", "ps_4_0", &scene_ps_code));
    CHECK(compile("tone_vs", "vs_4_0", &tone_vs_code));
    CHECK(compile("tone_ps", "ps_4_0", &tone_ps_code));
    ComPtr<ID3D11VertexShader> scene_vs, tone_vs;
    ComPtr<ID3D11PixelShader> scene_ps, tone_ps;
    CHECK(device->CreateVertexShader(scene_vs_code->GetBufferPointer(),
        scene_vs_code->GetBufferSize(), nullptr, &scene_vs));
    CHECK(device->CreatePixelShader(scene_ps_code->GetBufferPointer(),
        scene_ps_code->GetBufferSize(), nullptr, &scene_ps));
    CHECK(device->CreateVertexShader(tone_vs_code->GetBufferPointer(),
        tone_vs_code->GetBufferSize(), nullptr, &tone_vs));
    CHECK(device->CreatePixelShader(tone_ps_code->GetBufferPointer(),
        tone_ps_code->GetBufferSize(), nullptr, &tone_ps));

    const D3D11_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, hdr_format, 0, offsetof(Vertex, color), D3D11_INPUT_PER_VERTEX_DATA, 0}
    };
    ComPtr<ID3D11InputLayout> scene_layout, tone_layout;
    CHECK(device->CreateInputLayout(elements, 2, scene_vs_code->GetBufferPointer(),
        scene_vs_code->GetBufferSize(), &scene_layout));
    CHECK(device->CreateInputLayout(elements, 1, tone_vs_code->GetBufferPointer(),
        tone_vs_code->GetBufferSize(), &tone_layout));

    const Vertex vertices[] = {
        {{-1, 1, 0, 1}, {0xc000, 0x3800, 0x4400, 0x3400}},
        {{3, 1, 0, 1}, {0xc000, 0x3800, 0x4400, 0x3400}},
        {{-1, -3, 0, 1}, {0xc000, 0x3800, 0x4400, 0x3400}},
        {{-1, 1, 0, 1}, {0x4000, 0x4200, 0xbc00, 0x3000}},
        {{3, 1, 0, 1}, {0x4000, 0x4200, 0xbc00, 0x3000}},
        {{-1, -3, 0, 1}, {0x4000, 0x4200, 0xbc00, 0x3000}},
    };
    const D3D11_BUFFER_DESC vb_desc = {sizeof(vertices), D3D11_USAGE_IMMUTABLE,
        D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
    const D3D11_SUBRESOURCE_DATA initial = {vertices, 0, 0};
    ComPtr<ID3D11Buffer> vb;
    CHECK(device->CreateBuffer(&vb_desc, &initial, &vb));
    const UINT stride = sizeof(Vertex), offset = 0;
    ctx->IASetVertexBuffers(0, 1, vb.GetAddressOf(), &stride, &offset);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->IASetInputLayout(scene_layout.Get());
    ctx->VSSetShader(scene_vs.Get(), nullptr, 0);
    ctx->PSSetShader(scene_ps.Get(), nullptr, 0);
    ctx->OMSetRenderTargets(1, hdr_rtv.GetAddressOf(), nullptr);
    const float clear[] = {0, 0, 0, 0};
    ctx->ClearRenderTargetView(hdr_rtv.Get(), clear);
    for (UINT panel = 0; panel < 2; ++panel) {
        const D3D11_VIEWPORT vp = {static_cast<float>(panel * width / 2), 0, width / 2, height, 0, 1};
        ctx->RSSetViewports(1, &vp);
        ctx->Draw(3, panel * 3);
        CHECK(device->GetDeviceRemovedReason());
    }
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    // IEEE binary16 encodings of (-2, 1/2, 4, 1/4) and (2, 3, -1, 1/8).
    const HalfPixel hdr_expected[] = {{0xc000, 0x3800, 0x4400, 0x3400},
        {0x4000, 0x4200, 0xbc00, 0x3000}};
    if (!readback(device.Get(), ctx.Get(), hdr.Get(), hdr_expected, "HDR half-float")) return 1;

    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MaxAnisotropy = 1;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    ComPtr<ID3D11SamplerState> sampler;
    CHECK(device->CreateSamplerState(&sd, &sampler));
    const D3D11_VIEWPORT vp = {0, 0, width, height, 0, 1};
    ctx->RSSetViewports(1, &vp);
    ctx->IASetInputLayout(tone_layout.Get());
    ctx->VSSetShader(tone_vs.Get(), nullptr, 0);
    ctx->PSSetShader(tone_ps.Get(), nullptr, 0);
    ctx->PSSetShaderResources(0, 1, hdr_srv.GetAddressOf());
    ctx->PSSetSamplers(0, 1, sampler.GetAddressOf());
    ctx->OMSetRenderTargets(1, output_rtv.GetAddressOf(), nullptr);
    ctx->ClearRenderTargetView(output_rtv.Get(), clear);
    ctx->Draw(3, 0);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    CHECK(device->GetDeviceRemovedReason());
    // In BGRA order: round(255 * (4/5, 1/3, 0, 1)) and
    // round(255 * (0, 3/4, 2/3, 1)). Predicted without GPU readback.
    const BgraPixel output_expected[] = {{204, 85, 0, 255}, {0, 191, 170, 255}};
    if (!readback(device.Get(), ctx.Get(), output.Get(), output_expected, "Tone-mapped BGRA8")) return 1;
    CHECK(device->GetDeviceRemovedReason());
    return 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc != 2 || (strcmp(argv[1], "hardware") && strcmp(argv[1], "warp") &&
        strcmp(argv[1], "wine-software"))) {
        fprintf(stderr, "Usage: test_d3d11_fp16_hdr <hardware|warp|wine-software>\n");
        return 2;
    }
    printf("Backend=%s\n", argv[1]);
    return run(argv[1]);
}
