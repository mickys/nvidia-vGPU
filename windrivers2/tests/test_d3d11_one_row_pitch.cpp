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
// Card #224 adds A8 and R8 mip chains, a two-layer array and a BC3 chain with no
// bind flags (rows are rows of blocks), a "short pitch" run of every case with a
// level of two rows or more (that level's pitch is one byte less than a row), and
// --d3d10, which makes the same textures through the Direct3D 10 runtime.
//
// What is read back is compared by the rule of the Direct3D 11.3 functional
// specification, 5.5 (card #249): row y of a level starts y times its
// SysMemPitch after the first byte given. A short pitch is therefore created like
// the others, and its rows overlap in the data given.
//
// Usage: test_d3d11_one_row_pitch [--d3d10] [--warp]
// One line per case: what CreateTexture returned, whether the data read back
// equal, and the device's state. Exit 0 when every case was created, read back
// equal and left the device usable; 1 otherwise. Run it on the vGPU and with
// --warp and compare the lines.
#include <windows.h>
#include <d3d10.h>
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
    UINT layers = 1;
    bool bc = false; // bytes is then per 4x4 block
};

enum Variant { V_CONTROL, V_ZERO, V_SHORT };
static const char *const variant_names[] = {"control", "pitch 0", "short pitch"};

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
    {"2D 8x4 A8, 4 mips", DXGI_FORMAT_A8_UNORM, 1, 8, 4, 4, D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE},
    {"2D 8x4 R8, 4 mips", DXGI_FORMAT_R8_UNORM, 1, 8, 4, 4, D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE},
    {"2D 8x4 R8G8B8A8, 4 mips, 2 layers", DXGI_FORMAT_R8G8B8A8_UNORM, 4, 8, 4, 4,
        D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 2},
    {"2D 32x8 BC3, 4 mips, no bind flags", DXGI_FORMAT_BC3_UNORM, 16, 32, 8, 4,
        D3D11_USAGE_DEFAULT, 0, 1, true},
};

// The rows of one mip level (of texels, or of blocks) and the bytes of one.
struct Extent {
    UINT rows, row_bytes;
};

static Extent extent_of(const Case &c, UINT mip)
{
    const UINT w = c.width >> mip ? c.width >> mip : 1;
    const UINT h = c.height >> mip ? c.height >> mip : 1;
    if (c.bc) return {(h + 3) / 4, (w + 3) / 4 * c.bytes};
    return {h, w * c.bytes};
}

static unsigned char value(UINT mip, UINT x, UINT y, UINT b)
{
    return static_cast<unsigned char>(1 + mip * 61 + y * 29 + x * 7 + b * 3);
}

// Every subresource's bytes and the creation data for one variant.
struct Data {
    std::vector<std::vector<unsigned char>> bytes;
    std::vector<D3D11_SUBRESOURCE_DATA> initial;
};

static Data make_data(const Case &c, Variant variant)
{
    Data d;
    const UINT count = c.mips * c.layers;
    d.bytes.resize(count);
    d.initial.resize(count);
    bool shortened = false;
    for (UINT sub = 0; sub < count; ++sub) {
        const UINT mip = sub % c.mips, layer = sub / c.mips;
        const Extent e = extent_of(c, mip);
        d.bytes[sub].resize(size_t(e.rows) * e.row_bytes);
        for (UINT y = 0; y < e.rows; ++y)
            for (UINT i = 0; i < e.row_bytes; ++i)
                d.bytes[sub][size_t(y) * e.row_bytes + i] =
                    value(mip + layer * 3, i / c.bytes, y, i % c.bytes);
        UINT pitch = e.row_bytes;
        // Pitch 0 exactly where there is one row.
        if (variant == V_ZERO && e.rows == 1) pitch = 0;
        // One level of two rows or more, one byte short of a row.
        if (variant == V_SHORT && e.rows > 1 && !shortened) {
            pitch = e.row_bytes - 1;
            shortened = true;
        }
        d.initial[sub] = {d.bytes[sub].data(), pitch, 0};
    }
    return d;
}

static bool has_short_variant(const Case &c)
{
    return c.height && extent_of(c, 0).rows > 1;
}

// Compares one mapped subresource with the bytes given for it, row y taken from
// y times the pitch it was given with.
static void compare_rows(const Case &c, const Data &d, UINT sub, const void *mapped,
    UINT row_pitch, UINT &different, UINT &compared)
{
    const Extent e = extent_of(c, sub % c.mips);
    for (UINT y = 0; y < e.rows; ++y) {
        const unsigned char *row = static_cast<const unsigned char *>(mapped) +
            size_t(y) * row_pitch;
        const size_t given = size_t(y) * d.initial[sub].SysMemPitch;
        for (UINT i = 0; i < e.row_bytes; ++i, ++compared)
            different += row[i] != d.bytes[sub][given + i];
    }
}

static bool report(const Case &c, Variant variant, HRESULT hr, HRESULT copy_hr, HRESULT read,
    UINT different, UINT compared, HRESULT removed)
{
    std::printf("%s, %s: create 0x%08lx, copy target 0x%08lx, read 0x%08lx, "
        "%u of %u bytes differ, device 0x%08lx%s\n", c.name, variant_names[variant],
        (unsigned long)hr, (unsigned long)copy_hr, (unsigned long)read, different, compared,
        (unsigned long)removed, !c.height && FAILED(copy_hr) ? ", not read back" : "");
    if (!c.height && FAILED(copy_hr)) return SUCCEEDED(hr) && removed == S_OK;
    return SUCCEEDED(hr) && SUCCEEDED(read) && compared && !different && removed == S_OK;
}

static bool run(IDXGIAdapter *adapter, bool warp, const Case &c, Variant variant)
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

    const Data d = make_data(c, variant);
    const UINT cpu = c.usage == D3D11_USAGE_STAGING ? D3D11_CPU_ACCESS_READ : 0;
    ID3D11Resource *source = nullptr, *copy = nullptr;
    HRESULT copy_hr;
    if (!c.height) {
        D3D11_TEXTURE1D_DESC desc = {c.width, c.mips, 1, c.format, c.usage, c.bind, cpu, 0};
        ID3D11Texture1D *texture = nullptr, *staging = nullptr;
        hr = device->CreateTexture1D(&desc, d.initial.data(), &texture);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        copy_hr = device->CreateTexture1D(&desc, nullptr, &staging);
        source = texture;
        copy = staging;
    } else {
        D3D11_TEXTURE2D_DESC desc = {c.width, c.height, c.mips, c.layers, c.format, {1, 0},
            c.usage, c.bind, cpu, 0};
        ID3D11Texture2D *texture = nullptr, *staging = nullptr;
        hr = device->CreateTexture2D(&desc, d.initial.data(), &texture);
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
        for (UINT sub = 0; sub < c.mips * c.layers && SUCCEEDED(read); ++sub) {
            D3D11_MAPPED_SUBRESOURCE mapped = {};
            read = context->Map(copy, sub, D3D11_MAP_READ, 0, &mapped);
            if (FAILED(read)) break;
            compare_rows(c, d, sub, mapped.pData, mapped.RowPitch, different, compared);
            context->Unmap(copy, sub);
        }
    }
    const HRESULT removed = device->GetDeviceRemovedReason();
    const bool good = report(c, variant, hr, copy_hr, read, different, compared, removed);
    if (source) source->Release();
    if (copy) copy->Release();
    context->ClearState();
    context->Release();
    device->Release();
    return good;
}

// The same through the Direct3D 10 runtime. The 1D case is left to Direct3D 11.
static bool run10(IDXGIAdapter *adapter, bool warp, const Case &c, Variant variant)
{
    ID3D10Device *device = nullptr;
    HRESULT hr = D3D10CreateDevice(warp ? nullptr : adapter,
        warp ? D3D10_DRIVER_TYPE_WARP : D3D10_DRIVER_TYPE_HARDWARE, nullptr, 0,
        D3D10_SDK_VERSION, &device);
    if (FAILED(hr)) {
        std::printf("%s: Direct3D 10 device 0x%08lx\n", c.name, (unsigned long)hr);
        return false;
    }
    if (!warp && !GetModuleHandleW(L"osvgpu-wddm-umd.dll")) {
        std::puts("the Direct3D 10 device did not load our driver");
        return false;
    }
    const Data d = make_data(c, variant);
    std::vector<D3D10_SUBRESOURCE_DATA> initial;
    for (const D3D11_SUBRESOURCE_DATA &one : d.initial)
        initial.push_back({one.pSysMem, one.SysMemPitch, one.SysMemSlicePitch});
    D3D10_TEXTURE2D_DESC desc = {c.width, c.height, c.mips, c.layers, c.format, {1, 0},
        static_cast<D3D10_USAGE>(c.usage), c.bind,
        c.usage == D3D11_USAGE_STAGING ? UINT(D3D10_CPU_ACCESS_READ) : 0u, 0};
    ID3D10Texture2D *texture = nullptr, *staging = nullptr;
    hr = device->CreateTexture2D(&desc, initial.data(), &texture);
    desc.Usage = D3D10_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    const HRESULT copy_hr = device->CreateTexture2D(&desc, nullptr, &staging);
    UINT different = 0, compared = 0;
    HRESULT read = E_FAIL;
    if (SUCCEEDED(hr) && SUCCEEDED(copy_hr)) {
        device->CopyResource(staging, texture);
        read = S_OK;
        for (UINT sub = 0; sub < c.mips * c.layers && SUCCEEDED(read); ++sub) {
            D3D10_MAPPED_TEXTURE2D mapped = {};
            read = staging->Map(sub, D3D10_MAP_READ, 0, &mapped);
            if (FAILED(read)) break;
            compare_rows(c, d, sub, mapped.pData, mapped.RowPitch, different, compared);
            staging->Unmap(sub);
        }
    }
    const HRESULT removed = device->GetDeviceRemovedReason();
    const bool good = report(c, variant, hr, copy_hr, read, different, compared, removed);
    if (texture) texture->Release();
    if (staging) staging->Release();
    device->ClearState();
    device->Release();
    return good;
}

int main(int argc, char **argv)
{
    bool warp = false, ten = false;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--warp"))
            warp = true;
        else if (!std::strcmp(argv[i], "--d3d10"))
            ten = true;
        else
            return 2;
    }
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
    unsigned failed = 0, runs = 0;
    std::printf("runtime: Direct3D %s, %s\n", ten ? "10" : "11", warp ? "WARP" : "vGPU");
    for (const Case &c : cases) {
        if (ten && !c.height) continue;
        for (const Variant variant : {V_CONTROL, V_ZERO, V_SHORT}) {
            if (variant == V_SHORT && !has_short_variant(c)) continue;
            ++runs;
            failed += !(ten ? run10(adapter, warp, c, variant) : run(adapter, warp, c, variant));
        }
    }
    std::printf("%s: %u of %u runs failed\n", failed ? "FAIL" : "PASS", failed, runs);
    return failed ? 1 : 0;
}
