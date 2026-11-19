// SPDX-License-Identifier: MIT
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <string.h>
#include "osvgpu_test_adapter.hpp"
#include "osvgpu_rgba8_4x_shader.h"

using Microsoft::WRL::ComPtr;

static constexpr UINT width = 9, height = 5;
static constexpr DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;

static bool check(const char *step, HRESULT hr)
{
    printf("%s=0x%08lx\n", step, static_cast<unsigned long>(hr));
    return SUCCEEDED(hr);
}
#define CHECK(call) do { if (!check(#call, (call))) return 1; } while (0)

static bool resolve_and_check(ID3D11Device *device, ID3D11DeviceContext *ctx,
    ID3D11Texture2D *source, ID3D11Texture2D *resolved, ID3D11Texture2D *staging,
    bool drawn)
{
    ctx->ResolveSubresource(resolved, 0, source, 0, format);
    ctx->CopyResource(staging, resolved);
    D3D11_MAPPED_SUBRESOURCE map = {};
    if (!check("Resolve readback Map", ctx->Map(staging, 0, D3D11_MAP_READ, 0, &map)))
        return false;
    bool ok = map.pData && map.RowPitch >= width * 4;
    for (UINT y = 0; ok && y < height; ++y) {
        const auto *row = static_cast<const BYTE *>(map.pData) + y * map.RowPitch;
        for (UINT x = 0; x < width; ++x) {
            const BYTE *pixel = row + x * 4;
            const bool red_blue = drawn && x < width / 2 ?
                pixel[0] == 255 && pixel[2] == 0 :
                drawn && x == width / 2 ?
                    (pixel[0] == 127 || pixel[0] == 128) &&
                    (pixel[2] == 127 || pixel[2] == 128) :
                    pixel[0] == 0 && pixel[2] == 255;
            if (!red_blue || pixel[1] != 0 || pixel[3] != 255) {
                printf("Mismatch (%u,%u) RGBA=%u,%u,%u,%u\n",
                    x, y, pixel[0], pixel[1], pixel[2], pixel[3]);
                ok = false;
                break;
            }
        }
    }
    ctx->Unmap(staging, 0);
    const bool healthy = check("GetDeviceRemovedReason", device->GetDeviceRemovedReason());
    printf("%s checked %u pixels, match=%u\n", drawn ? "Edge coverage resolve" :
        "Clear resolve", width * height, ok);
    return ok && healthy;
}

static bool report_module(const wchar_t *name)
{
    wchar_t path[4096];
    const HMODULE module = GetModuleHandleW(name);
    const DWORD length = module ? GetModuleFileNameW(module, path, ARRAYSIZE(path)) : 0;
    if (!length || length >= ARRAYSIZE(path)) {
        fprintf(stderr, "Missing loaded module %ls\n", name);
        return false;
    }
    printf("%ls=%ls\n", name, path);
    return true;
}

static int run(bool warp, bool qualify)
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
    const D3D_FEATURE_LEVEL requested = D3D_FEATURE_LEVEL_10_1;
    D3D_FEATURE_LEVEL actual = {};
    CHECK(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
        &requested, 1, D3D11_SDK_VERSION, &device, &actual, &ctx));
    if (!osvgpu_test_adapter_identity(device.Get(), adapter.Get()) || actual != requested)
        return 1;
    if (qualify && !report_module(L"osvgpu-wddm-umd.dll"))
        return 1;
    UINT support = 0, levels = 0;
    CHECK(device->CheckFormatSupport(format, &support));
    CHECK(device->CheckMultisampleQualityLevels(format, 4, &levels));
    printf("RGBA8 support=0x%x 4x levels=%u\n", support, levels);
    const UINT required = D3D11_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET |
        D3D11_FORMAT_SUPPORT_MULTISAMPLE_RESOLVE;
    if (!levels || (support & required) != required) {
        puts("4x unavailable. No clear, draw or resolve submitted.");
        return 2;
    }

    if (!warp && !qualify) {
        fputs("Unexpected public 4x capability in the NVIDIA control.\n", stderr);
        return 1;
    }

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 4;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> source, resolved, staging;
    ComPtr<ID3D11RenderTargetView> rtv;
    CHECK(device->CreateTexture2D(&desc, nullptr, &source));
    CHECK(device->CreateRenderTargetView(source.Get(), nullptr, &rtv));
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    CHECK(device->CreateTexture2D(&desc, nullptr, &resolved));
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(device->CreateTexture2D(&desc, nullptr, &staging));

    const float blue[] = {0, 0, 1, 1};
    ctx->ClearRenderTargetView(rtv.Get(), blue);
    if (!resolve_and_check(device.Get(), ctx.Get(), source.Get(), resolved.Get(),
            staging.Get(), false))
        return 1;

    ComPtr<ID3DBlob> vs_code, ps_code;
    CHECK(D3DCompile(osvgpu_rgba8_4x_shader, sizeof(osvgpu_rgba8_4x_shader) - 1, nullptr, nullptr, nullptr,
        "vs", "vs_4_0", 0, 0, &vs_code, nullptr));
    CHECK(D3DCompile(osvgpu_rgba8_4x_shader, sizeof(osvgpu_rgba8_4x_shader) - 1, nullptr, nullptr, nullptr,
        "ps", "ps_4_0", 0, 0, &ps_code, nullptr));
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    CHECK(device->CreateVertexShader(vs_code->GetBufferPointer(),
        vs_code->GetBufferSize(), nullptr, &vs));
    CHECK(device->CreatePixelShader(ps_code->GetBufferPointer(),
        ps_code->GetBufferSize(), nullptr, &ps));
    if (qualify && !report_module(L"osvgpu-shader-compiler.dll"))
        return 1;
    D3D11_RASTERIZER_DESC raster = {};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    raster.MultisampleEnable = TRUE;
    ComPtr<ID3D11RasterizerState> rs;
    CHECK(device->CreateRasterizerState(&raster, &rs));
    D3D11_VIEWPORT vp = {0, 0, float(width), float(height), 0, 1};
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(rs.Get());
    ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
    ctx->OMSetBlendState(nullptr, nullptr, UINT_MAX);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs.Get(), nullptr, 0);
    ctx->PSSetShader(ps.Get(), nullptr, 0);
    ctx->Draw(3, 0);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    return resolve_and_check(device.Get(), ctx.Get(), source.Get(), resolved.Get(),
        staging.Get(), true) ? 0 : 1;
}

int main(int argc, char **argv)
{
    if (argc != 2 || (strcmp(argv[1], "--warp") && strcmp(argv[1], "--nvidia") &&
        strcmp(argv[1], "--qualify-nvidia"))) {
        fprintf(stderr, "Usage: %s --warp|--nvidia|--qualify-nvidia\n", argv[0]);
        return 1;
    }
    setvbuf(stdout, nullptr, _IONBF, 0);
    const bool qualify = !strcmp(argv[1], "--qualify-nvidia");
    if (!check("Set process qualification opt-in", SetEnvironmentVariableW(
            L"OSVGPU_RGBA8_4X_QUALIFY", qualify ? L"1" : L"0") ?
                S_OK : HRESULT_FROM_WIN32(GetLastError())))
        return 1;
    return run(!strcmp(argv[1], "--warp"), qualify);
}
