// SPDX-License-Identifier: MIT
// Creation initial data with SysMemPitch 0 where a subresource has one row, and
// so the pitch is never needed (card #173). Applications usually pass 0 for 1D
// textures. Each case runs on its own device, because a refused create may
// remove it, and reads every subresource back through a staging copy. Every case
// is also run with ordinary pitches (the control): a refusal says something about
// pitch 0 only where the control is created.
//
// This driver creates no 1D staging texture at all, with or without data, so a
// 1D texture whose copy target cannot be made is judged by its creation and the
// device's state only, and its line ends "not read back".
//
// Usage: test_d3d11_one_row_pitch [--warp]
// One line per case: what CreateTexture returned, whether the data read back
// equal, and the device's state. Exit 0 when every case was created, read back
// equal and left the device usable; 1 otherwise. Run it on the vGPU and with
// --warp and compare the lines.
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <cstdio>
#include <cstring>
#include <vector>
#include "../src/um/osvgpu_test_adapter.hpp"

struct Case {
    const char *name;
    DXGI_FORMAT format;
    UINT bytes; // per texel
    UINT width, height, mips; // height 0: a 1D texture
    D3D11_USAGE usage;
    UINT bind;
};

static const Case cases[] = {
    {"2D 64x1 R8G8B8A8", DXGI_FORMAT_R8G8B8A8_UNORM, 4, 64, 1, 1, D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE},
    {"2D 64x1 B8G8R8A8", DXGI_FORMAT_B8G8R8A8_UNORM, 4, 64, 1, 1, D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE},
    {"2D 64x1 R8", DXGI_FORMAT_R8_UNORM, 1, 64, 1, 1, D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE},
    {"2D 64x1 A8", DXGI_FORMAT_A8_UNORM, 1, 64, 1, 1, D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE},
    {"2D 64x1 R8G8B8A8 immutable", DXGI_FORMAT_R8G8B8A8_UNORM, 4, 64, 1, 1,
        D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE},
    {"2D 64x1 R8G8B8A8 staging", DXGI_FORMAT_R8G8B8A8_UNORM, 4, 64, 1, 1, D3D11_USAGE_STAGING, 0},
    {"2D 8x4 R8G8B8A8, 4 mips (last two have one row)", DXGI_FORMAT_R8G8B8A8_UNORM, 4, 8, 4, 4,
        D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE},
    {"2D 8x4 R8G8B8A8, 4 mips, staging", DXGI_FORMAT_R8G8B8A8_UNORM, 4, 8, 4, 4,
        D3D11_USAGE_STAGING, 0},
    {"1D 16 R32G32B32A32_FLOAT", DXGI_FORMAT_R32G32B32A32_FLOAT, 16, 16, 0, 1,
        D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE},
};

static unsigned char value(UINT mip, UINT x, UINT y, UINT b)
{
    return static_cast<unsigned char>(1 + mip * 61 + y * 29 + x * 7 + b * 3);
}

static bool run(IDXGIAdapter *adapter, bool warp, const Case &c, bool zero)
{
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0;
    D3D_FEATURE_LEVEL selected;
    HRESULT hr = D3D11CreateDevice(adapter,
        warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, &level, 1,
        D3D11_SDK_VERSION, &device, &selected, &context);
    if (FAILED(hr)) {
        std::printf("%s: device 0x%08lx\n", c.name, (unsigned long)hr);
        return false;
    }
    if (!warp && !osvgpu_test_adapter_identity(device, adapter)) return false;

    std::vector<std::vector<unsigned char>> data(c.mips);
    std::vector<D3D11_SUBRESOURCE_DATA> initial(c.mips);
    for (UINT mip = 0; mip < c.mips; ++mip) {
        const UINT w = c.width >> mip ? c.width >> mip : 1;
        const UINT h = c.height >> mip ? c.height >> mip : 1;
        data[mip].resize(size_t(w) * h * c.bytes);
        for (UINT y = 0; y < h; ++y)
            for (UINT x = 0; x < w; ++x)
                for (UINT b = 0; b < c.bytes; ++b)
                    data[mip][(size_t(y) * w + x) * c.bytes + b] = value(mip, x, y, b);
        // Pitch 0 exactly where there is one row, except in the control.
        initial[mip] = {data[mip].data(), zero && h == 1 ? 0 : w * c.bytes, 0};
    }

    const UINT cpu = c.usage == D3D11_USAGE_STAGING ? D3D11_CPU_ACCESS_READ : 0;
    ID3D11Resource *source = nullptr, *copy = nullptr;
    HRESULT copy_hr;
    if (!c.height) {
        D3D11_TEXTURE1D_DESC desc = {c.width, c.mips, 1, c.format, c.usage, c.bind, cpu, 0};
        ID3D11Texture1D *texture = nullptr, *staging = nullptr;
        hr = device->CreateTexture1D(&desc, initial.data(), &texture);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        copy_hr = device->CreateTexture1D(&desc, nullptr, &staging);
        source = texture;
        copy = staging;
    } else {
        D3D11_TEXTURE2D_DESC desc = {c.width, c.height, c.mips, 1, c.format, {1, 0}, c.usage,
            c.bind, cpu, 0};
        ID3D11Texture2D *texture = nullptr, *staging = nullptr;
        hr = device->CreateTexture2D(&desc, initial.data(), &texture);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        copy_hr = device->CreateTexture2D(&desc, nullptr, &staging);
        source = texture;
        copy = staging;
    }

    UINT different = 0, compared = 0;
    HRESULT read = E_FAIL;
    if (SUCCEEDED(hr) && SUCCEEDED(copy_hr)) {
        context->CopyResource(copy, source);
        read = S_OK;
        for (UINT mip = 0; mip < c.mips && SUCCEEDED(read); ++mip) {
            D3D11_MAPPED_SUBRESOURCE mapped = {};
            read = context->Map(copy, mip, D3D11_MAP_READ, 0, &mapped);
            if (FAILED(read)) break;
            const UINT w = c.width >> mip ? c.width >> mip : 1;
            const UINT h = c.height >> mip ? c.height >> mip : 1;
            for (UINT y = 0; y < h; ++y) {
                const unsigned char *row = static_cast<const unsigned char *>(mapped.pData) +
                    size_t(y) * mapped.RowPitch;
                for (UINT i = 0; i < w * c.bytes; ++i, ++compared)
                    different += row[i] != data[mip][size_t(y) * w * c.bytes + i];
            }
            context->Unmap(copy, mip);
        }
    }
    const HRESULT removed = device->GetDeviceRemovedReason();
    std::printf("%s, %s: create 0x%08lx, copy target 0x%08lx, read 0x%08lx, "
        "%u of %u bytes differ, device 0x%08lx%s\n", c.name,
        zero ? "pitch 0" : "control", (unsigned long)hr, (unsigned long)copy_hr,
        (unsigned long)read, different, compared, (unsigned long)removed,
        !c.height && FAILED(copy_hr) ? ", not read back" : "");
    if (source) source->Release();
    if (copy) copy->Release();
    context->ClearState();
    context->Release();
    device->Release();
    if (!c.height && FAILED(copy_hr)) return SUCCEEDED(hr) && removed == S_OK;
    return SUCCEEDED(hr) && SUCCEEDED(read) && compared && !different && removed == S_OK;
}

int main(int argc, char **argv)
{
    const bool warp = argc == 2 && !std::strcmp(argv[1], "--warp");
    if (argc != 1 && !warp) return 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    IDXGIAdapter *adapter = nullptr;
    if (!warp) {
        IDXGIFactory *factory = nullptr;
        if (FAILED(CreateDXGIFactory(__uuidof(IDXGIFactory),
                reinterpret_cast<void **>(&factory))))
            return 2;
        for (UINT i = 0; factory->EnumAdapters(i, &adapter) == S_OK; ++i) {
            DXGI_ADAPTER_DESC info = {};
            adapter->GetDesc(&info);
            if (info.VendorId == 0x10de && wcsstr(info.Description, L"Open Source vGPU")) break;
            adapter->Release();
            adapter = nullptr;
        }
        if (!adapter) {
            std::puts("Open Source vGPU adapter not found");
            return 2;
        }
    }
    unsigned failed = 0;
    for (const Case &c : cases)
        for (const bool zero : {false, true}) failed += !run(adapter, warp, c, zero);
    std::printf("%s: %u of %u runs failed\n", failed ? "FAIL" : "PASS", failed,
        (unsigned)(2 * sizeof(cases) / sizeof(cases[0])));
    return failed ? 1 : 0;
}
