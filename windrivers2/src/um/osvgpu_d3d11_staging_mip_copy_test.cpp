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
    UINT slices, const char *phase, const staging_copy_region *region)
{
    const UINT count = slices * COPY_MIPS;
    for (UINT index = 0; index < count; ++index) {
        // Read the destination before any sibling can synchronize it.
        const UINT sub = (index + (region ? region->dst_subresource : 0)) % count;
        const UINT mip = sub % COPY_MIPS;
        const UINT width = COPY_WIDTH >> mip, height = COPY_HEIGHT >> mip;
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const bool poll = region && index == 0;
        const ULONGLONG start = GetTickCount64();
        UINT attempts = 0;
        HRESULT hr;
        do {
            ++attempts;
            mapped = {};
            hr = context->Map(texture, sub, D3D11_MAP_READ,
                poll ? D3D11_MAP_FLAG_DO_NOT_WAIT : 0, &mapped);
            if (poll && hr == DXGI_ERROR_WAS_STILL_DRAWING && mapped.pData) {
                fprintf(stderr, "Busy Map unexpectedly returned a pointer\n");
                return false;
            }
            if (!poll || hr != DXGI_ERROR_WAS_STILL_DRAWING ||
                GetTickCount64() - start >= 750)
                break;
            Sleep(5);
        } while (true);
        if (poll)
            printf("Nonblocking subresource=%u hr=0x%08lx attempts=%u elapsed_ms=%llu\n",
                sub, static_cast<unsigned long>(hr), attempts, GetTickCount64() - start);
        if (FAILED(hr)) {
            fprintf(stderr, "%s subresource %u Map failed (0x%08lx)\n",
                phase, sub, static_cast<unsigned long>(hr));
            return false;
        }
        bool matches = mapped.pData && mapped.RowPitch >= width * sizeof(uint32_t);
        if (!matches)
            fprintf(stderr, "%s subresource %u invalid mapping, RowPitch=%u\n",
                phase, sub, mapped.RowPitch);
        for (UINT y = 0; matches && y < height; ++y) {
            const auto *row = static_cast<const BYTE *>(mapped.pData) + y * mapped.RowPitch;
            for (UINT x = 0; x < width; ++x) {
                uint32_t actual;
                std::memcpy(&actual, row + x * sizeof(actual), sizeof(actual));
                const uint32_t expected = staging_copy_expected(sub, x, y, region);
                if (actual != expected) {
                    fprintf(stderr, "%s subresource %u (%u,%u) actual=%08x expected=%08x\n",
                        phase, sub, x, y, actual, expected);
                    matches = false;
                    break;
                }
            }
        }
        context->Unmap(texture, sub);
        if (!matches) return false;
        printf("%s subresource %u %ux%u RowPitch=%u PASS\n", phase, sub, width, height, mapped.RowPitch);
    }
    return true;
}

static bool report_module(const wchar_t *name)
{
    wchar_t path[MAX_PATH];
    const HMODULE module = GetModuleHandleW(name);
    const DWORD length = module ? GetModuleFileNameW(module, path, MAX_PATH) : 0;
    if (!length || length >= MAX_PATH) {
        fprintf(stderr, "Cannot identify loaded module %ls\n", name);
        return false;
    }
    printf("LoadedModule %ls=%ls\n", name, path);
    return true;
}

int main(int argc, char **argv)
{
    const bool warp = argc >= 2 && !std::strcmp(argv[1], "warp");
    const bool hardware = argc >= 2 && !std::strcmp(argv[1], "hardware");
    const bool wine = argc >= 2 && !std::strcmp(argv[1], "--wine");
    const bool default_source = argc == 3 && !std::strcmp(argv[2], "--default-array");
    const bool array = default_source || (argc == 3 && !std::strcmp(argv[2], "--array"));
    if ((!warp && !hardware && !wine) || (argc != 2 && !array)) {
        fprintf(stderr, "Usage: %s hardware|warp|--wine [--array|--default-array]\n", argv[0]);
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
    const D3D_DRIVER_TYPE type = hardware ? D3D_DRIVER_TYPE_UNKNOWN :
        (wine ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP);
    CHECK(D3D11CreateDevice(adapter.Get(), type,
        nullptr, 0, &requested, 1, D3D11_SDK_VERSION, &device, &selected, &context));
    printf("Backend=%s FeatureLevel=0x%x\n", argv[1], selected);
    ComPtr<IDXGIDevice> dxgi;
    CHECK(device.As(&dxgi));
    ComPtr<IDXGIAdapter> active;
    CHECK(dxgi->GetAdapter(&active));
    if (!osvgpu_test_adapter_identity(device.Get(), hardware ? adapter.Get() : active.Get()))
        return 1;

    // WineD3D can expose an emulated PCI adapter name for a software renderer.
    // The local runner verifies the actual renderer in WineD3D's GL trace.
    if (wine && (!report_module(L"d3d11.dll") || !report_module(L"wined3d.dll")))
        return 1;

    const UINT slices = array ? COPY_SLICES : 1;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = COPY_WIDTH;
    desc.Height = COPY_HEIGHT;
    desc.MipLevels = COPY_MIPS;
    desc.ArraySize = slices;
    desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    uint32_t pixels[COPY_MIPS * COPY_SLICES][COPY_HEIGHT][COPY_WIDTH + 3] = {};
    D3D11_SUBRESOURCE_DATA initial[COPY_MIPS * COPY_SLICES] = {};
    for (UINT sub = 0; sub < slices * COPY_MIPS; ++sub) {
        const UINT mip = sub % COPY_MIPS;
        const UINT width = COPY_WIDTH >> mip, height = COPY_HEIGHT >> mip;
        for (UINT y = 0; y < height; ++y)
            for (UINT x = 0; x < width; ++x)
                pixels[sub][y][x] = staging_copy_pixel(sub, x, y);
        initial[sub].pSysMem = pixels[sub];
        initial[sub].SysMemPitch = sizeof(pixels[sub][0]);
    }
    ComPtr<ID3D11Texture2D> source, destination;
    D3D11_TEXTURE2D_DESC source_desc = desc;
    uint32_t stale[COPY_HEIGHT][COPY_WIDTH + 3] = {};
    if (default_source) {
        source_desc.Usage = D3D11_USAGE_DEFAULT;
        source_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        source_desc.CPUAccessFlags = 0;
        initial[COPY_UPDATED_SUBRESOURCE].pSysMem = stale;
    }
    CHECK(device->CreateTexture2D(&source_desc, initial, &source));
    if (default_source) {
        context->UpdateSubresource(source.Get(), COPY_UPDATED_SUBRESOURCE, nullptr,
            pixels[COPY_UPDATED_SUBRESOURCE], sizeof(stale[0]), 0);
    }
    printf("SourceUsage=%s Slices=%u Mips=%u\n", default_source ? "DEFAULT" : "STAGING", slices, desc.MipLevels);
    CHECK(device->CreateTexture2D(&desc, nullptr, &destination));
    const auto &regions = array ? staging_array_copy_regions : staging_copy_regions;
    for (const auto &region : regions) {
        const D3D11_BOX box = {region.left, region.top, 0,
            region.left + COPY_BOX_WIDTH, region.top + COPY_BOX_HEIGHT, 1};
        printf("CopySubresourceRegion %s (subresources %u -> %u)\n",
            region.label, region.src_subresource, region.dst_subresource);
        context->CopyResource(destination.Get(), source.Get());
        if (!verify(context.Get(), destination.Get(), slices, "CopyResource", nullptr)) return 1;
        context->CopySubresourceRegion(destination.Get(), region.dst_subresource,
            region.dst_x, region.dst_y, 0, source.Get(), region.src_subresource, &box);
        if (!verify(context.Get(), destination.Get(), slices, "CopySubresourceRegion destination", &region))
            return 1;
        if (default_source)
            context->CopyResource(destination.Get(), source.Get());
        if (!verify(context.Get(), default_source ? destination.Get() : source.Get(), slices,
            "Source verification", nullptr))
            return 1;
    }
    CHECK(device->GetDeviceRemovedReason());
    return 0;
}
