// SPDX-License-Identifier: MIT
#include <d3d11.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <cstring>
#include "../src/um/osvgpu_test_adapter.hpp"

using Microsoft::WRL::ComPtr;
#define CHECK(call) do { HRESULT hr = (call); if (FAILED(hr)) { \
    printf("%s failed 0x%08lx\n", #call, (unsigned long)hr); return 1; } } while (0)

int main(int argc, char **argv)
{
    if (argc != 2 && !(argc == 3 && !strcmp(argv[2], "--warp"))) return 2;
    const bool shared = !strcmp(argv[1], "shared");
    const bool region = !strcmp(argv[1], "region");
    const bool tiled = !strcmp(argv[1], "tiled");
    if (!tiled && !shared && !region && strcmp(argv[1], "whole")) return 2;
    if (!SetEnvironmentVariableW(L"OSVGPU_RGBA8_4X_QUALIFY", L"1")) return 2;
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> adapter;
    CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    if (argc == 3) {
        CHECK(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
    } else {
        for (UINT i = 0; factory->EnumAdapters(i, &adapter) == S_OK; ++i) {
            DXGI_ADAPTER_DESC desc = {};
            CHECK(adapter->GetDesc(&desc));
            if (desc.VendorId == 0x10de && desc.DeviceId == 0x26b1) break;
            adapter.Reset();
        }
    }
    if (!adapter) return 2;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    CHECK(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
        nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &ctx));
    if (!osvgpu_test_adapter_identity(device.Get(), adapter.Get())) return 2;

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = 17;
    desc.Height = 9;
    desc.ArraySize = desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 4;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> source, copy, resolved, staging;
    ComPtr<ID3D11RenderTargetView> view;
    CHECK(device->CreateTexture2D(&desc, nullptr, &source));
    CHECK(device->CreateRenderTargetView(source.Get(), nullptr, &view));
    const float color[] = {1, 0, 0, 1};
    ctx->ClearRenderTargetView(view.Get(), color);
    if (!shared && !tiled) {
        CHECK(device->CreateTexture2D(&desc, nullptr, &copy));
        if (region)
            ctx->CopySubresourceRegion(copy.Get(), 0, 0, 0, 0, source.Get(), 0, nullptr);
        else
            ctx->CopyResource(copy.Get(), source.Get());
    }
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (shared || tiled) desc.BindFlags |= D3D11_BIND_RENDER_TARGET;
    desc.MiscFlags = shared ? D3D11_RESOURCE_MISC_SHARED : 0;
    CHECK(device->CreateTexture2D(&desc, nullptr, &resolved));
    ctx->ResolveSubresource(resolved.Get(), 0, copy ? copy.Get() : source.Get(), 0, desc.Format);
    desc.BindFlags = desc.MiscFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(device->CreateTexture2D(&desc, nullptr, &staging));
    ctx->CopyResource(staging.Get(), resolved.Get());
    D3D11_MAPPED_SUBRESOURCE map = {};
    CHECK(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map));
    const BYTE expected[] = {0, 0, 255, 255};
    bool ok = map.pData && map.RowPitch >= desc.Width * 4;
    for (UINT y = 0; ok && y < desc.Height; ++y)
        for (UINT x = 0; ok && x < desc.Width; ++x)
            ok = !memcmp(static_cast<BYTE *>(map.pData) + y * map.RowPitch + x * 4, expected, 4);
    ctx->Unmap(staging.Get(), 0);
    CHECK(device->GetDeviceRemovedReason());
    printf("MSAA capture %s %s\n", argv[1], ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
