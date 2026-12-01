// SPDX-License-Identifier: MIT
// One-byte textures, A8_UNORM and R8_UNORM, of default usage: creation with
// initial data, UpdateSubresource of the whole texture and of a rectangle from a
// wider source, and copies from staging. Every step compares every texel twice:
// sampled in a draw into an RGBA8 target, and as bytes through a staging
// readback. Run it on both adapters: each is compared with the same expected
// texels.
//
// A one-row UpdateSubresource with source pitch 0 (A8, R8 and an RGBA8
// control, each on its own device) must write that row and nothing else, with
// the device still there: the pitch of a single row is never used (card #165).
//
// --mips runs only the mip chain cases (card #248): default and immutable
// chains with initial data, UpdateSubresource of rectangles and of a whole
// level, copies from, to and between staging chains, one-level copies, and a
// view starting at level 2. After each step every level is read back through a
// staging chain and point-sampled with SampleLevel.
//
// Usage: test_d3d11_byte_textures [--warp] [--mips]
// Also recorded, not judged: what the adapter answers when A8_UNORM or
// R8_UNORM is asked for as a render target.
// Exit 0: every judged step correct. 1: a call failed, a texel differed or a
// zero-pitch case failed. 2: setup failure.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "../src/um/osvgpu_test_adapter.hpp"

static const char shader[] = R"(
Texture2D source : register(t0);
SamplerState point_sampler : register(s0);
cbuffer constants : register(b0) { float2 extent; float2 unused; };
float4 vs(uint id : SV_VertexID) : SV_Position
{
    return float4(id == 2 ? 3 : -1, id == 1 ? 3 : -1, 0, 1);
}
float4 ps(float4 position : SV_Position) : SV_Target
{
    return source.Sample(point_sampler, position.xy / extent);
}
)";

static unsigned failures, checks;

static bool ok(HRESULT status, const char *what)
{
    if (SUCCEEDED(status)) return true;
    printf("%s failed hr=0x%08lx\n", what, static_cast<unsigned long>(status));
    ++failures;
    return false;
}

static void need(HRESULT status, const char *what)
{
    if (!ok(status, what)) std::exit(2);
}

struct gpu {
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    ID3D11VertexShader *vertex = nullptr;
    ID3D11PixelShader *pixel = nullptr;
    ID3D11SamplerState *sampler = nullptr;
    ID3D11Buffer *constants = nullptr;
};

static IDXGIAdapter *our_adapter()
{
    IDXGIFactory *factory = nullptr;
    need(CreateDXGIFactory(__uuidof(IDXGIFactory), reinterpret_cast<void **>(&factory)),
         "CreateDXGIFactory");
    IDXGIAdapter *adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters(i, &adapter) == S_OK; ++i) {
        DXGI_ADAPTER_DESC info = {};
        adapter->GetDesc(&info);
        if (info.VendorId == 0x10de && wcsstr(info.Description, L"Open Source vGPU"))
            return adapter;
        adapter->Release();
    }
    puts("Open Source vGPU adapter not found");
    std::exit(2);
}

static gpu create_gpu(bool warp)
{
    gpu g;
    IDXGIAdapter *adapter = warp ? nullptr : our_adapter();
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL selected = D3D_FEATURE_LEVEL_10_0;
    need(D3D11CreateDevice(adapter, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_UNKNOWN,
        nullptr, 0, levels, 3, D3D11_SDK_VERSION, &g.device, &selected, &g.context),
        "D3D11CreateDevice");
    if (!warp && !osvgpu_test_adapter_identity(g.device, adapter)) std::exit(2);
    printf("feature level 0x%x\n", selected);
    const char *const entries[] = {"vs", "ps"};
    ID3DBlob *code[2] = {};
    for (UINT i = 0; i < 2; ++i)
        need(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, entries[i],
            i ? "ps_4_0" : "vs_4_0", 0, 0, &code[i], nullptr), "D3DCompile");
    need(g.device->CreateVertexShader(code[0]->GetBufferPointer(), code[0]->GetBufferSize(),
        nullptr, &g.vertex), "CreateVertexShader");
    need(g.device->CreatePixelShader(code[1]->GetBufferPointer(), code[1]->GetBufferSize(),
        nullptr, &g.pixel), "CreatePixelShader");
    const D3D11_SAMPLER_DESC sampler = {D3D11_FILTER_MIN_MAG_MIP_POINT,
        D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP,
        0, 1, D3D11_COMPARISON_NEVER, {0, 0, 0, 0}, 0, D3D11_FLOAT32_MAX};
    need(g.device->CreateSamplerState(&sampler, &g.sampler), "CreateSamplerState");
    const D3D11_BUFFER_DESC constants = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER,
        0, 0, 0};
    need(g.device->CreateBuffer(&constants, nullptr, &g.constants), "CreateBuffer");
    return g;
}

// Neighbouring texels, rows and writes differ.
static BYTE value(UINT salt, UINT x, UINT y)
{
    return static_cast<BYTE>(x * 7u + y * 31u + (x >> 8) * 3u + (y >> 8) * 5u + salt);
}

struct image {
    UINT width, height;
    std::vector<BYTE> texels;
    image(UINT w, UINT h, UINT salt) : width(w), height(h), texels(size_t(w) * h)
    {
        for (UINT y = 0; y < h; ++y)
            for (UINT x = 0; x < w; ++x) texels[size_t(y) * w + x] = value(salt, x, y);
    }
    // The texels as rows `pitch` bytes apart; the padding is a byte no row has.
    std::vector<BYTE> rows(UINT pitch) const
    {
        std::vector<BYTE> out(size_t(pitch) * height, 0xcd);
        for (UINT y = 0; y < height; ++y)
            memcpy(&out[size_t(y) * pitch], &texels[size_t(y) * width], width);
        return out;
    }
};

static void report(const char *what, size_t wrong, size_t total)
{
    ++checks;
    printf("check %s wrong=%zu of %zu\n", what, wrong, total);
    if (wrong) ++failures;
}

// Both views of the texture's texels against `want`.
static void compare(gpu &g, ID3D11Texture2D *texture, DXGI_FORMAT format, const image &want,
                    const char *what)
{
    char label[160];
    D3D11_TEXTURE2D_DESC desc = {want.width, want.height, 1, 1, format, {1, 0},
        D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
    ID3D11Texture2D *staging = nullptr, *target = nullptr, *colour_staging = nullptr;
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (ok(g.device->CreateTexture2D(&desc, nullptr, &staging), "CreateStaging")) {
        g.context->CopyResource(staging, texture);
        if (ok(g.context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped), "MapStaging")) {
            size_t wrong = 0;
            for (UINT y = 0; y < want.height; ++y) {
                const BYTE *row = static_cast<const BYTE *>(mapped.pData) + size_t(y) * mapped.RowPitch;
                for (UINT x = 0; x < want.width; ++x)
                    wrong += row[x] != want.texels[size_t(y) * want.width + x];
            }
            g.context->Unmap(staging, 0);
            snprintf(label, sizeof(label), "%s, readback", what);
            report(label, wrong, want.texels.size());
        }
        staging->Release();
    }

    desc = {want.width, want.height, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    need(g.device->CreateTexture2D(&desc, nullptr, &target), "CreateTarget");
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    need(g.device->CreateTexture2D(&desc, nullptr, &colour_staging), "CreateColourStaging");
    ID3D11RenderTargetView *view = nullptr;
    ID3D11ShaderResourceView *source = nullptr;
    need(g.device->CreateRenderTargetView(target, nullptr, &view), "CreateRTV");
    if (ok(g.device->CreateShaderResourceView(texture, nullptr, &source), "CreateSRV")) {
        const float clear[4] = {0.2f, 0.4f, 0.6f, 0.8f};
        g.context->ClearRenderTargetView(view, clear);
        const D3D11_VIEWPORT viewport = {0, 0, float(want.width), float(want.height), 0, 1};
        const float extent[4] = {float(want.width), float(want.height), 0, 0};
        g.context->UpdateSubresource(g.constants, 0, nullptr, extent, 0, 0);
        g.context->OMSetRenderTargets(1, &view, nullptr);
        g.context->RSSetViewports(1, &viewport);
        g.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        g.context->VSSetShader(g.vertex, nullptr, 0);
        g.context->PSSetShader(g.pixel, nullptr, 0);
        g.context->PSSetSamplers(0, 1, &g.sampler);
        g.context->PSSetConstantBuffers(0, 1, &g.constants);
        g.context->PSSetShaderResources(0, 1, &source);
        g.context->Draw(3, 0);
        ID3D11ShaderResourceView *none = nullptr;
        g.context->PSSetShaderResources(0, 1, &none);
        g.context->CopyResource(colour_staging, target);
        if (ok(g.context->Map(colour_staging, 0, D3D11_MAP_READ, 0, &mapped), "MapColour")) {
            size_t wrong = 0;
            for (UINT y = 0; y < want.height; ++y) {
                const BYTE *row = static_cast<const BYTE *>(mapped.pData) + size_t(y) * mapped.RowPitch;
                for (UINT x = 0; x < want.width; ++x) {
                    const BYTE t = want.texels[size_t(y) * want.width + x];
                    // A8 samples as (0, 0, 0, A), R8 as (R, 0, 0, 1). Stored R, G, B, A.
                    const BYTE expected[4] = {
                        BYTE(format == DXGI_FORMAT_R8_UNORM ? t : 0), 0, 0,
                        BYTE(format == DXGI_FORMAT_R8_UNORM ? 255 : t)};
                    wrong += memcmp(row + 4u * x, expected, 4) != 0;
                }
            }
            g.context->Unmap(colour_staging, 0);
            snprintf(label, sizeof(label), "%s, sampled", what);
            report(label, wrong, want.texels.size());
        }
        source->Release();
    }
    ID3D11RenderTargetView *no_view = nullptr;
    g.context->OMSetRenderTargets(1, &no_view, nullptr);
    view->Release();
    target->Release();
    colour_staging->Release();
}

// Writes the rectangle of `from` at (left, top) into the same place of `want`.
static void paste(image &want, const image &from, UINT left, UINT top)
{
    for (UINT y = 0; y < from.height; ++y)
        memcpy(&want.texels[size_t(top + y) * want.width + left],
               &from.texels[size_t(y) * from.width], from.width);
}

static void run(gpu &g, DXGI_FORMAT format, const char *name, UINT width, UINT height)
{
    char label[128];
    const auto say = [&](const char *what) {
        snprintf(label, sizeof(label), "%s %ux%u %s", name, width, height, what);
        return label;
    };
    printf("=== %s %ux%u\n", name, width, height);
    image want(width, height, 3);
    D3D11_TEXTURE2D_DESC desc = {width, height, 1, 1, format, {1, 0}, D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE, 0, 0};
    const std::vector<BYTE> initial = want.rows(width + 40);
    const D3D11_SUBRESOURCE_DATA data = {initial.data(), width + 40, 0};
    ID3D11Texture2D *texture = nullptr;
    if (!ok(g.device->CreateTexture2D(&desc, &data, &texture), say("create with initial data")))
        return;
    compare(g, texture, format, want, say("initial data"));

    // The whole texture, rows further apart than they are wide.
    want = image(width, height, 71);
    const std::vector<BYTE> whole = want.rows(width + 20);
    g.context->UpdateSubresource(texture, 0, nullptr, whole.data(), width + 20, 0);
    compare(g, texture, format, want, say("whole update, source pitch width+20"));

    // A rectangle taken from a wider source.
    const UINT left = width > 1000 ? 100 : 5, top = height > 1000 ? 200 : 3;
    const UINT across = width > 1000 ? 1024 : 32, down = height > 1000 ? 1024 : 8;
    const image part(across, down, 139);
    const UINT part_pitch = across * 2 - 20;
    const std::vector<BYTE> rows = part.rows(part_pitch);
    const D3D11_BOX box = {left, top, 0, left + across, top + down, 1};
    g.context->UpdateSubresource(texture, 0, &box, rows.data(), part_pitch, 0);
    paste(want, part, left, top);
    compare(g, texture, format, want, say("rectangle update from a wider source"));

    // Through a staging texture: all of it, then a part of another.
    D3D11_TEXTURE2D_DESC staged = desc;
    staged.Usage = D3D11_USAGE_STAGING;
    staged.BindFlags = 0;
    staged.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ID3D11Texture2D *staging = nullptr;
    if (ok(g.device->CreateTexture2D(&staged, nullptr, &staging), say("create staging"))) {
        for (UINT round = 0; round < 2; ++round) {
            const image next(width, height, 191 + round * 17);
            D3D11_MAPPED_SUBRESOURCE mapped = {};
            if (!ok(g.context->Map(staging, 0, D3D11_MAP_WRITE, 0, &mapped), say("map staging")))
                break;
            for (UINT y = 0; y < height; ++y)
                memcpy(static_cast<BYTE *>(mapped.pData) + size_t(y) * mapped.RowPitch,
                       &next.texels[size_t(y) * width], width);
            g.context->Unmap(staging, 0);
            if (!round) {
                g.context->CopyResource(texture, staging);
                want = next;
                compare(g, texture, format, want, say("copy from staging"));
            } else {
                const D3D11_BOX from = {2, 1, 0, 2 + across, 1 + down, 1};
                g.context->CopySubresourceRegion(texture, 0, left, top, 0, staging, 0, &from);
                for (UINT y = 0; y < down; ++y)
                    memcpy(&want.texels[size_t(top + y) * width + left],
                           &next.texels[size_t(1 + y) * width + 2], across);
                compare(g, texture, format, want, say("rectangle copy from staging"));
            }
        }
        staging->Release();
    }
    texture->Release();
    ok(g.device->GetDeviceRemovedReason(), say("device still there"));
}

// A one-row update with source pitch 0, on its own device: an error the runtime
// gets back may remove it. One check per format: the device is there after the
// update and at the end, the readback works, every byte of the row arrived and
// no other byte changed. A failed create counts too.
static void zero_pitch(bool warp, DXGI_FORMAT format, const char *name, UINT texel_bytes)
{
    printf("=== zero pitch %s\n", name);
    gpu g = create_gpu(warp);
    const UINT width = 64, height = 16;
    std::vector<BYTE> before(width * height * texel_bytes, 0x11);
    std::vector<BYTE> row(width * texel_bytes);
    for (UINT i = 0; i < row.size(); ++i) row[i] = static_cast<BYTE>(0x80u + (i & 63u));
    const D3D11_TEXTURE2D_DESC desc = {width, height, 1, 1, format, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    const D3D11_SUBRESOURCE_DATA data = {before.data(), width * texel_bytes, 0};
    ID3D11Texture2D *texture = nullptr, *staging = nullptr;
    if (!ok(g.device->CreateTexture2D(&desc, &data, &texture), "zero pitch create")) return;
    const D3D11_BOX box = {0, 4, 0, width, 5, 1};
    const auto removed = [&](const char *when) {
        const HRESULT reason = g.device->GetDeviceRemovedReason();
        printf("zero_pitch %s removed_reason_%s=0x%08lx\n", name, when,
               static_cast<unsigned long>(reason));
        return reason;
    };
    removed("before_update");
    g.context->UpdateSubresource(texture, 0, &box, row.data(), 0, 0);
    removed("before_flush");
    g.context->Flush();
    const HRESULT after_update = removed("after_update");
    bool row_correct = false;
    D3D11_TEXTURE2D_DESC read = desc;
    read.Usage = D3D11_USAGE_STAGING;
    read.BindFlags = 0;
    read.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    const HRESULT made = g.device->CreateTexture2D(&read, nullptr, &staging);
    HRESULT mapped_status = made;
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (SUCCEEDED(made)) {
        g.context->CopyResource(staging, texture);
        mapped_status = g.context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
    }
    if (FAILED(mapped_status)) {
        printf("zero_pitch %s readback_failed=0x%08lx\n", name,
               static_cast<unsigned long>(mapped_status));
    } else {
        unsigned updated = 0, unchanged = 0, others_changed = 0;
        for (UINT y = 0; y < height; ++y) {
            const BYTE *got = static_cast<const BYTE *>(mapped.pData) + size_t(y) * mapped.RowPitch;
            for (UINT i = 0; i < width * texel_bytes; ++i) {
                if (y == 4) {
                    updated += got[i] == row[i];
                    unchanged += got[i] == 0x11;
                } else {
                    others_changed += got[i] != 0x11;
                }
            }
        }
        g.context->Unmap(staging, 0);
        printf("zero_pitch %s row_bytes_updated=%u unchanged=%u of %u other_bytes_changed=%u\n",
               name, updated, unchanged, width * texel_bytes, others_changed);
        row_correct = updated == width * texel_bytes && !others_changed;
    }
    const HRESULT at_end = removed("at_end");
    char label[64];
    snprintf(label, sizeof(label), "%s zero pitch one-row update", name);
    report(label, after_update == S_OK && at_end == S_OK && row_correct ? 0 : 1, 1);
}

static void render_target_answers(gpu &g)
{
    const DXGI_FORMAT formats[] = {DXGI_FORMAT_A8_UNORM, DXGI_FORMAT_R8_UNORM};
    for (DXGI_FORMAT format : formats) {
        const char *name = format == DXGI_FORMAT_R8_UNORM ? "R8" : "A8";
        UINT support = 0;
        const HRESULT status = g.device->CheckFormatSupport(format, &support);
        printf("format %s CheckFormatSupport hr=0x%08lx support=0x%08x texture2d=%u sample=%u "
               "render_target=%u\n", name, static_cast<unsigned long>(status), support,
               !!(support & D3D11_FORMAT_SUPPORT_TEXTURE2D),
               !!(support & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE),
               !!(support & D3D11_FORMAT_SUPPORT_RENDER_TARGET));
        const D3D11_TEXTURE2D_DESC desc = {64, 64, 1, 1, format, {1, 0}, D3D11_USAGE_DEFAULT,
            D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, 0};
        ID3D11Texture2D *texture = nullptr;
        const HRESULT created = g.device->CreateTexture2D(&desc, nullptr, &texture);
        printf("format %s create_with_render_target hr=0x%08lx removed_reason=0x%08lx\n", name,
               static_cast<unsigned long>(created),
               static_cast<unsigned long>(g.device->GetDeviceRemovedReason()));
        if (texture) texture->Release();
    }
}

static const char level_shader[] = R"(
Texture2D source : register(t0);
SamplerState point_sampler : register(s0);
cbuffer constants : register(b0) { float2 extent; float level; float unused; };
float4 ps(float4 position : SV_Position) : SV_Target
{
    return source.SampleLevel(point_sampler, position.xy / extent, level);
}
)";

using chain_image = std::vector<image>;

static chain_image make_chain(UINT width, UINT height, UINT salt)
{
    chain_image levels;
    for (UINT mip = 0;; ++mip) {
        const UINT w = width >> mip ? width >> mip : 1, h = height >> mip ? height >> mip : 1;
        levels.emplace_back(w, h, salt + mip * 29);
        if (w == 1 && h == 1) return levels;
    }
}

static D3D11_TEXTURE2D_DESC chain_desc(DXGI_FORMAT format, const chain_image &want,
                                       D3D11_USAGE usage, UINT bind, UINT access)
{
    return {want[0].width, want[0].height, UINT(want.size()), 1, format, {1, 0}, usage, bind,
        access, 0};
}

// The texels of one mapped level against `want`.
static size_t wrong_bytes(const D3D11_MAPPED_SUBRESOURCE &mapped, const image &want)
{
    size_t wrong = 0;
    for (UINT y = 0; y < want.height; ++y) {
        const BYTE *row = static_cast<const BYTE *>(mapped.pData) + size_t(y) * mapped.RowPitch;
        for (UINT x = 0; x < want.width; ++x)
            wrong += row[x] != want.texels[size_t(y) * want.width + x];
    }
    return wrong;
}

// Maps every level of a staging chain for reading.
static void read_chain(gpu &g, ID3D11Texture2D *staging, const chain_image &want,
                       const char *what)
{
    size_t wrong = 0, total = 0;
    for (UINT mip = 0; mip < want.size(); ++mip) {
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (!ok(g.context->Map(staging, mip, D3D11_MAP_READ, 0, &mapped), "MapStagingLevel"))
            return;
        const size_t level_wrong = wrong_bytes(mapped, want[mip]);
        g.context->Unmap(staging, mip);
        if (level_wrong) printf("  readback level %u wrong=%zu\n", mip, level_wrong);
        wrong += level_wrong;
        total += want[mip].texels.size();
    }
    char label[192];
    snprintf(label, sizeof(label), "%s, readback of %zu levels", what, want.size());
    report(label, wrong, total);
}

// Point-samples level `first + i` of the view as level i into an RGBA8 target
// and compares it with want[first + i].
static void sample_levels(gpu &g, ID3D11ShaderResourceView *source, DXGI_FORMAT format,
                          const chain_image &want, UINT first, ID3D11PixelShader *shader_level,
                          const char *what)
{
    size_t wrong = 0, total = 0;
    for (UINT mip = first; mip < want.size(); ++mip) {
        const image &level = want[mip];
        D3D11_TEXTURE2D_DESC desc = {level.width, level.height, 1, 1,
            DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET,
            0, 0};
        ID3D11Texture2D *target = nullptr, *colour_staging = nullptr;
        need(g.device->CreateTexture2D(&desc, nullptr, &target), "CreateTarget");
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        need(g.device->CreateTexture2D(&desc, nullptr, &colour_staging), "CreateColourStaging");
        ID3D11RenderTargetView *view = nullptr;
        need(g.device->CreateRenderTargetView(target, nullptr, &view), "CreateRTV");
        const float clear[4] = {0.2f, 0.4f, 0.6f, 0.8f};
        g.context->ClearRenderTargetView(view, clear);
        const D3D11_VIEWPORT viewport = {0, 0, float(level.width), float(level.height), 0, 1};
        const float values[4] = {float(level.width), float(level.height), float(mip - first), 0};
        g.context->UpdateSubresource(g.constants, 0, nullptr, values, 0, 0);
        g.context->OMSetRenderTargets(1, &view, nullptr);
        g.context->RSSetViewports(1, &viewport);
        g.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        g.context->VSSetShader(g.vertex, nullptr, 0);
        g.context->PSSetShader(shader_level, nullptr, 0);
        g.context->PSSetSamplers(0, 1, &g.sampler);
        g.context->PSSetConstantBuffers(0, 1, &g.constants);
        g.context->PSSetShaderResources(0, 1, &source);
        g.context->Draw(3, 0);
        ID3D11ShaderResourceView *none = nullptr;
        g.context->PSSetShaderResources(0, 1, &none);
        g.context->CopyResource(colour_staging, target);
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        size_t level_wrong = level.texels.size();
        if (ok(g.context->Map(colour_staging, 0, D3D11_MAP_READ, 0, &mapped), "MapColour")) {
            level_wrong = 0;
            for (UINT y = 0; y < level.height; ++y) {
                const BYTE *row = static_cast<const BYTE *>(mapped.pData) + size_t(y) * mapped.RowPitch;
                for (UINT x = 0; x < level.width; ++x) {
                    const BYTE t = level.texels[size_t(y) * level.width + x];
                    const BYTE expected[4] = {
                        BYTE(format == DXGI_FORMAT_R8_UNORM ? t : 0), 0, 0,
                        BYTE(format == DXGI_FORMAT_R8_UNORM ? 255 : t)};
                    level_wrong += memcmp(row + 4u * x, expected, 4) != 0;
                }
            }
            g.context->Unmap(colour_staging, 0);
        }
        if (level_wrong) printf("  sampled level %u wrong=%zu\n", mip, level_wrong);
        wrong += level_wrong;
        total += level.texels.size();
        ID3D11RenderTargetView *no_view = nullptr;
        g.context->OMSetRenderTargets(1, &no_view, nullptr);
        view->Release();
        target->Release();
        colour_staging->Release();
    }
    char label[192];
    snprintf(label, sizeof(label), "%s, %zu levels sampled", what, want.size() - first);
    report(label, wrong, total);
}

// Readback through a new staging chain, then every level sampled.
static void compare_chain(gpu &g, ID3D11Texture2D *texture, DXGI_FORMAT format,
                          const chain_image &want, ID3D11PixelShader *shader_level,
                          const char *what)
{
    const D3D11_TEXTURE2D_DESC desc = chain_desc(format, want, D3D11_USAGE_STAGING, 0,
        D3D11_CPU_ACCESS_READ);
    ID3D11Texture2D *staging = nullptr;
    if (ok(g.device->CreateTexture2D(&desc, nullptr, &staging), "CreateStagingChain")) {
        g.context->CopyResource(staging, texture);
        read_chain(g, staging, want, what);
        staging->Release();
    }
    ID3D11ShaderResourceView *source = nullptr;
    if (ok(g.device->CreateShaderResourceView(texture, nullptr, &source), "CreateSRV")) {
        sample_levels(g, source, format, want, 0, shader_level, what);
        source->Release();
    }
}

static void run_chain(gpu &g, DXGI_FORMAT format, const char *name, UINT width, UINT height,
                      ID3D11PixelShader *shader_level)
{
    char label[160];
    const auto say = [&](const char *what) {
        snprintf(label, sizeof(label), "%s %ux%u chain, %s", name, width, height, what);
        return label;
    };
    chain_image want = make_chain(width, height, 3);
    const UINT levels = UINT(want.size());
    printf("=== %s %ux%u, %u levels\n", name, width, height, levels);

    // Initial data: every level's rows three bytes further apart than they are wide.
    std::vector<std::vector<BYTE>> rows;
    std::vector<D3D11_SUBRESOURCE_DATA> data;
    for (const image &level : want) rows.push_back(level.rows(level.width + 3));
    for (UINT mip = 0; mip < levels; ++mip)
        data.push_back({rows[mip].data(), want[mip].width + 3, 0});

    const D3D11_TEXTURE2D_DESC fixed = chain_desc(format, want, D3D11_USAGE_IMMUTABLE,
        D3D11_BIND_SHADER_RESOURCE, 0);
    ID3D11Texture2D *immutable = nullptr;
    if (ok(g.device->CreateTexture2D(&fixed, data.data(), &immutable), say("create immutable"))) {
        compare_chain(g, immutable, format, want, shader_level, say("immutable"));
        immutable->Release();
    }

    const D3D11_TEXTURE2D_DESC desc = chain_desc(format, want, D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE, 0);
    ID3D11Texture2D *texture = nullptr;
    if (!ok(g.device->CreateTexture2D(&desc, data.data(), &texture),
            say("create with initial data")))
        return;
    compare_chain(g, texture, format, want, shader_level, say("initial data"));

    // A rectangle in each of levels 1 and 2, from a wider source.
    for (UINT mip = 1; mip < 3; ++mip) {
        const UINT across = want[mip].width / 2, down = want[mip].height / 2;
        const image part(across, down, 139 + mip * 17);
        const std::vector<BYTE> source = part.rows(across + 13);
        const D3D11_BOX box = {3, 1, 0, 3 + across, 1 + down, 1};
        g.context->UpdateSubresource(texture, mip, &box, source.data(), across + 13, 0);
        paste(want[mip], part, 3, 1);
    }
    compare_chain(g, texture, format, want, shader_level,
                  say("rectangle updates of levels 1 and 2"));

    // The whole of level 0.
    want[0] = image(width, height, 71);
    const std::vector<BYTE> whole = want[0].rows(width + 20);
    g.context->UpdateSubresource(texture, 0, nullptr, whole.data(), width + 20, 0);
    compare_chain(g, texture, format, want, shader_level, say("whole update of level 0"));

    // A mapped staging chain, copied whole to a second one and to the texture.
    chain_image next = make_chain(width, height, 191);
    const D3D11_TEXTURE2D_DESC staged = chain_desc(format, want, D3D11_USAGE_STAGING, 0,
        D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE);
    ID3D11Texture2D *staging = nullptr, *second = nullptr;
    if (!ok(g.device->CreateTexture2D(&staged, nullptr, &staging), say("create staging")) ||
        !ok(g.device->CreateTexture2D(&staged, nullptr, &second), say("create second staging")))
        return;
    for (UINT mip = 0; mip < levels; ++mip) {
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (!ok(g.context->Map(staging, mip, D3D11_MAP_WRITE, 0, &mapped), say("map to write")))
            return;
        for (UINT y = 0; y < next[mip].height; ++y)
            memcpy(static_cast<BYTE *>(mapped.pData) + size_t(y) * mapped.RowPitch,
                   &next[mip].texels[size_t(y) * next[mip].width], next[mip].width);
        g.context->Unmap(staging, mip);
    }
    g.context->CopyResource(second, staging);
    read_chain(g, second, next, say("staging to staging"));
    g.context->CopyResource(texture, staging);
    want = next;
    compare_chain(g, texture, format, want, shader_level, say("copy from staging"));

    // One level at a time: a rectangle of staging level 1 into level 1, and all
    // of staging level 2 into level 2.
    next = make_chain(width, height, 107);
    const D3D11_TEXTURE2D_DESC source_desc = chain_desc(format, next, D3D11_USAGE_STAGING, 0,
        D3D11_CPU_ACCESS_WRITE);
    std::vector<std::vector<BYTE>> next_rows;
    std::vector<D3D11_SUBRESOURCE_DATA> next_data;
    for (const image &level : next) next_rows.push_back(level.rows(level.width + 3));
    for (UINT mip = 0; mip < levels; ++mip)
        next_data.push_back({next_rows[mip].data(), next[mip].width + 3, 0});
    ID3D11Texture2D *filled = nullptr;
    if (ok(g.device->CreateTexture2D(&source_desc, next_data.data(), &filled),
           say("create staging with initial data"))) {
        const UINT across = want[1].width / 2, down = want[1].height / 2;
        const D3D11_BOX from = {2, 1, 0, 2 + across, 1 + down, 1};
        g.context->CopySubresourceRegion(texture, 1, 5, 2, 0, filled, 1, &from);
        for (UINT y = 0; y < down; ++y)
            memcpy(&want[1].texels[size_t(2 + y) * want[1].width + 5],
                   &next[1].texels[size_t(1 + y) * next[1].width + 2], across);
        g.context->CopySubresourceRegion(texture, 2, 0, 0, 0, filled, 2, nullptr);
        want[2] = next[2];
        compare_chain(g, texture, format, want, shader_level, say("one-level copies"));
        filled->Release();
    }

    // A view of levels 2 and up: its level 0 is the texture's level 2.
    D3D11_SHADER_RESOURCE_VIEW_DESC from_two = {};
    from_two.Format = format;
    from_two.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    from_two.Texture2D.MostDetailedMip = 2;
    from_two.Texture2D.MipLevels = levels - 2;
    ID3D11ShaderResourceView *view = nullptr;
    if (ok(g.device->CreateShaderResourceView(texture, &from_two, &view), say("view from 2"))) {
        sample_levels(g, view, format, want, 2, shader_level, say("view from level 2"));
        view->Release();
    }
    staging->Release();
    second->Release();
    texture->Release();
    ok(g.device->GetDeviceRemovedReason(), say("device still there"));
}

static int mip_chains(bool warp)
{
    gpu g = create_gpu(warp);
    ID3DBlob *code = nullptr;
    need(D3DCompile(level_shader, sizeof(level_shader) - 1, nullptr, nullptr, nullptr, "ps",
        "ps_4_0", 0, 0, &code, nullptr), "D3DCompile");
    ID3D11PixelShader *shader_level = nullptr;
    need(g.device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
        &shader_level), "CreatePixelShader");
    code->Release();
    const struct { DXGI_FORMAT format; const char *name; } formats[] = {
        {DXGI_FORMAT_A8_UNORM, "A8"}, {DXGI_FORMAT_R8_UNORM, "R8"}};
    const UINT sizes[][2] = {{64, 32}, {300, 12}, {1024, 1024}};
    for (const auto &f : formats)
        for (const auto &size : sizes)
            run_chain(g, f.format, f.name, size[0], size[1], shader_level);
    ok(g.device->GetDeviceRemovedReason(), "device still there at the end");
    printf("%s checks=%u failures=%u\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}

int main(int argc, char **argv)
{
    bool warp = false, mips = false;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--warp")) warp = true;
        else if (!strcmp(argv[i], "--mips")) mips = true;
        else return 2;
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (mips) return mip_chains(warp);
    gpu g = create_gpu(warp);
    const struct { DXGI_FORMAT format; const char *name; } formats[] = {
        {DXGI_FORMAT_A8_UNORM, "A8"}, {DXGI_FORMAT_R8_UNORM, "R8"}};
    for (const auto &f : formats) {
        run(g, f.format, f.name, 64, 16);
        run(g, f.format, f.name, 2048, 2048);
    }
    const unsigned judged = failures;
    render_target_answers(g);
    zero_pitch(warp, DXGI_FORMAT_R8G8B8A8_UNORM, "RGBA8-control", 4);
    zero_pitch(warp, DXGI_FORMAT_A8_UNORM, "A8", 1);
    zero_pitch(warp, DXGI_FORMAT_R8_UNORM, "R8", 1);
    // render_target_answers() counts nothing: its lines are only recorded.
    printf("%s checks=%u failures=%u (of them before the zero-pitch cases: %u)\n",
           failures ? "FAIL" : "PASS", checks, failures, judged);
    return failures ? 1 : 0;
}
