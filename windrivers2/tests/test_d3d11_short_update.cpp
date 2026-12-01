// SPDX-License-Identifier: MIT
// UpdateSubresource with a source pitch shorter than a row, over two or more
// rows (card #276), through the Direct3D 11 and Direct3D 10 runtimes on the
// vGPU and on WARP. The Direct3D 11.3 functional specification, 5.5, allows any
// non-negative pitch: row y, or row y of blocks, starts y times the pitch after
// the first.
//
// Each run has a device of its own, so a removed device shows in that run only.
// The texture is created with one pattern, updated from another through the
// pitch under test, copied to a staging texture and read back. The source buffer
// is always as large as a full pitch needs, so no reader can pass its end. A line
// says how many bytes differ from the rule's result and from the texture as it
// was, and the device's state.
//
// Exit 0 when on every run of both adapters the bytes follow the rule and the
// device is left usable; 1 otherwise; 2 without the adapters.
#include <windows.h>
#include <d3d10.h>
#include <d3d11.h>
#include <dxgi.h>
#include <cstdio>
#include <cstring>
#include <vector>
#include "../src/um/osvgpu_test_adapter.hpp"

struct Shape {
    const char *name;
    DXGI_FORMAT format;
    UINT width, height, mips;
    UINT unit;  // bytes of a texel, or of a 4x4 block
    bool block;
    UINT bind;  // the same values in D3D10 and D3D11
    bool boxed; // update the box (4,1)-(12,3) instead of the whole level 0
};
static const Shape shapes[] = {
    {"RGBA8 16x4", DXGI_FORMAT_R8G8B8A8_UNORM, 16, 4, 1, 4, false, D3D11_BIND_SHADER_RESOURCE, false},
    {"RGBA8 16x4, box 8x2", DXGI_FORMAT_R8G8B8A8_UNORM, 16, 4, 1, 4, false, D3D11_BIND_SHADER_RESOURCE, true},
    {"R8 64x4", DXGI_FORMAT_R8_UNORM, 64, 4, 1, 1, false, D3D11_BIND_SHADER_RESOURCE, false},
    {"BC1 16x8", DXGI_FORMAT_BC1_UNORM, 16, 8, 1, 8, true, D3D11_BIND_SHADER_RESOURCE, false},
    {"RGBA8 16x8, 4 mips", DXGI_FORMAT_R8G8B8A8_UNORM, 16, 8, 4, 4, false, D3D11_BIND_SHADER_RESOURCE, false},
    {"BC3 32x8, 4 mips, no bind flags", DXGI_FORMAT_BC3_UNORM, 32, 8, 4, 16, true, 0, false},
};
enum Pitch { FULL, SHORT_BY_ONE, ZERO };
static const char *const pitch_names[] = {"full pitch", "row minus 1", "pitch 0"};

static unsigned runs, followed;

struct Extent {
    UINT rows, row_bytes;
};
static Extent extent_of(const Shape &s, UINT mip)
{
    const UINT w = s.width >> mip ? s.width >> mip : 1;
    const UINT h = s.height >> mip ? s.height >> mip : 1;
    if (s.block) return {(h + 3) / 4, (w + 3) / 4 * s.unit};
    return {h, w * s.unit};
}

// What the test gives the driver, and what each outcome would leave in level 0.
struct Plan {
    std::vector<std::vector<unsigned char>> initial; // per level
    std::vector<unsigned char> source, rule;
    UINT pitch;
    bool boxed;
};
static Plan make_plan(const Shape &s, Pitch kind)
{
    Plan p;
    p.initial.resize(s.mips);
    for (UINT mip = 0; mip < s.mips; ++mip) {
        const Extent e = extent_of(s, mip);
        p.initial[mip].resize(size_t(e.rows) * e.row_bytes);
        for (size_t i = 0; i < p.initial[mip].size(); ++i)
            p.initial[mip][i] = static_cast<unsigned char>(3 + mip * 59 + i * 7);
    }
    const Extent whole = extent_of(s, 0);
    // The box is 8 texels by 2 rows at (4,1); only for the uncompressed shape.
    const Extent given = s.boxed ? Extent{2, 8 * s.unit} : whole;
    p.boxed = s.boxed;
    p.pitch = kind == FULL ? given.row_bytes : kind == SHORT_BY_ONE ? given.row_bytes - 1 : 0;
    p.source.resize(size_t(given.rows) * given.row_bytes);
    for (size_t i = 0; i < p.source.size(); ++i)
        p.source[i] = static_cast<unsigned char>(131 + i * 11 + i / 253);
    p.rule = p.initial[0];
    for (UINT y = 0; y < given.rows; ++y) {
        const size_t at = s.boxed ? size_t(y + 1) * whole.row_bytes + 4 * s.unit :
            size_t(y) * whole.row_bytes;
        std::memcpy(&p.rule[at], &p.source[size_t(y) * p.pitch], given.row_bytes);
    }
    return p;
}

static void report(const char *runtime, const char *who, const Shape &s, Pitch kind,
    HRESULT created, HRESULT mapped, const std::vector<unsigned char> &got, const Plan &p,
    HRESULT removed)
{
    size_t from_rule = p.rule.size(), from_initial = p.rule.size();
    if (got.size() == p.rule.size()) {
        from_rule = from_initial = 0;
        for (size_t i = 0; i < got.size(); ++i) {
            from_rule += got[i] != p.rule[i];
            from_initial += got[i] != p.initial[0][i];
        }
    }
    ++runs;
    const bool ok = got.size() == p.rule.size() && !from_rule && removed == S_OK;
    followed += ok;
    std::printf("%s %s, %s, %s (%u): create 0x%08lx, read back 0x%08lx, %zu of %zu bytes differ "
        "from the rule, %zu from the texture as it was, removed 0x%08lx: %s\n", runtime, who,
        s.name, pitch_names[kind], p.pitch, static_cast<unsigned long>(created),
        static_cast<unsigned long>(mapped), from_rule, p.rule.size(), from_initial,
        static_cast<unsigned long>(removed), ok ? "follows the rule" : "does not");
}

static void copy_level(std::vector<unsigned char> &to, const void *from, UINT pitch,
    const Extent &e)
{
    to.resize(size_t(e.rows) * e.row_bytes);
    for (UINT y = 0; y < e.rows; ++y)
        std::memcpy(&to[size_t(y) * e.row_bytes],
            static_cast<const unsigned char *>(from) + size_t(y) * pitch, e.row_bytes);
}

static void run11(IDXGIAdapter *adapter, bool warp, const Shape &s, Pitch kind)
{
    const char *who = warp ? "WARP" : "vGPU";
    const Plan p = make_plan(s, kind);
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0;
    HRESULT hr = D3D11CreateDevice(warp ? nullptr : adapter,
        warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, &level, 1,
        D3D11_SDK_VERSION, &device, nullptr, &context);
    if (FAILED(hr) || (!warp && !osvgpu_test_adapter_identity(device, adapter, false))) {
        report("D3D11", who, s, kind, hr, E_FAIL, {}, p, E_FAIL);
        return;
    }
    D3D11_TEXTURE2D_DESC desc = {s.width, s.height, s.mips, 1, s.format, {1, 0},
        D3D11_USAGE_DEFAULT, s.bind, 0, 0};
    std::vector<D3D11_SUBRESOURCE_DATA> data(s.mips);
    for (UINT mip = 0; mip < s.mips; ++mip)
        data[mip] = {p.initial[mip].data(), extent_of(s, mip).row_bytes, 0};
    ID3D11Texture2D *texture = nullptr, *staging = nullptr;
    const HRESULT created = device->CreateTexture2D(&desc, data.data(), &texture);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    const HRESULT staged = device->CreateTexture2D(&desc, nullptr, &staging);
    std::vector<unsigned char> got;
    HRESULT mapped = FAILED(staged) ? staged : E_FAIL;
    if (texture && staging) {
        const D3D11_BOX box = {4, 1, 0, 12, 3, 1};
        context->UpdateSubresource(texture, 0, p.boxed ? &box : nullptr, p.source.data(),
            p.pitch, 0);
        context->CopyResource(staging, texture);
        D3D11_MAPPED_SUBRESOURCE map = {};
        mapped = context->Map(staging, 0, D3D11_MAP_READ, 0, &map);
        if (SUCCEEDED(mapped)) {
            copy_level(got, map.pData, map.RowPitch, extent_of(s, 0));
            context->Unmap(staging, 0);
        }
    }
    report("D3D11", who, s, kind, created, mapped, got, p, device->GetDeviceRemovedReason());
    if (staging) staging->Release();
    if (texture) texture->Release();
    context->ClearState();
    context->Release();
    device->Release();
}

static void run10(IDXGIAdapter *adapter, bool warp, const Shape &s, Pitch kind)
{
    const char *who = warp ? "WARP" : "vGPU";
    const Plan p = make_plan(s, kind);
    ID3D10Device *device = nullptr;
    HRESULT hr = D3D10CreateDevice(warp ? nullptr : adapter,
        warp ? D3D10_DRIVER_TYPE_WARP : D3D10_DRIVER_TYPE_HARDWARE, nullptr, 0,
        D3D10_SDK_VERSION, &device);
    if (FAILED(hr) || (!warp && !osvgpu_test_adapter_identity(device, adapter, false))) {
        report("D3D10", who, s, kind, hr, E_FAIL, {}, p, E_FAIL);
        return;
    }
    D3D10_TEXTURE2D_DESC desc = {s.width, s.height, s.mips, 1, s.format, {1, 0},
        D3D10_USAGE_DEFAULT, s.bind, 0, 0};
    std::vector<D3D10_SUBRESOURCE_DATA> data(s.mips);
    for (UINT mip = 0; mip < s.mips; ++mip)
        data[mip] = {p.initial[mip].data(), extent_of(s, mip).row_bytes, 0};
    ID3D10Texture2D *texture = nullptr, *staging = nullptr;
    const HRESULT created = device->CreateTexture2D(&desc, data.data(), &texture);
    desc.Usage = D3D10_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    const HRESULT staged = device->CreateTexture2D(&desc, nullptr, &staging);
    std::vector<unsigned char> got;
    HRESULT mapped = FAILED(staged) ? staged : E_FAIL;
    if (texture && staging) {
        const D3D10_BOX box = {4, 1, 0, 12, 3, 1};
        device->UpdateSubresource(texture, 0, p.boxed ? &box : nullptr, p.source.data(),
            p.pitch, 0);
        device->CopyResource(staging, texture);
        D3D10_MAPPED_TEXTURE2D map = {};
        mapped = staging->Map(0, D3D10_MAP_READ, 0, &map);
        if (SUCCEEDED(mapped)) {
            copy_level(got, map.pData, map.RowPitch, extent_of(s, 0));
            staging->Unmap(0);
        }
    }
    report("D3D10", who, s, kind, created, mapped, got, p, device->GetDeviceRemovedReason());
    if (staging) staging->Release();
    if (texture) texture->Release();
    device->ClearState();
    device->Release();
}

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    IDXGIAdapter *adapter = nullptr;
    IDXGIFactory *factory = nullptr;
    if (FAILED(CreateDXGIFactory(__uuidof(IDXGIFactory), reinterpret_cast<void **>(&factory))))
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
    for (int runtime = 11; runtime >= 10; --runtime)
        for (const bool warp : {true, false})
            for (const Shape &s : shapes)
                for (const Pitch kind : {FULL, SHORT_BY_ONE, ZERO})
                    (runtime == 11 ? run11 : run10)(adapter, warp, s, kind);
    std::printf("%s: %u of %u runs follow the rule\n", followed == runs ? "PASS" : "FAIL",
        followed, runs);
    return followed == runs ? 0 : 1;
}
