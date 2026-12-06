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
// --filter runs filtered sampling of A8 and R8 chains (card #278) on both
// adapters in one process and compares every target pixel: bilinear and
// trilinear at fixed levels, and trilinear with the level chosen from
// derivatives. A channel may differ by 2 (filtering weights are not exact);
// the largest difference and the pixels above 1 are printed. Anisotropic 2x to
// 16x, on a chain and on a single level, is judged against the vGPU's own RGBA8
// sampling of the same bytes (card #302; see anisotropic()). It then copies a
// sampled chain to another one and a part of one level into a single-level
// texture and into another chain; these are compared byte for byte.
//
// Usage: test_d3d11_byte_textures [--warp] [--mips | --filter]
// Also recorded, not judged: what the adapter answers when A8_UNORM or
// R8_UNORM is asked for as a render target.
// Exit 0: every judged step correct. 1: a call failed, a texel differed or a
// zero-pitch case failed. 2: setup failure.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "native_harness/d3d.h"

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
    if (!ok(status, what)) {
        probe_result(stdout, "setup", false);
        std::exit(probe_finish(stdout, 2));
    }
}

struct gpu {
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    ID3D11VertexShader *vertex = nullptr;
    ID3D11PixelShader *pixel = nullptr;
    ID3D11SamplerState *sampler = nullptr;
    ID3D11Buffer *constants = nullptr;
};

static gpu create_gpu(probe_adapter adapter)
{
    gpu g;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0};
    const HRESULT status = probe_d3d11_create(adapter, 0, levels, ARRAYSIZE(levels),
        &g.device, &g.context);
    if (FAILED(status)) {
        fprintf(stderr, "D3D11CreateDevice failed hr=0x%08lx\n", static_cast<unsigned long>(status));
        probe_result(stdout, "device creation", false);
        std::exit(probe_finish(stdout, 2));
    }
    printf("feature level 0x%x\n", g.device->GetFeatureLevel());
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

static void drain(const gpu &g)
{
    if (SUCCEEDED(g.device->GetDeviceRemovedReason()))
        need(probe_d3d11_drain(g.device, g.context, 5000), "drain");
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
static void zero_pitch(probe_adapter adapter, DXGI_FORMAT format, const char *name, UINT texel_bytes)
{
    printf("=== zero pitch %s\n", name);
    gpu g = create_gpu(adapter);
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
    drain(g);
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

static int mip_chains(probe_adapter adapter)
{
    gpu g = create_gpu(adapter);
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
    drain(g);
    ok(g.device->GetDeviceRemovedReason(), "device still there at the end");
    printf("%s checks=%u failures=%u\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}

static const char array_shader[] = R"(
Texture2DArray source : register(t0);
SamplerState point_sampler : register(s0);
cbuffer constants : register(b0) { float2 extent; float slice; float unused; };
float4 ps(float4 position : SV_Position) : SV_Target
{
    return source.SampleLevel(point_sampler, float3(position.xy / extent, slice), 0);
}
)";

static HRESULT array_hr(const char *operation, HRESULT hr)
{
    printf("%s hr=0x%08lx\n", operation, static_cast<unsigned long>(hr));
    return hr;
}

static void array_void(gpu &g, const char *operation)
{
    printf("%s returns void\n", operation);
    drain(g);
    ok(array_hr("GetDeviceRemovedReason", g.device->GetDeviceRemovedReason()), operation);
}

static HRESULT array_create(gpu &g, const char *name, const D3D11_TEXTURE2D_DESC &d,
                           const D3D11_SUBRESOURCE_DATA *data, ID3D11Texture2D **texture)
{
    printf("%s format=%u width=%u height=%u mips=%u slices=%u samples=%u quality=%u "
           "usage=%u bind=0x%x cpu=0x%x misc=0x%x initial=%u\n",
           name, unsigned(d.Format), d.Width, d.Height, d.MipLevels, d.ArraySize,
           d.SampleDesc.Count, d.SampleDesc.Quality, unsigned(d.Usage), d.BindFlags,
           d.CPUAccessFlags, d.MiscFlags, data ? d.ArraySize : 0);
    if (data)
        for (UINT i = 0; i < d.ArraySize; ++i)
            printf("initial subresource=%u row_pitch=%u slice_pitch=%u\n",
                   i, data[i].SysMemPitch, data[i].SysMemSlicePitch);
    return array_hr("CreateTexture2D", g.device->CreateTexture2D(&d, data, texture));
}

static size_t array_wrong_bytes(const BYTE *data, UINT pitch, const image &want,
                               UINT slice, UINT channels, bool red)
{
    size_t wrong = 0;
    for (UINT y = 0; y < want.height; ++y) {
        const BYTE *row = data + size_t(y) * pitch;
        for (UINT x = 0; x < want.width; ++x) {
            const BYTE texel = want.texels[size_t(y) * want.width + x];
            const BYTE rgba[] = {BYTE(red ? texel : 0), 0, 0, BYTE(red ? 255 : texel)};
            const BYTE *expected = channels == 1 ? &texel : rgba;
            for (UINT channel = 0; channel < channels; ++channel) {
                const BYTE actual = row[size_t(x) * channels + channel];
                if (actual == expected[channel]) continue;
                printf("mismatch slice=%u x=%u y=%u channel=%u expected=%u actual=%u\n",
                       slice, x, y, channel, expected[channel], actual);
                ++wrong;
            }
        }
    }
    return wrong;
}

static bool array_map(gpu &g, ID3D11Texture2D *texture, UINT subresource, D3D11_MAP mode,
                      D3D11_MAPPED_SUBRESOURCE &mapped)
{
    printf("Map subresource=%u mode=%u\n", subresource, unsigned(mode));
    const HRESULT hr = array_hr("Map", g.context->Map(texture, subresource, mode, 0, &mapped));
    if (FAILED(hr)) return ok(hr, "Map");
    printf("Map row_pitch=%u depth_pitch=%u\n", mapped.RowPitch, mapped.DepthPitch);
    return true;
}

static bool array_write(gpu &g, ID3D11Texture2D *texture, UINT subresource, D3D11_MAP mode,
                        const image &want)
{
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (!array_map(g, texture, subresource, mode, mapped)) return false;
    for (UINT y = 0; y < want.height; ++y)
        memcpy(static_cast<BYTE *>(mapped.pData) + size_t(y) * mapped.RowPitch,
               &want.texels[size_t(y) * want.width], want.width);
    g.context->Unmap(texture, subresource);
    return true;
}

static void array_read(gpu &g, ID3D11Texture2D *texture, UINT subresource, UINT slice,
                       const image &want, UINT channels, bool red)
{
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (!array_map(g, texture, subresource, D3D11_MAP_READ, mapped)) return;
    printf("readback slice=%u channels=%u\n", slice, channels);
    const size_t wrong = array_wrong_bytes(static_cast<const BYTE *>(mapped.pData),
        mapped.RowPitch, want, slice, channels, red);
    g.context->Unmap(texture, subresource);
    report("array byte readback", wrong, want.texels.size() * channels);
}

using Microsoft::WRL::ComPtr;

static void array_sample(gpu &g, ID3D11Texture2D *texture, DXGI_FORMAT format,
                         const image *want, UINT first, UINT count, ID3D11PixelShader *array_ps)
{
    D3D11_SHADER_RESOURCE_VIEW_DESC desc = {};
    desc.Format = format;
    if (array_ps) {
        desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        desc.Texture2DArray = {0, 1, first, count};
    } else {
        desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        desc.Texture2D = {0, 1};
    }
    printf("SRV format=%u dimension=%u mip_first=0 mip_count=1 slice_first=%u slice_count=%u\n",
           unsigned(format), unsigned(desc.ViewDimension), first, count);
    ComPtr<ID3D11ShaderResourceView> source;
    if (!ok(array_hr("CreateShaderResourceView",
        g.device->CreateShaderResourceView(texture, &desc, source.GetAddressOf())), "Create SRV"))
        return;

    D3D11_TEXTURE2D_DESC output = {64, 64, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    ComPtr<ID3D11Texture2D> target, staging;
    ComPtr<ID3D11RenderTargetView> view;
    if (!ok(array_create(g, "RGBA8 draw target", output, nullptr, target.GetAddressOf()),
            "Create draw target") ||
        !ok(array_hr("CreateRenderTargetView",
            g.device->CreateRenderTargetView(target.Get(), nullptr, view.GetAddressOf())),
            "Create RTV"))
        return;
    output.Usage = D3D11_USAGE_STAGING;
    output.BindFlags = 0;
    output.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (!ok(array_create(g, "RGBA8 readback", output, nullptr, staging.GetAddressOf()),
            "Create draw readback"))
        return;

    const D3D11_VIEWPORT viewport = {0, 0, 64, 64, 0, 1};
    g.context->RSSetViewports(1, &viewport);
    g.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g.context->VSSetShader(g.vertex, nullptr, 0);
    g.context->PSSetShader(array_ps ? array_ps : g.pixel, nullptr, 0);
    g.context->PSSetSamplers(0, 1, &g.sampler);
    g.context->PSSetConstantBuffers(0, 1, &g.constants);
    g.context->PSSetShaderResources(0, 1, source.GetAddressOf());
    for (UINT i = 0; i < count; ++i) {
        printf("Draw vertices=3 resource_slice=%u view_slice=%u\n", first + i, i);
        const float clear[] = {0.2f, 0.4f, 0.6f, 0.8f};
        g.context->ClearRenderTargetView(view.Get(), clear);
        const float constants[] = {64, 64, float(i), 0};
        g.context->UpdateSubresource(g.constants, 0, nullptr, constants, 0, 0);
        g.context->OMSetRenderTargets(1, view.GetAddressOf(), nullptr);
        g.context->Draw(3, 0);
        array_void(g, "Draw");
        g.context->OMSetRenderTargets(0, nullptr, nullptr);
        g.context->CopyResource(staging.Get(), target.Get());
        array_void(g, "CopyResource RGBA8 draw readback");
        array_read(g, staging.Get(), 0, first + i, want[first + i], 4,
                   format == DXGI_FORMAT_R8_UNORM);
    }
    ID3D11ShaderResourceView *none = nullptr;
    g.context->PSSetShaderResources(0, 1, &none);
}

static void array_srv_case(gpu &g, DXGI_FORMAT format, D3D11_USAGE usage,
                           ID3D11PixelShader *array_ps)
{
    image want[] = {{64, 64, 17}, {64, 64, 139}};
    const auto first = want[0].rows(80), second = want[1].rows(96);
    const D3D11_SUBRESOURCE_DATA data[] = {{first.data(), 80, 0}, {second.data(), 96, 0}};
    const D3D11_TEXTURE2D_DESC desc = {64, 64, 1, 2, format, {1, 0}, usage,
        D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ComPtr<ID3D11Texture2D> texture;
    if (!ok(array_create(g, "legal array SRV source", desc, data, texture.GetAddressOf()),
            "Create legal SRV array"))
        return;
    if (usage == D3D11_USAGE_DEFAULT) {
        const D3D11_BOX box = {11, 19, 0, 34, 36, 1};
        const image rectangle(box.right - box.left, box.bottom - box.top, 203);
        const auto upload = rectangle.rows(32);
        const UINT subresource = D3D11CalcSubresource(0, 0, desc.MipLevels);
        printf("UpdateSubresource index=%u box=%u,%u,%u,%u,%u,%u row_pitch=32 depth_pitch=0\n",
               subresource, box.left, box.top, box.front, box.right, box.bottom, box.back);
        g.context->UpdateSubresource(texture.Get(), subresource, &box, upload.data(), 32, 0);
        array_void(g, "UpdateSubresource rectangle");
        paste(want[0], rectangle, box.left, box.top);
    }
    if (!array_ps) {
        puts("array sampling unavailable after array pixel shader setup failure");
        return;
    }
    array_sample(g, texture.Get(), format, want, 0, 2, array_ps);
    array_sample(g, texture.Get(), format, want, 1, 1, array_ps);
}

static void array_staging_case(gpu &g, DXGI_FORMAT format)
{
    const image want[] = {{64, 64, 31}, {64, 64, 151}};
    D3D11_TEXTURE2D_DESC desc = {64, 64, 1, 2, format, {1, 0}, D3D11_USAGE_STAGING,
        0, D3D11_CPU_ACCESS_WRITE, 0};
    ComPtr<ID3D11Texture2D> source, readback;
    if (!ok(array_create(g, "legal staging upload array", desc, nullptr, source.GetAddressOf()),
            "Create staging upload array"))
        return;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (!ok(array_create(g, "legal staging readback array", desc, nullptr, readback.GetAddressOf()),
            "Create staging readback array"))
        return;
    for (UINT i = 0; i < desc.ArraySize; ++i)
        if (!array_write(g, source.Get(), i, D3D11_MAP_WRITE, want[i])) return;
    g.context->CopyResource(readback.Get(), source.Get());
    array_void(g, "CopyResource staging array");
    for (UINT i = 0; i < desc.ArraySize; ++i)
        array_read(g, readback.Get(), i, i, want[i], 1, false);
}

static void array_dynamic_case(gpu &g, DXGI_FORMAT format)
{
    // D3D11_USAGE_DYNAMIC shader inputs are limited to a single subresource.
    D3D11_TEXTURE2D_DESC desc = {64, 64, 1, 2, format, {1, 0}, D3D11_USAGE_DYNAMIC,
        D3D11_BIND_SHADER_RESOURCE, D3D11_CPU_ACCESS_WRITE, 0};
    ComPtr<ID3D11Texture2D> rejected, texture;
    const HRESULT hr = array_create(g, "illegal dynamic SRV array", desc, nullptr,
                                   rejected.GetAddressOf());
    printf("descriptor_control result=%s\n", FAILED(hr) ? "refused" : "unexpected_acceptance");
    if (SUCCEEDED(hr)) ++failures;

    desc.ArraySize = 1;
    const image want(64, 64, 73);
    if (ok(array_create(g, "legal single-slice dynamic control", desc, nullptr,
                        texture.GetAddressOf()), "Create dynamic control") &&
        array_write(g, texture.Get(), 0, D3D11_MAP_WRITE_DISCARD, want))
        array_sample(g, texture.Get(), format, &want, 0, 1, nullptr);
}

static int array_usage(probe_adapter adapter)
{
    const char *backend = adapter == PROBE_OURS ? "NVIDIA Open Source vGPU" :
        adapter == PROBE_WARP ? "WARP" : "Microsoft Basic Render Driver";
    gpu g = create_gpu(adapter);
    printf("array_usage backend=%s\n", backend);
    if (adapter != PROBE_OURS) {
        WCHAR path[MAX_PATH + 1] = {};
        const HMODULE module = GetModuleHandleW(L"d3d10warp.dll");
        const DWORD length = module ? GetModuleFileNameW(module, path, MAX_PATH) : 0;
        printf("LoadedWarpModule=%ls\n", length && length < MAX_PATH ? path : L"<unavailable>");
    }

    ComPtr<ID3DBlob> code;
    ComPtr<ID3D11PixelShader> pixel;
    if (ok(array_hr("D3DCompile array PS", D3DCompile(array_shader, sizeof(array_shader) - 1,
            nullptr, nullptr, nullptr, "ps", "ps_4_0", 0, 0, code.GetAddressOf(), nullptr)),
            "Compile array PS"))
        ok(array_hr("CreatePixelShader array PS", g.device->CreatePixelShader(
            code->GetBufferPointer(), code->GetBufferSize(), nullptr, pixel.GetAddressOf())),
            "Create array PS");

    unsigned cases = 0;
    for (const DXGI_FORMAT format : {DXGI_FORMAT_A8_UNORM, DXGI_FORMAT_R8_UNORM}) {
        UINT flags = 0;
        const HRESULT hr = g.device->CheckFormatSupport(format, &flags);
        printf("CheckFormatSupport format=%u flags=0x%08x hr=0x%08lx\n",
               unsigned(format), flags, static_cast<unsigned long>(hr));
        ok(hr, "CheckFormatSupport");
        array_srv_case(g, format, D3D11_USAGE_IMMUTABLE, pixel.Get());
        array_srv_case(g, format, D3D11_USAGE_DEFAULT, pixel.Get());
        array_staging_case(g, format);
        array_dynamic_case(g, format);
        cases += 5;
    }
    drain(g);
    ok(array_hr("GetDeviceRemovedReason", g.device->GetDeviceRemovedReason()), "Device at end");
    const int result = failures ? 1 : 0;
    printf("%s array_usage cases_attempted=%u legal_arrays=6 legal_dynamic_controls=2 "
           "illegal_descriptor_controls=2 byte_checks=%u failures=%u exit=%d\n",
           result ? "FAIL" : "PASS", cases, checks, failures, result);
    return result;
}

static const char filter_shader[] = R"(
Texture2D source : register(t0);
SamplerState filter_sampler : register(s0);
cbuffer constants : register(b0) { float2 extent; float level; float derivatives; };
float4 ps(float4 position : SV_Position) : SV_Target
{
    float2 uv = position.xy / extent;
    if (derivatives > 0.5)
        return source.Sample(filter_sampler, uv);
    return source.SampleLevel(filter_sampler, uv, level);
}
)";

struct sampling {
    const char *name;
    D3D11_FILTER filter;
    UINT anisotropy;
    float level;
    bool derivatives;
    UINT width, height;
};

// Draws the whole of a chain's view into a width x height target through one
// sampler, and returns its RGBA8 pixels; empty if anything failed.
static std::vector<BYTE> filtered(gpu &g, ID3D11ShaderResourceView *source,
                                  ID3D11PixelShader *pixel, const sampling &how)
{
    std::vector<BYTE> out;
    D3D11_TEXTURE2D_DESC desc = {how.width, how.height, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM,
        {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    ID3D11Texture2D *target = nullptr, *staging = nullptr;
    need(g.device->CreateTexture2D(&desc, nullptr, &target), "CreateTarget");
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    need(g.device->CreateTexture2D(&desc, nullptr, &staging), "CreateStaging");
    ID3D11RenderTargetView *view = nullptr;
    need(g.device->CreateRenderTargetView(target, nullptr, &view), "CreateRTV");
    const D3D11_SAMPLER_DESC sampler_desc = {how.filter, D3D11_TEXTURE_ADDRESS_CLAMP,
        D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, 0, how.anisotropy,
        D3D11_COMPARISON_NEVER, {0, 0, 0, 0}, 0, D3D11_FLOAT32_MAX};
    ID3D11SamplerState *sampler = nullptr;
    if (ok(g.device->CreateSamplerState(&sampler_desc, &sampler), "CreateSamplerState")) {
        const float clear[4] = {0.2f, 0.4f, 0.6f, 0.8f};
        g.context->ClearRenderTargetView(view, clear);
        const D3D11_VIEWPORT viewport = {0, 0, float(how.width), float(how.height), 0, 1};
        const float values[4] = {float(how.width), float(how.height), how.level,
            how.derivatives ? 1.0f : 0.0f};
        g.context->UpdateSubresource(g.constants, 0, nullptr, values, 0, 0);
        g.context->OMSetRenderTargets(1, &view, nullptr);
        g.context->RSSetViewports(1, &viewport);
        g.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        g.context->VSSetShader(g.vertex, nullptr, 0);
        g.context->PSSetShader(pixel, nullptr, 0);
        g.context->PSSetSamplers(0, 1, &sampler);
        g.context->PSSetConstantBuffers(0, 1, &g.constants);
        g.context->PSSetShaderResources(0, 1, &source);
        g.context->Draw(3, 0);
        ID3D11ShaderResourceView *none = nullptr;
        g.context->PSSetShaderResources(0, 1, &none);
        g.context->CopyResource(staging, target);
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (ok(g.context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped), "MapTarget")) {
            for (UINT y = 0; y < how.height; ++y) {
                const BYTE *row = static_cast<const BYTE *>(mapped.pData) + size_t(y) * mapped.RowPitch;
                out.insert(out.end(), row, row + 4u * how.width);
            }
            g.context->Unmap(staging, 0);
        }
        sampler->Release();
    }
    ID3D11RenderTargetView *no_view = nullptr;
    g.context->OMSetRenderTargets(1, &no_view, nullptr);
    view->Release();
    target->Release();
    staging->Release();
    return out;
}

// Both adapters' targets for one case, channel by channel.
static void compare_filtered(const char *what, const std::vector<BYTE> &ours,
                             const std::vector<BYTE> &warp, DXGI_FORMAT format)
{
    ++checks;
    if (ours.empty() || ours.size() != warp.size()) {
        printf("check %s: no picture (vGPU %zu bytes, WARP %zu)\n", what, ours.size(),
               warp.size());
        ++failures;
        return;
    }
    size_t above_one = 0, above_two = 0, varied = 0;
    unsigned largest = 0;
    const UINT channel = format == DXGI_FORMAT_R8_UNORM ? 0 : 3;
    for (size_t pixel = 0; pixel < ours.size() / 4; ++pixel) {
        unsigned worst = 0;
        for (UINT c = 0; c < 4; ++c) {
            const unsigned d = unsigned(abs(int(ours[4 * pixel + c]) - int(warp[4 * pixel + c])));
            if (d > worst) worst = d;
        }
        if (worst > largest) largest = worst;
        above_one += worst > 1;
        above_two += worst > 2;
        // The sampled channel must vary, or the picture would prove nothing.
        varied += warp[4 * pixel + channel] != warp[channel];
    }
    printf("check %s: largest difference %u, pixels above 1: %zu, above 2: %zu of %zu "
           "(%zu WARP pixels differ from its first)\n", what, largest, above_one, above_two,
           ours.size() / 4, varied);
    if (above_two) {
        // Whether the vGPU drew at all: how much of its picture is still the clear.
        const BYTE clear[4] = {51, 102, 153, 204};
        size_t untouched = 0;
        for (size_t pixel = 0; pixel < ours.size() / 4; ++pixel)
            untouched += !memcmp(&ours[4 * pixel], clear, 4);
        printf("  %s: %zu of %zu vGPU pixels still hold the clear colour\n", what, untouched,
               ours.size() / 4);
    }
    if (above_two || !varied) ++failures;
}

// The bytes of every level of `texture`, through a staging copy of the same shape.
static bool read_levels(gpu &g, ID3D11Texture2D *texture, std::vector<std::vector<BYTE>> &out)
{
    D3D11_TEXTURE2D_DESC desc;
    texture->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *staging = nullptr;
    if (!ok(g.device->CreateTexture2D(&desc, nullptr, &staging), "CreateReadStaging"))
        return false;
    g.context->CopyResource(staging, texture);
    out.clear();
    for (UINT mip = 0; mip < desc.MipLevels; ++mip) {
        const UINT w = desc.Width >> mip ? desc.Width >> mip : 1;
        const UINT h = desc.Height >> mip ? desc.Height >> mip : 1;
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (!ok(g.context->Map(staging, mip, D3D11_MAP_READ, 0, &mapped), "MapLevel")) break;
        std::vector<BYTE> level;
        for (UINT y = 0; y < h; ++y) {
            const BYTE *row = static_cast<const BYTE *>(mapped.pData) + size_t(y) * mapped.RowPitch;
            level.insert(level.end(), row, row + w);
        }
        g.context->Unmap(staging, mip);
        out.push_back(level);
    }
    staging->Release();
    return out.size() == desc.MipLevels;
}

static ID3D11Texture2D *chain_texture(gpu &g, DXGI_FORMAT format, const chain_image &want)
{
    std::vector<D3D11_SUBRESOURCE_DATA> data;
    for (const image &level : want) data.push_back({level.texels.data(), level.width, 0});
    const D3D11_TEXTURE2D_DESC desc = chain_desc(format, want, D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE, 0);
    ID3D11Texture2D *texture = nullptr;
    ok(g.device->CreateTexture2D(&desc, data.data(), &texture), "CreateChain");
    return texture;
}

// Chain to chain, a part of one level into a single-level texture, and a part of
// one level into another chain's level.
static bool copies(gpu &g, DXGI_FORMAT format, std::vector<std::vector<BYTE>> &result)
{
    const chain_image first = make_chain(64, 64, 11), second = make_chain(64, 64, 157);
    ID3D11Texture2D *from = chain_texture(g, format, first);
    ID3D11Texture2D *to = chain_texture(g, format, second);
    ID3D11Texture2D *parts = chain_texture(g, format, second);
    const chain_image flat = {image(64, 64, 201)};
    ID3D11Texture2D *single = chain_texture(g, format, flat);
    if (!from || !to || !parts || !single) return false;
    g.context->CopyResource(to, from);
    const D3D11_BOX box = {3, 2, 0, 27, 21, 1};  // of level 1, which is 32x32
    g.context->CopySubresourceRegion(single, 0, 9, 30, 0, from, 1, &box);
    const D3D11_BOX small = {1, 2, 0, 13, 11, 1};  // of level 2, which is 16x16
    g.context->CopySubresourceRegion(parts, 1, 5, 4, 0, from, 2, &small);
    bool good = true;
    result.clear();
    for (ID3D11Texture2D *texture : {to, single, parts}) {
        std::vector<std::vector<BYTE>> levels;
        good = read_levels(g, texture, levels) && good;
        result.insert(result.end(), levels.begin(), levels.end());
    }
    from->Release();
    to->Release();
    parts->Release();
    single->Release();
    return good;
}

// An RGBA8 texture holding the chain's bytes in one channel: red beside R8,
// alpha beside A8. The other channels hold different values.
static ID3D11Texture2D *twin_texture(gpu &g, const chain_image &want, UINT channel)
{
    std::vector<std::vector<BYTE>> texels(want.size());
    std::vector<D3D11_SUBRESOURCE_DATA> data;
    for (size_t level = 0; level < want.size(); ++level) {
        for (BYTE value : want[level].texels)
            for (UINT c = 0; c < 4; ++c)
                texels[level].push_back(c == channel ? value : static_cast<BYTE>(255 - value));
        data.push_back({texels[level].data(), 4u * want[level].width, 0});
    }
    const D3D11_TEXTURE2D_DESC desc = chain_desc(DXGI_FORMAT_R8G8B8A8_UNORM, want,
        D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0);
    ID3D11Texture2D *texture = nullptr;
    ok(g.device->CreateTexture2D(&desc, data.data(), &texture), "CreateTwin");
    return texture;
}

// Anisotropic sampling (card #302). This GPU's anisotropic pictures are not
// WARP's, for RGBA8 either, so WARP is not the reference. Each A8 or R8 picture
// must be drawn, and its sampled channel must be within 1 of what the vGPU draws
// through the same sampler from an RGBA8 texture holding the same bytes there;
// the channels the format does not store must equal WARP's. How far both
// sampled channels are from WARP's is printed and not judged.
static void anisotropic(gpu &ours, gpu &reference, ID3D11PixelShader *const pixel[2],
    DXGI_FORMAT format, const char *name, const chain_image &chain)
{
    const UINT channel = format == DXGI_FORMAT_R8_UNORM ? 0 : 3;
    // The chain, and its first level alone: one level is stored pitch-linear.
    const chain_image single = {chain[0]};
    const sampling cases[] = {
        {"anisotropic 2x into 48x24", D3D11_FILTER_ANISOTROPIC, 2, 0.0f, true, 48, 24},
        {"anisotropic 4x into 48x12", D3D11_FILTER_ANISOTROPIC, 4, 0.0f, true, 48, 12},
        {"anisotropic 8x into 48x6", D3D11_FILTER_ANISOTROPIC, 8, 0.0f, true, 48, 6},
        {"anisotropic 16x into 48x3", D3D11_FILTER_ANISOTROPIC, 16, 0.0f, true, 48, 3},
    };
    for (const chain_image *source : {&chain, &single}) {
        gpu *both[2] = {&ours, &reference};
        ID3D11Texture2D *texture[4] = {};
        ID3D11ShaderResourceView *view[4] = {};
        for (UINT i = 0; i < 4; ++i) { // ours, WARP's, our twin, WARP's twin
            gpu &g = *both[i % 2];
            texture[i] = i < 2 ? chain_texture(g, format, *source) :
                twin_texture(g, *source, channel);
            if (texture[i])
                ok(g.device->CreateShaderResourceView(texture[i], nullptr, &view[i]),
                   "CreateSRV");
        }
        if (view[0] && view[1] && view[2] && view[3])
            for (const sampling &how : cases) {
                std::vector<BYTE> drawn[4];
                for (UINT i = 0; i < 4; ++i)
                    drawn[i] = filtered(*both[i % 2], view[i], pixel[i % 2], how);
                ++checks;
                const size_t bytes = 4u * how.width * how.height;
                if (drawn[0].size() != bytes || drawn[1].size() != bytes ||
                    drawn[2].size() != bytes || drawn[3].size() != bytes) {
                    printf("check %s %s: no picture\n", name, how.name);
                    ++failures;
                    continue;
                }
                const BYTE clear[4] = {51, 102, 153, 204};
                size_t untouched = 0, varied = 0, from_warp_above_two = 0,
                    twin_warp_above_two = 0;
                unsigned twin = 0, from_warp = 0, twin_from_warp = 0;
                for (size_t at = 0; at < bytes; at += 4) {
                    untouched += !memcmp(&drawn[0][at], clear, 4);
                    varied += drawn[0][at + channel] != drawn[0][channel];
                    const unsigned beside = abs(int(drawn[0][at + channel]) -
                        int(drawn[2][at + channel]));
                    const unsigned warp = abs(int(drawn[0][at + channel]) -
                        int(drawn[1][at + channel]));
                    const unsigned other = abs(int(drawn[2][at + channel]) -
                        int(drawn[3][at + channel]));
                    if (beside > twin) twin = beside;
                    if (warp > from_warp) from_warp = warp;
                    if (other > twin_from_warp) twin_from_warp = other;
                    from_warp_above_two += warp > 2;
                    twin_warp_above_two += other > 2;
                    // The channels the format does not store.
                    for (UINT c = 0; c < 4; ++c)
                        if (c != channel && drawn[0][at + c] != drawn[1][at + c]) twin = 256;
                }
                printf("check %s %s, %s: clear pixels %zu, from the vGPU's RGBA8 twin %u; "
                       "from WARP %u (%zu of %zu above 2), the RGBA8 twin from WARP's %u (%zu "
                       "above 2)\n", name, how.name,
                       source->size() > 1 ? "chain" : "one level", untouched, twin, from_warp,
                       from_warp_above_two, bytes / 4, twin_from_warp, twin_warp_above_two);
                if (untouched || !varied || twin > 1) ++failures;
                ok(ours.device->GetDeviceRemovedReason(), "vGPU device still there");
            }
        for (UINT i = 0; i < 4; ++i) {
            if (view[i]) view[i]->Release();
            if (texture[i]) texture[i]->Release();
        }
    }
}

static int filtering()
{
    gpu ours = create_gpu(PROBE_OURS), reference = create_gpu(PROBE_WARP);
    gpu *both[2] = {&ours, &reference};
    ID3D11PixelShader *pixel[2] = {};
    for (UINT i = 0; i < 2; ++i) {
        ID3DBlob *code = nullptr;
        need(D3DCompile(filter_shader, sizeof(filter_shader) - 1, nullptr, nullptr, nullptr,
            "ps", "ps_4_0", 0, 0, &code, nullptr), "D3DCompile");
        need(both[i]->device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(),
            nullptr, &pixel[i]), "CreatePixelShader");
        code->Release();
    }
    const D3D11_FILTER bilinear = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    const D3D11_FILTER trilinear = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    const sampling cases[] = {
        {"bilinear, level 0 into 48x48", bilinear, 1, 0.0f, false, 48, 48},
        {"bilinear, level 1 into 48x48", bilinear, 1, 1.0f, false, 48, 48},
        {"bilinear, level 3 into 48x48", bilinear, 1, 3.0f, false, 48, 48},
        {"trilinear, level 0.5 into 48x48", trilinear, 1, 0.5f, false, 48, 48},
        {"trilinear, level 1.25 into 48x48", trilinear, 1, 1.25f, false, 48, 48},
        {"trilinear, level 2.75 into 48x48", trilinear, 1, 2.75f, false, 48, 48},
        {"trilinear, derivatives into 24x24", trilinear, 1, 0.0f, true, 24, 24},
        {"trilinear, derivatives into 10x10", trilinear, 1, 0.0f, true, 10, 10},
    };
    const struct { DXGI_FORMAT format; const char *name; } formats[] = {
        {DXGI_FORMAT_A8_UNORM, "A8"}, {DXGI_FORMAT_R8_UNORM, "R8"}};
    for (const auto &f : formats) {
        // Level 0 and each smaller level have texels of their own, so that a
        // wrong level shows.
        const chain_image want = make_chain(64, 64, f.format == DXGI_FORMAT_A8_UNORM ? 3 : 87);
        ID3D11Texture2D *texture[2] = {};
        ID3D11ShaderResourceView *view[2] = {};
        for (UINT i = 0; i < 2; ++i) {
            texture[i] = chain_texture(*both[i], f.format, want);
            if (texture[i])
                ok(both[i]->device->CreateShaderResourceView(texture[i], nullptr, &view[i]),
                   "CreateSRV");
        }
        if (!view[0] || !view[1]) continue;
        for (const sampling &how : cases) {
            char label[160];
            snprintf(label, sizeof(label), "%s %s", f.name, how.name);
            const std::vector<BYTE> mine = filtered(ours, view[0], pixel[0], how);
            const std::vector<BYTE> warp = filtered(reference, view[1], pixel[1], how);
            compare_filtered(label, mine, warp, f.format);
            ok(ours.device->GetDeviceRemovedReason(), "vGPU device still there");
        }
        anisotropic(ours, reference, pixel, f.format, f.name, want);
        for (UINT i = 0; i < 2; ++i) {
            view[i]->Release();
            texture[i]->Release();
        }
        std::vector<std::vector<BYTE>> copied[2];
        const bool made = copies(ours, f.format, copied[0]) &&
            copies(reference, f.format, copied[1]);
        size_t wrong = 0, total = 0;
        if (made && copied[0].size() == copied[1].size())
            for (size_t level = 0; level < copied[0].size(); ++level) {
                total += copied[1][level].size();
                for (size_t i = 0; i < copied[1][level].size(); ++i)
                    wrong += i >= copied[0][level].size() || copied[0][level][i] != copied[1][level][i];
            }
        char label[160];
        snprintf(label, sizeof(label), "%s copies between sampled textures, against WARP", f.name);
        report(label, total ? wrong : 1, total ? total : 1);
        ok(ours.device->GetDeviceRemovedReason(), "vGPU device still there after copies");
    }
    drain(ours);
    drain(reference);
    printf("%s checks=%u failures=%u\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}

enum class mode { base, mips, filter, arrays };

struct arguments {
    mode selected = mode::base;
    bool warp_alias = false;
};

static int parse_mode(int, char *const argv[], void *data)
{
    auto &args = *static_cast<arguments *>(data);
    if (!strcmp(argv[0], "--warp") && !args.warp_alias) {
        args.warp_alias = true;
        return 1;
    }
    if (args.selected != mode::base) return 0;
    if (!strcmp(argv[0], "--mips")) args.selected = mode::mips;
    else if (!strcmp(argv[0], "--filter")) args.selected = mode::filter;
    else if (!strcmp(argv[0], "--array-usage")) args.selected = mode::arrays;
    else return 0;
    return 1;
}

static int base_cases(probe_adapter adapter)
{
    gpu g = create_gpu(adapter);
    const struct { DXGI_FORMAT format; const char *name; } formats[] = {
        {DXGI_FORMAT_A8_UNORM, "A8"}, {DXGI_FORMAT_R8_UNORM, "R8"}};
    for (const auto &f : formats) {
        run(g, f.format, f.name, 64, 16);
        run(g, f.format, f.name, 2048, 2048);
    }
    const unsigned judged = failures;
    render_target_answers(g);
    drain(g);
    zero_pitch(adapter, DXGI_FORMAT_R8G8B8A8_UNORM, "RGBA8-control", 4);
    zero_pitch(adapter, DXGI_FORMAT_A8_UNORM, "A8", 1);
    zero_pitch(adapter, DXGI_FORMAT_R8_UNORM, "R8", 1);
    // render_target_answers() counts nothing: its lines are only recorded.
    printf("%s checks=%u failures=%u (of them before the zero-pitch cases: %u)\n",
           failures ? "FAIL" : "PASS", checks, failures, judged);
    return failures ? 1 : 0;
}

int main(int argc, char **argv)
{
    const int identity = probe_reference_identity(argc, argv);
    if (identity >= 0) return identity;

    arguments args;
    probe_options options;
    if (!probe_parse(argc, argv, parse_mode, &args, &options) ||
        (args.warp_alias && options.adapter != PROBE_OURS) ||
        (args.selected == mode::filter && (args.warp_alias || options.adapter != PROBE_OURS))) {
        probe_result(stdout, "arguments", false);
        return probe_finish(stdout, 2);
    }
    if (args.warp_alias) options.adapter = PROBE_WARP;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    int status = 2;
    switch (args.selected) {
    case mode::arrays: status = array_usage(options.adapter); break;
    case mode::filter: status = filtering(); break;
    case mode::mips: status = mip_chains(options.adapter); break;
    case mode::base: status = base_cases(options.adapter); break;
    }
    probe_result(stdout, "byte textures", status == 0);
    return probe_finish(stdout, status);
}
