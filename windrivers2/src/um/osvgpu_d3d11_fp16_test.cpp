// SPDX-License-Identifier: MIT
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include "osvgpu_test_adapter.hpp"

using Microsoft::WRL::ComPtr;

struct Pixel {
    uint16_t channel[4];
};
static_assert(sizeof(Pixel) == 8);
static constexpr UINT width = 19, height = 11;
using Image = Pixel[height][width];
static constexpr DXGI_FORMAT format = DXGI_FORMAT_R16G16B16A16_FLOAT;
static constexpr Pixel clear_pixel = {{0xc000, 0x3800, 0x4400, 0x3400}};
static constexpr Pixel draw_pixel = {{0x4200, 0xbc00, 0x3a00, 0x3000}};
static constexpr Pixel blend_pixel = {{0x4600, 0xc000, 0x3e00, 0x3400}};

static bool check(const char *step, HRESULT hr)
{
    printf("%s=0x%08lx\n", step, static_cast<unsigned long>(hr));
    return SUCCEEDED(hr);
}
#define CHECK(call) do { if (!check(#call, (call))) return 1; } while (0)

static void fill(Image &image, Pixel value)
{
    for (auto &row : image)
        for (auto &pixel : row)
            pixel = value;
}

static bool readback(ID3D11DeviceContext *ctx, ID3D11Texture2D *src,
    ID3D11Texture2D *staging, const Image &expected, const char *label)
{
    printf("Readback=%s\n", label);
    ctx->CopyResource(staging, src);
    D3D11_MAPPED_SUBRESOURCE map = {};
    if (!check("Map", ctx->Map(staging, 0, D3D11_MAP_READ, 0, &map)))
        return false;
    bool ok = map.pData && map.RowPitch >= sizeof(expected[0]);
    if (!ok) printf("Invalid mapping, RowPitch=%u\n", map.RowPitch);
    for (UINT y = 0; ok && y < height; ++y) {
        const auto *row = static_cast<const BYTE *>(map.pData) + y * map.RowPitch;
        for (UINT x = 0; x < width; ++x) {
            Pixel actual;
            memcpy(&actual, row + x * sizeof(actual), sizeof(actual));
            const Pixel &want = expected[y][x];
            if (memcmp(&actual, &want, sizeof(actual))) {
                printf("Mismatch (%u,%u): %04x %04x %04x %04x expected %04x %04x %04x %04x\n",
                    x, y, actual.channel[0], actual.channel[1], actual.channel[2], actual.channel[3],
                    want.channel[0], want.channel[1], want.channel[2], want.channel[3]);
                ok = false;
                break;
            }
        }
    }
    ctx->Unmap(staging, 0);
    if (ok) printf("Exact match for all %u texels\n", width * height);
    return ok;
}

static int run(bool warp)
{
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
            if (SUCCEEDED(adapter->GetDesc(&desc)) && desc.VendorId == 0x10de &&
                desc.DeviceId == 0x26b1) break;
            adapter.Reset();
        }
    }
    if (!adapter) {
        fprintf(stderr, "Requested adapter missing\n");
        return 1;
    }
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_1;
    CHECK(D3D11CreateDevice(warp ? nullptr : adapter.Get(),
        warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        0, &level, 1, D3D11_SDK_VERSION, &device, nullptr, &ctx));
    if (!osvgpu_test_adapter_identity(device.Get(), adapter.Get())) return 1;
    if (!warp && !GetModuleHandleW(L"osvgpu-wddm-umd.dll")) {
        fprintf(stderr, "OSVGPU UMD was not loaded by the hardware device\n");
        return 1;
    }

    UINT support = 0, quality = 0;
    CHECK(device->CheckFormatSupport(format, &support));
    CHECK(device->CheckMultisampleQualityLevels(format, 1, &quality));
    constexpr UINT required = D3D11_FORMAT_SUPPORT_TEXTURE2D |
        D3D11_FORMAT_SUPPORT_SHADER_SAMPLE | D3D11_FORMAT_SUPPORT_RENDER_TARGET |
        D3D11_FORMAT_SUPPORT_BLENDABLE;
    printf("Support=0x%08x Required=0x%08x SingleSampleQuality=%u\n", support, required, quality);
    if ((support & required) != required || quality != 1) return 1;

    // Odd dimensions cross 16-byte sectors and 64x8-byte GOBs. The upload
    // has padding, and each texel differs in both horizontal and vertical directions.
    Pixel upload[height][width + 3] = {};
    Image initialized;
    for (UINT y = 0; y < height; ++y)
        for (UINT x = 0; x < width; ++x)
            upload[y][x] = initialized[y][x] = {{
                static_cast<uint16_t>(0xc000 + x), static_cast<uint16_t>(0x4100 + y),
                static_cast<uint16_t>(0x3400 + x + y), 0x3a00}};
    const D3D11_SUBRESOURCE_DATA data = {upload, sizeof(upload[0]), 0};

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = format;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> source, target, immutable, linear_source, staging;
    CHECK(device->CreateTexture2D(&desc, &data, &source));
    CHECK(device->CreateTexture2D(&desc, nullptr, &target));
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    CHECK(device->CreateTexture2D(&desc, nullptr, &linear_source));
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    CHECK(device->CreateTexture2D(&desc, &data, &immutable));
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(device->CreateTexture2D(&desc, nullptr, &staging));

    ComPtr<ID3D11RenderTargetView> source_rtv, target_rtv;
    ComPtr<ID3D11ShaderResourceView> tiled_srv, linear_srv;
    CHECK(device->CreateRenderTargetView(source.Get(), nullptr, &source_rtv));
    CHECK(device->CreateRenderTargetView(target.Get(), nullptr, &target_rtv));
    CHECK(device->CreateShaderResourceView(source.Get(), nullptr, &tiled_srv));
    CHECK(device->CreateShaderResourceView(linear_source.Get(), nullptr, &linear_srv));

    bool ok = readback(ctx.Get(), source.Get(), staging.Get(), initialized, "tiled initial upload");
    ok &= readback(ctx.Get(), immutable.Get(), staging.Get(), initialized, "immutable initial upload");

    const float clear[] = {-2.0f, 0.5f, 4.0f, 0.25f};
    Image expected;
    fill(expected, clear_pixel);
    ctx->ClearRenderTargetView(source_rtv.Get(), clear);
    ok &= readback(ctx.Get(), source.Get(), staging.Get(), expected, "clear");

    const D3D11_BOX box = {1, 2, 0, 16, 10, 1};
    ctx->CopySubresourceRegion(source.Get(), 0, 3, 1, 0, immutable.Get(), 0, &box);
    for (UINT y = box.top; y < box.bottom; ++y)
        for (UINT x = box.left; x < box.right; ++x)
            expected[y - box.top + 1][x - box.left + 3] = initialized[y][x];
    ok &= readback(ctx.Get(), source.Get(), staging.Get(), expected, "offset region copy");
    ctx->UpdateSubresource(source.Get(), 0, nullptr, upload, sizeof(upload[0]), 0);
    ok &= readback(ctx.Get(), source.Get(), staging.Get(), initialized, "tiled update");
    ctx->UpdateSubresource(linear_source.Get(), 0, nullptr, upload, sizeof(upload[0]), 0);
    ok &= readback(ctx.Get(), linear_source.Get(), staging.Get(), initialized, "linear update");

    const char shader[] =
        "float4 vs(float4 p : POSITION) : SV_Position { return p; }"
        "float4 solid() : SV_Target { return float4(3,-1,0.75,0.125); }"
        "Texture2D tex : register(t0); SamplerState samp : register(s0);"
        "float4 sample_tex(float4 p : SV_Position) : SV_Target {"
        " return tex.Sample(samp, p.xy * float2(1.0/19.0,1.0/11.0)); }";
    ComPtr<ID3DBlob> vc, pc, tc;
    CHECK(D3DCompile(shader, sizeof(shader)-1, nullptr, nullptr, nullptr, "vs", "vs_4_0", 0, 0, &vc, nullptr));
    CHECK(D3DCompile(shader, sizeof(shader)-1, nullptr, nullptr, nullptr, "solid", "ps_4_0", 0, 0, &pc, nullptr));
    CHECK(D3DCompile(shader, sizeof(shader)-1, nullptr, nullptr, nullptr, "sample_tex", "ps_4_0", 0, 0, &tc, nullptr));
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
    const D3D11_SUBRESOURCE_DATA vertex_data = {vertices, 0, 0};
    ComPtr<ID3D11Buffer> vb;
    CHECK(device->CreateBuffer(&bd, &vertex_data, &vb));
    const UINT stride = sizeof(vertices[0]), offset = 0;
    ctx->IASetVertexBuffers(0, 1, vb.GetAddressOf(), &stride, &offset);
    ctx->IASetInputLayout(input.Get());
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const D3D11_VIEWPORT viewport = {0, 0, width, height, 0, 1};
    ctx->RSSetViewports(1, &viewport);
    ctx->VSSetShader(vs.Get(), nullptr, 0);
    ctx->PSSetShader(solid.Get(), nullptr, 0);
    ctx->OMSetRenderTargets(1, target_rtv.GetAddressOf(), nullptr);
    ctx->ClearRenderTargetView(target_rtv.Get(), clear);
    ctx->Draw(3, 0);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    fill(expected, draw_pixel);
    ok &= readback(ctx.Get(), target.Get(), staging.Get(), expected, "draw");

    D3D11_BLEND_DESC blend_desc = {};
    auto &rt = blend_desc.RenderTarget[0];
    rt.BlendEnable = TRUE;
    rt.SrcBlend = rt.DestBlend = rt.SrcBlendAlpha = rt.DestBlendAlpha = D3D11_BLEND_ONE;
    rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ComPtr<ID3D11BlendState> blend;
    CHECK(device->CreateBlendState(&blend_desc, &blend));
    ctx->OMSetBlendState(blend.Get(), nullptr, UINT_MAX);
    ctx->OMSetRenderTargets(1, target_rtv.GetAddressOf(), nullptr);
    ctx->Draw(3, 0);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    ctx->OMSetBlendState(nullptr, nullptr, UINT_MAX);
    fill(expected, blend_pixel);
    ok &= readback(ctx.Get(), target.Get(), staging.Get(), expected, "additive blend");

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
    ID3D11ShaderResourceView *views[] = {tiled_srv.Get(), linear_srv.Get()};
    const char *labels[] = {"tiled sample", "linear sample"};
    for (UINT i = 0; i < 2; ++i) {
        ctx->PSSetShaderResources(0, 1, &views[i]);
        ctx->OMSetRenderTargets(1, target_rtv.GetAddressOf(), nullptr);
        ctx->ClearRenderTargetView(target_rtv.Get(), clear);
        ctx->Draw(3, 0);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        ok &= readback(ctx.Get(), target.Get(), staging.Get(), initialized, labels[i]);
    }
    CHECK(device->GetDeviceRemovedReason());
    return ok ? 0 : 1;
}

static DWORD WINAPI worker(void *argument)
{
    return run(*static_cast<const bool *>(argument));
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 2 || argc > 3 || (strcmp(argv[1], "hardware") && strcmp(argv[1], "warp"))) {
        fprintf(stderr, "Usage: osvgpu-d3d11-fp16-test <hardware|warp> [timeout-seconds]\n");
        return 2;
    }
    unsigned long seconds = 15;
    if (argc == 3) {
        char *end = nullptr;
        seconds = strtoul(argv[2], &end, 10);
        if (*end != '\0' || seconds < 1 || seconds > 120) {
            fprintf(stderr, "Timeout must be between 1 and 120 seconds\n");
            return 2;
        }
    }
    bool warp = !strcmp(argv[1], "warp");
    printf("Backend=%s TimeoutSeconds=%lu\n", argv[1], seconds);
    HANDLE thread = CreateThread(nullptr, 0, worker, &warp, 0, nullptr);
    if (!thread) return 2;
    if (WaitForSingleObject(thread, seconds * 1000) != WAIT_OBJECT_0) {
        fprintf(stderr, "FP16 probe timed out or the watchdog wait failed\n");
        TerminateProcess(GetCurrentProcess(), 3);
        return 3;
    }
    DWORD result = 2;
    GetExitCodeThread(thread, &result);
    CloseHandle(thread);
    return result;
}
