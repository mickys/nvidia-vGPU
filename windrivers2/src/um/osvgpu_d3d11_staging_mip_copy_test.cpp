/* SPDX-License-Identifier: MIT */
#include <d3d11.h>
#include <wrl/client.h>
#include <cstring>
#include <cwchar>

#include "osvgpu_test_adapter.hpp"
#include "../../tests/staging_mip_copy_pattern.h"

using Microsoft::WRL::ComPtr;

#define CHECK(call) do { \
    const HRESULT result = (call); \
    if (FAILED(result)) { \
        fprintf(stderr, "%s failed (0x%08lx)\n", #call, static_cast<unsigned long>(result)); \
        return 1; \
    } \
} while (false)

static bool verify(ID3D11DeviceContext *context, ID3D11Texture2D *texture,
    const char *phase, const staging_copy_region *region)
{
    for (UINT mip = 0; mip < COPY_MIPS; ++mip) {
        const UINT width = COPY_WIDTH >> mip, height = COPY_HEIGHT >> mip;
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const HRESULT hr = context->Map(texture, mip, D3D11_MAP_READ, 0, &mapped);
        if (FAILED(hr)) {
            fprintf(stderr, "%s mip %u Map failed (0x%08lx)\n",
                phase, mip, static_cast<unsigned long>(hr));
            return false;
        }
        bool matches = mapped.pData && mapped.RowPitch >= width * sizeof(uint32_t);
        if (!matches)
            fprintf(stderr, "%s mip %u invalid mapping, RowPitch=%u\n",
                phase, mip, mapped.RowPitch);
        for (UINT y = 0; matches && y < height; ++y) {
            const auto *row = static_cast<const BYTE *>(mapped.pData) + y * mapped.RowPitch;
            for (UINT x = 0; x < width; ++x) {
                uint32_t actual;
                std::memcpy(&actual, row + x * sizeof(actual), sizeof(actual));
                const uint32_t expected = staging_copy_expected(mip, x, y, region);
                if (actual != expected) {
                    fprintf(stderr, "%s mip %u (%u,%u) actual=%08x expected=%08x\n",
                        phase, mip, x, y, actual, expected);
                    matches = false;
                    break;
                }
            }
        }
        context->Unmap(texture, mip);
        if (!matches) return false;
        printf("%s mip %u %ux%u RowPitch=%u PASS\n", phase, mip, width, height, mapped.RowPitch);
    }
    return true;
}

int main(int argc, char **argv)
{
    const bool warp = argc == 2 && !std::strcmp(argv[1], "warp");
    const bool hardware = argc == 2 && !std::strcmp(argv[1], "hardware");
    if (!warp && !hardware) {
        fprintf(stderr, "Usage: %s hardware|warp\n", argv[0]);
        return 1;
    }

    ComPtr<IDXGIAdapter1> adapter;
    if (hardware) {
        ComPtr<IDXGIFactory1> factory;
        CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
        for (UINT index = 0; index < 32; ++index) {
            const HRESULT hr = factory->EnumAdapters1(index, adapter.ReleaseAndGetAddressOf());
            if (hr == DXGI_ERROR_NOT_FOUND) break;
            CHECK(hr);
            DXGI_ADAPTER_DESC1 desc{};
            CHECK(adapter->GetDesc1(&desc));
            if (desc.VendorId == 0x10de && desc.DeviceId == 0x26b1 &&
                std::wcsstr(desc.Description, L"Open Source vGPU"))
                break;
            adapter.Reset();
        }
        if (!adapter) {
            fprintf(stderr, "Requested %s adapter unavailable\n", argv[1]);
            return 1;
        }
    }

    const D3D_FEATURE_LEVEL requested = D3D_FEATURE_LEVEL_10_1;
    D3D_FEATURE_LEVEL selected{};
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    CHECK(D3D11CreateDevice(adapter.Get(), warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_UNKNOWN,
        nullptr, 0, &requested, 1, D3D11_SDK_VERSION, &device, &selected, &context));
    printf("Backend=%s FeatureLevel=0x%x\n", argv[1], selected);
    ComPtr<IDXGIDevice> dxgi;
    CHECK(device.As(&dxgi));
    ComPtr<IDXGIAdapter> active;
    CHECK(dxgi->GetAdapter(&active));
    if (!osvgpu_test_adapter_identity(device.Get(), warp ? active.Get() : adapter.Get()))
        return 1;

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = COPY_WIDTH;
    desc.Height = COPY_HEIGHT;
    desc.MipLevels = COPY_MIPS;
    desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    uint32_t pixels[COPY_MIPS][COPY_HEIGHT][COPY_WIDTH + 3] = {};
    D3D11_SUBRESOURCE_DATA initial[COPY_MIPS] = {};
    for (UINT mip = 0; mip < COPY_MIPS; ++mip) {
        const UINT width = COPY_WIDTH >> mip, height = COPY_HEIGHT >> mip;
        for (UINT y = 0; y < height; ++y)
            for (UINT x = 0; x < width; ++x)
                pixels[mip][y][x] = staging_copy_pixel(mip, x, y);
        initial[mip].pSysMem = pixels[mip];
        initial[mip].SysMemPitch = sizeof(pixels[mip][0]);
    }
    ComPtr<ID3D11Texture2D> source, destination;
    CHECK(device->CreateTexture2D(&desc, initial, &source));
    CHECK(device->CreateTexture2D(&desc, nullptr, &destination));
    for (const auto &region : staging_copy_regions) {
        const D3D11_BOX box = {region.left, region.top, 0,
            region.left + COPY_BOX_WIDTH, region.top + COPY_BOX_HEIGHT, 1};
        printf("CopySubresourceRegion %s\n", region.label);
        context->CopyResource(destination.Get(), source.Get());
        if (!verify(context.Get(), destination.Get(), "CopyResource", nullptr)) return 1;
        context->CopySubresourceRegion(destination.Get(), region.dst_mip,
            region.dst_x, region.dst_y, 0, source.Get(), region.src_mip, &box);
        if (!verify(context.Get(), destination.Get(), "CopySubresourceRegion destination", &region) ||
            !verify(context.Get(), source.Get(), "CopySubresourceRegion source", nullptr))
            return 1;
    }
    CHECK(device->GetDeviceRemovedReason());
    return 0;
}
