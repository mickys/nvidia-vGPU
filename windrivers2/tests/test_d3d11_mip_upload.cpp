// SPDX-License-Identifier: MIT
// Uploads into every level of an RGBA8 and a BGRA8 mip chain (card #187, the
// native check of #147's COPY_COLOR_LEVEL). On the vGPU and then on WARP in one
// process, a 1280x800 chain down to 1x1 is sampled once, then every level is
// written with UpdateSubresource while queued GPU work still samples the
// texture, with a witness draw before and after; one box of level 1 is written
// the same way, and level 2 from a staging texture. Every level is then read back
// and drawn with SampleLevel, and both are compared with a CPU model and with
// WARP, byte for byte. GenerateMips after an upload to level 0 must give, on the
// vGPU, exactly the driver's own rule (reduce_linear), and the same bytes as
// GenerateMips on a chain whose level 0 was given at creation. The same two
// checks of the rule run on a 1024x512 chain, whose sides are powers of two.
// Direct3D does not define GenerateMips' filter (card #193), so WARP's result
// is not the reference: the differences from it are printed, along with whether
// WARP matches the rule it was found to use (reduce_box). Each upload
// call is timed: an upload that does not wait for the queued
// work returns long before it finishes. A shared texture, which the upload ring
// does not take, is the control that has to wait.
//
// With --bgrx (card #275) it does the same for B8G8R8X8_UNORM alone, whose
// uploads cards #179 and #250 gave the ring: every level and a box of level 1 of
// a 1280x800 chain, and whole and box updates of single-level 640x400 and
// 1280x800 textures, drawn and compared with the CPU model and with WARP (the
// driver makes no BGRX8 staging texture). The control is the shared BGRA8
// texture.
//
// --level-zero runs only the #147 attribution probe. See the trial handoff
// for collecting the matching UMD events and preserving the raw readbacks.
// Usage: test_d3d11_mip_upload [--bgrx | --level-zero paired|warp output-directory]
// Level 0 is larger than the driver's ring (8 surfaces of 512x256), so its
// upload may wait; its time is printed and not judged.
// A judged upload whose load came out too short to tell is repeated with a longer
// one (under_long_load).
// Exit 0: every byte equal to the model and to WARP, the vGPU's GenerateMips equal
// to reduce_linear and to GenerateMips from creation data, no judged upload on
// the vGPU waited and the control did.
// Exit 1: any of that not so. Exit 2: setup failure.
#include <windows.h>
#include <evntrace.h>
#include <evntcons.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "../include/osvgpu/umd_protocol.h"
#include "d3d11_resource_probe.hpp"

static const UINT WIDTH = 1280, HEIGHT = 800, LOAD_SIZE = 2048;
// An upload call shorter than this did not wait for the queued load. A judged
// upload counts only if that load ran at least five times as long.
static const double NO_WAIT_MS = 10.0;
static const double FLOOR_MS = 5 * NO_WAIT_MS;
// A load that came out shorter is repeated with more instances, aimed here. One
// step is two to four times, and the count stops at MAX_REPEAT_INSTANCES, so
// that a slow stretch stays far from the 2 s display timeout.
static const double AIM_MS = 150.0;
static const UINT MAX_REPEAT_INSTANCES = 16384;
static const UINT MAX_REPEATS = 3;

static const char shader[] = R"(
Texture2D image : register(t0);
SamplerState point_sampler : register(s0);
cbuffer Constants : register(b0) { uint level, width, height, unused; };
float4 vs(float2 p : POSITION) : SV_Position { return float4(p, 0, 1); }
// Reads the texture at every pixel; adds next to nothing.
float4 load(float4 p : SV_Position) : SV_Target
{
    return image.SampleLevel(point_sampler, float2(0.001, 0.001), 0) / 4096.0;
}
float4 witness(float4 p : SV_Position) : SV_Target { return image.Load(int3(0, 0, level)); }
float4 draw_level(float4 p : SV_Position) : SV_Target
{
    return image.SampleLevel(point_sampler, p.xy / float2(width, height), level);
}
)";

typedef std::vector<UINT> Pixels;

static unsigned failures;

static void check(HRESULT hr, const char *operation)
{
    if (FAILED(hr)) {
        std::printf("%s failed (0x%08lx)\n", operation, static_cast<unsigned long>(hr));
        std::exit(resource_result(operation, 2));
    }
}

static double now_ms()
{
    static LARGE_INTEGER frequency;
    if (!frequency.QuadPart) QueryPerformanceFrequency(&frequency);
    LARGE_INTEGER value;
    QueryPerformanceCounter(&value);
    return value.QuadPart * 1e3 / frequency.QuadPart;
}

static UINT levels_of(UINT width, UINT height)
{
    UINT count = 1;
    while (width > 1 || height > 1) {
        width = width > 1 ? width / 2 : 1;
        height = height > 1 ? height / 2 : 1;
        ++count;
    }
    return count;
}
static UINT side(UINT size, UINT level) { return size >> level ? size >> level : 1; }

// Texels that differ between neighbours, levels and seeds, alpha included.
static UINT texel(UINT seed, UINT level, UINT x, UINT y)
{
    const UINT r = (seed * 29u + x + level * 13u) & 255u;
    const UINT g = (seed * 7u + y * 3u + level * 31u) & 255u;
    const UINT b = (seed * 3u + x * 5u + y + level * 101u) & 255u;
    const UINT a = (seed * 11u + x + y + level) & 255u;
    return r | g << 8 | b << 16 | a << 24;
}

static Pixels filled(UINT seed, UINT level, UINT width, UINT height)
{
    Pixels out(width * height);
    for (UINT y = 0; y < height; ++y)
        for (UINT x = 0; x < width; ++x) out[y * width + x] = texel(seed, level, x, y);
    return out;
}

// What a shader's output into an RGBA8 target holds for these texel bytes.
// BGRX8 has no alpha: it reads as one.
static UINT sampled(DXGI_FORMAT format, UINT value)
{
    if (format != DXGI_FORMAT_B8G8R8A8_UNORM && format != DXGI_FORMAT_B8G8R8X8_UNORM)
        return value;
    const UINT swapped = (value & 0xff00ff00u) | ((value & 0x00ff0000u) >> 16) |
        ((value & 0x000000ffu) << 16);
    return format == DXGI_FORMAT_B8G8R8X8_UNORM ? swapped | 0xff000000u : swapped;
}

struct Gpu {
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    ID3D11VertexShader *vs = nullptr;
    ID3D11PixelShader *load = nullptr, *witness = nullptr, *draw_level = nullptr;
    ID3D11Buffer *constants = nullptr;
    ID3D11BlendState *additive = nullptr;
    ID3D11RenderTargetView *load_view = nullptr;
    ID3D11Texture2D *pixel_before = nullptr, *pixel_after = nullptr, *pixel_read = nullptr;
    ID3D11RenderTargetView *before_view = nullptr, *after_view = nullptr;
    ID3D11Query *idle = nullptr;
    UINT instances = 64;
    bool warp = false;
};

static ID3D11Texture2D *texture(Gpu &gpu, UINT width, UINT height, UINT levels, UINT slices,
    DXGI_FORMAT format, D3D11_USAGE usage, UINT bind, UINT access, UINT misc,
    const D3D11_SUBRESOURCE_DATA *initial = nullptr)
{
    const D3D11_TEXTURE2D_DESC desc = {width, height, levels, slices, format, {1, 0}, usage,
        bind, access, misc};
    ID3D11Texture2D *result = nullptr;
    check(gpu.device->CreateTexture2D(&desc, initial, &result), "CreateTexture2D");
    return result;
}

static void wait_idle(Gpu &gpu)
{
    resource_check(resource_wait_event(gpu.context, gpu.idle), "device drain");
}

static void draw(Gpu &gpu, ID3D11RenderTargetView *target, UINT width, UINT height,
    ID3D11PixelShader *pixel, ID3D11ShaderResourceView *view, UINT level, UINT instances,
    ID3D11BlendState *blend)
{
    const UINT values[4] = {level, width, height, 0};
    gpu.context->UpdateSubresource(gpu.constants, 0, nullptr, values, 0, 0);
    const D3D11_VIEWPORT viewport = {0, 0, static_cast<float>(width),
        static_cast<float>(height), 0, 1};
    gpu.context->OMSetRenderTargets(1, &target, nullptr);
    gpu.context->OMSetBlendState(blend, nullptr, ~0u);
    gpu.context->RSSetViewports(1, &viewport);
    gpu.context->PSSetShader(pixel, nullptr, 0);
    gpu.context->PSSetShaderResources(0, 1, &view);
    gpu.context->DrawInstanced(3, instances, 0, 0);
    ID3D11ShaderResourceView *none = nullptr;
    gpu.context->PSSetShaderResources(0, 1, &none);
}

// A whole subresource, tightly packed.
static Pixels read_level(Gpu &gpu, ID3D11Texture2D *source, UINT subresource, UINT width,
    UINT height, DXGI_FORMAT format)
{
    ID3D11Texture2D *staging = texture(gpu, width, height, 1, 1, format, D3D11_USAGE_STAGING, 0,
        D3D11_CPU_ACCESS_READ, 0);
    gpu.context->CopySubresourceRegion(staging, 0, 0, 0, 0, source, subresource, nullptr);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    check(gpu.context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped), "MapReadback");
    Pixels out(width * height);
    for (UINT y = 0; y < height; ++y)
        std::memcpy(&out[y * width], static_cast<const char *>(mapped.pData) + y * mapped.RowPitch,
            width * 4);
    gpu.context->Unmap(staging, 0);
    staging->Release();
    return out;
}

static UINT read_pixel(Gpu &gpu, ID3D11Texture2D *source)
{
    return read_level(gpu, source, 0, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM)[0];
}

static void open_gpu(Gpu &gpu, probe_adapter adapter)
{
    gpu.warp = adapter != PROBE_OURS;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0;
    resource_check(probe_d3d11_create(adapter, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        &level, 1, &gpu.device, &gpu.context), "device creation");
    const char *const entries[] = {"vs", "load", "witness", "draw_level"};
    ID3D11PixelShader **pixels[] = {nullptr, &gpu.load, &gpu.witness, &gpu.draw_level};
    ID3DBlob *vs_code = nullptr;
    for (UINT i = 0; i < 4; ++i) {
        ID3DBlob *code = nullptr;
        check(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, entries[i],
            i ? "ps_4_0" : "vs_4_0", 0, 0, &code, nullptr), entries[i]);
        if (i) {
            check(gpu.device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(),
                nullptr, pixels[i]), entries[i]);
            code->Release();
        } else {
            vs_code = code;
            check(gpu.device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(),
                nullptr, &gpu.vs), "CreateVertexShader");
        }
    }
    const D3D11_INPUT_ELEMENT_DESC element = {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0,
        D3D11_INPUT_PER_VERTEX_DATA, 0};
    ID3D11InputLayout *layout;
    check(gpu.device->CreateInputLayout(&element, 1, vs_code->GetBufferPointer(),
        vs_code->GetBufferSize(), &layout), "CreateInputLayout");
    const float triangle[] = {-1, -1, -1, 3, 3, -1};
    const D3D11_BUFFER_DESC vertex_desc = {sizeof(triangle), D3D11_USAGE_IMMUTABLE,
        D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
    const D3D11_SUBRESOURCE_DATA vertex_data = {triangle, 0, 0};
    ID3D11Buffer *vertices;
    check(gpu.device->CreateBuffer(&vertex_desc, &vertex_data, &vertices), "CreateVertices");
    const D3D11_BUFFER_DESC constant_desc = {16, D3D11_USAGE_DEFAULT,
        D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    check(gpu.device->CreateBuffer(&constant_desc, nullptr, &gpu.constants), "CreateConstants");
    const D3D11_SAMPLER_DESC sampler_desc = {D3D11_FILTER_MIN_MAG_MIP_POINT,
        D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP,
        0, 1, D3D11_COMPARISON_NEVER, {0, 0, 0, 0}, 0, D3D11_FLOAT32_MAX};
    ID3D11SamplerState *sampler;
    check(gpu.device->CreateSamplerState(&sampler_desc, &sampler), "CreateSamplerState");
    D3D11_BLEND_DESC blend_desc = {};
    blend_desc.RenderTarget[0] = {TRUE, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD,
        D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
    check(gpu.device->CreateBlendState(&blend_desc, &gpu.additive), "CreateBlendState");
    const D3D11_RASTERIZER_DESC raster_desc = {D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0,
        0, TRUE, FALSE, FALSE, FALSE};
    ID3D11RasterizerState *raster;
    check(gpu.device->CreateRasterizerState(&raster_desc, &raster), "CreateRasterizerState");
    ID3D11Texture2D *load_target = texture(gpu, LOAD_SIZE, LOAD_SIZE, 1, 1,
        DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0);
    gpu.pixel_before = texture(gpu, 1, 1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_USAGE_DEFAULT,
        D3D11_BIND_RENDER_TARGET, 0, 0);
    gpu.pixel_after = texture(gpu, 1, 1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_USAGE_DEFAULT,
        D3D11_BIND_RENDER_TARGET, 0, 0);
    check(gpu.device->CreateRenderTargetView(load_target, nullptr, &gpu.load_view), "LoadRTV");
    check(gpu.device->CreateRenderTargetView(gpu.pixel_before, nullptr, &gpu.before_view), "RTV");
    check(gpu.device->CreateRenderTargetView(gpu.pixel_after, nullptr, &gpu.after_view), "RTV");
    const UINT stride = 8, zero = 0;
    gpu.context->IASetInputLayout(layout);
    gpu.context->IASetVertexBuffers(0, 1, &vertices, &stride, &zero);
    gpu.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    gpu.context->VSSetShader(gpu.vs, nullptr, 0);
    gpu.context->PSSetSamplers(0, 1, &sampler);
    gpu.context->PSSetConstantBuffers(0, 1, &gpu.constants);
    gpu.context->RSSetState(raster);

    const D3D11_QUERY_DESC query = {D3D11_QUERY_EVENT, 0};
    check(gpu.device->CreateQuery(&query, &gpu.idle), "CreateQuery");
}

// Sizes the load to about 300 ms from one measurement with `view` sampled, taken
// after a warm-up run that brings the GPU's clocks up.
static void calibrate(Gpu &gpu, ID3D11ShaderResourceView *view)
{
    if (gpu.warp) { gpu.instances = 8; return; }
    draw(gpu, gpu.load_view, LOAD_SIZE, LOAD_SIZE, gpu.load, view, 0, 1024, gpu.additive);
    wait_idle(gpu);
    const double start = now_ms();
    draw(gpu, gpu.load_view, LOAD_SIZE, LOAD_SIZE, gpu.load, view, 0, 1024, gpu.additive);
    wait_idle(gpu);
    const double each = std::max(now_ms() - start, 0.5) / 1024.0;
    gpu.instances = static_cast<UINT>(std::min(32768.0, std::max(64.0, 300.0 / each)));
    std::printf("load instances=%u (1024 took %.1f ms)\n", gpu.instances, each * 1024.0);
}

struct Timing { double call_ms, load_ms; bool before_right, after_right; };

// Queues the load and a draw of the level's first texel, times `upload`, draws
// that texel again and waits.
template <typename Upload>
static Timing under_load(Gpu &gpu, ID3D11ShaderResourceView *view, UINT level,
    UINT want_before, UINT want_after, const Upload &upload)
{
    wait_idle(gpu);
    const double start = now_ms();
    draw(gpu, gpu.load_view, LOAD_SIZE, LOAD_SIZE, gpu.load, view, 0, gpu.instances,
        gpu.additive);
    draw(gpu, gpu.before_view, 1, 1, gpu.witness, view, level, 1, nullptr);
    gpu.context->Flush();
    const double called = now_ms();
    upload();
    Timing t;
    t.call_ms = now_ms() - called;
    draw(gpu, gpu.after_view, 1, 1, gpu.witness, view, level, 1, nullptr);
    wait_idle(gpu);
    t.load_ms = now_ms() - start;
    t.before_right = read_pixel(gpu, gpu.pixel_before) == want_before;
    t.after_right = read_pixel(gpu, gpu.pixel_after) == want_after;
    return t;
}

struct Result {
    std::vector<Pixels> read, drawn, generated;
};

// under_load, repeated while a load is too short to judge an upload that did not
// wait. One measurement does not fix how long the load runs: in card #187's run
// loads sized for 300 ms took 28 to 50 ms. `restore` puts the old texels back, so
// that a repeat makes the same change and the bytes compared later are the same.
template <typename Upload, typename Restore>
static Timing under_long_load(Gpu &gpu, ID3D11ShaderResourceView *view, UINT level,
    UINT want_before, UINT want_after, const Upload &upload, const Restore &restore)
{
    for (UINT repeat = 0;; ++repeat) {
        const Timing t = under_load(gpu, view, level, want_before, want_after, upload);
        if (gpu.warp || repeat == MAX_REPEATS || t.load_ms >= FLOOR_MS ||
            t.call_ms >= NO_WAIT_MS || !t.before_right || !t.after_right ||
            gpu.instances >= MAX_REPEAT_INSTANCES)
            return t;
        const double grow = std::min(4.0, std::max(2.0, AIM_MS / std::max(t.load_ms, 1.0)));
        gpu.instances = static_cast<UINT>(std::min<double>(MAX_REPEAT_INSTANCES,
            gpu.instances * grow));
        std::printf("vgpu load of %.1f ms is under %.0f ms: restoring and repeating with "
            "instances=%u\n", t.load_ms, FLOOR_MS, gpu.instances);
        restore();
        wait_idle(gpu);
    }
}

// The two GenerateMips rules of card #193 for 8-bit UNORM channels. Both make
// each level from the previous 8-bit level.
//
// The driver's (osvgpu_mip_axis): on each axis two taps weighted linearly around
// the destination texel's centre; the weighted sum of the four is rounded once,
// ties up.
static Pixels reduce_linear(const Pixels &from, UINT from_width, UINT from_height,
    UINT width, UINT height)
{
    const auto axis = [](UINT d, UINT source, UINT size, UINT at[2], UINT weight[2]) {
        const UINT denominator = 2 * size, numerator = (2 * d + 1) * source - size;
        at[0] = numerator / denominator;
        at[1] = std::min(at[0] + 1, source - 1);
        weight[1] = numerator % denominator;
        weight[0] = denominator - weight[1];
    };
    Pixels out(width * height);
    const unsigned long long total = 4ull * width * height;
    for (UINT y = 0; y < height; ++y) {
        UINT sy[2], wy[2];
        axis(y, from_height, height, sy, wy);
        for (UINT x = 0; x < width; ++x) {
            UINT sx[2], wx[2], value = 0;
            axis(x, from_width, width, sx, wx);
            for (UINT shift = 0; shift < 32; shift += 8) {
                unsigned long long sum = 0;
                for (UINT row = 0; row < 2; ++row)
                    for (UINT column = 0; column < 2; ++column)
                        sum += static_cast<unsigned long long>(wy[row]) * wx[column] *
                            ((from[sy[row] * from_width + sx[column]] >> shift) & 255u);
                value |= static_cast<UINT>((sum + total / 2) / total) << shift;
            }
            out[y * width + x] = value;
        }
    }
    return out;
}

// WARP's, as card #187's counts suggested: the mean of texels 2d and 2d+1 on each
// axis longer than one, ties to even. The last texel of an odd axis is not read.
static Pixels reduce_box(const Pixels &from, UINT from_width, UINT from_height,
    UINT width, UINT height)
{
    Pixels out(width * height);
    const UINT across = from_width > 1 ? 2u : 1u, down = from_height > 1 ? 2u : 1u;
    const UINT count = across * down;
    for (UINT y = 0; y < height; ++y)
        for (UINT x = 0; x < width; ++x) {
            UINT value = 0;
            for (UINT shift = 0; shift < 32; shift += 8) {
                UINT sum = 0;
                for (UINT row = 0; row < down; ++row)
                    for (UINT column = 0; column < across; ++column)
                        sum += (from[(down * y + row) * from_width + across * x + column] >>
                            shift) & 255u;
                UINT mean = sum / count;
                const UINT twice = 2 * (sum % count);
                if (twice > count || (twice == count && (mean & 1u))) ++mean;
                value |= mean << shift;
            }
            out[y * width + x] = value;
        }
    return out;
}

typedef Pixels (*Reduce)(const Pixels &, UINT, UINT, UINT, UINT);

// Every level a rule makes from `base`.
static std::vector<Pixels> chain_of(Reduce reduce, const Pixels &base, UINT width, UINT height)
{
    std::vector<Pixels> chain(1, base);
    for (UINT level = 1; level < levels_of(width, height); ++level)
        chain.push_back(reduce(chain.back(), side(width, level - 1), side(height, level - 1),
            side(width, level), side(height, level)));
    return chain;
}

// #193's WARP oracle. Each step reads the previous quantized level.
static std::vector<Pixels> warp_box_chain(const Pixels &base, UINT width, UINT height)
{
    return chain_of(reduce_box, base, width, height);
}

static unsigned differing(const Pixels &a, const Pixels &b);

// The vGPU's generated levels against its rule, which is judged, or WARP's
// against the rule it was found to use, which is only reported.
static void judge_rule(const Gpu &gpu, const char *what, const std::vector<Pixels> &generated,
    const Pixels &base, UINT width, UINT height)
{
    const std::vector<Pixels> want = gpu.warp ? warp_box_chain(base, width, height)
        : chain_of(reduce_linear, base, width, height);
    unsigned apart = 0, levels_apart = 0;
    for (size_t level = 0; level < want.size(); ++level) {
        const unsigned here = differing(generated[level], want[level]);
        apart += here;
        levels_apart += here != 0;
    }
    std::printf("%s %s GenerateMips against %s: differ=%u texels on %u of %zu levels%s\n",
        gpu.warp ? "warp" : "vgpu", what, gpu.warp ? "reduce_box" : "reduce_linear", apart,
        levels_apart, want.size(), gpu.warp ? " (not judged)" : "");
    if (!gpu.warp) failures += apart != 0;
}

// Smooth gradients with 32-pixel blocks, so that every level has structure and
// small filter differences stay small.
static Pixels mip_base(UINT width, UINT height)
{
    Pixels base(width * height);
    for (UINT y = 0; y < height; ++y)
        for (UINT x = 0; x < width; ++x)
            base[y * width + x] = (x * 255u / width) | (y * 255u / height) << 8 |
                (((x / 32u + y / 32u) & 1u) ? 200u : 40u) << 16 | 0xff000000u;
    return base;
}

static void report(Gpu &gpu, const char *what, const Timing &t, bool judged)
{
    const char *where = gpu.warp ? "warp" : "vgpu";
    const bool waited = t.call_ms >= NO_WAIT_MS;
    std::printf("%s %s: call=%.2f ms load=%.1f ms %s before=%s after=%s\n", where, what,
        t.call_ms, t.load_ms, waited ? "waited" : "no-wait",
        t.before_right ? "old" : "WRONG", t.after_right ? "new" : "WRONG");
    if (!t.before_right || !t.after_right) ++failures;
    if (!gpu.warp && judged && (waited || t.load_ms < FLOOR_MS)) {
        std::printf("FAIL %s %s\n", what, waited ? "waited" : "load too short to tell");
        ++failures;
    }
}

static unsigned differing(const Pixels &a, const Pixels &b)
{
    unsigned wrong = 0;
    for (size_t i = 0; i < a.size(); ++i) wrong += a[i] != b[i];
    return wrong;
}

// The control: a shared texture, which the upload ring does not take. (It has
// one level: CreateTexture2D refused a shared mip chain with 0x8007000e.)
static void run_control(Gpu &gpu, DXGI_FORMAT format, const char *name)
{
    char what[96];
    const Pixels first = filled(5, 0, 640, 400), next = filled(6, 0, 640, 400);
    const D3D11_SUBRESOURCE_DATA data = {first.data(), 640 * 4, 0};
    ID3D11Texture2D *shared = texture(gpu, 640, 400, 1, 1, format, D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_SHARED, &data);
    ID3D11ShaderResourceView *shared_view;
    check(gpu.device->CreateShaderResourceView(shared, nullptr, &shared_view), "SharedSRV");
    draw(gpu, gpu.before_view, 1, 1, gpu.witness, shared_view, 0, 1, nullptr);
    const Timing t = under_load(gpu, shared_view, 0, sampled(format, first[0]),
        sampled(format, next[0]), [&] {
            gpu.context->UpdateSubresource(shared, 0, nullptr, next.data(), 640 * 4, 0);
        });
    std::snprintf(what, sizeof(what), "%s control: shared texture", name);
    report(gpu, what, t, false);
    if (!gpu.warp && t.call_ms < NO_WAIT_MS) {
        std::printf("FAIL %s the control did not wait: the timing proves nothing\n", name);
        ++failures;
    }
    shared_view->Release();
    shared->Release();
}

static void check_device(Gpu &gpu, const char *name)
{
    const HRESULT removed = gpu.device->GetDeviceRemovedReason();
    if (removed != S_OK) {
        std::printf("%s %s device removed 0x%08lx\n", gpu.warp ? "warp" : "vgpu", name,
            static_cast<unsigned long>(removed));
        ++failures;
    }
}

static Result run_format(Gpu &gpu, DXGI_FORMAT format, const char *name)
{
    Result result;
    const UINT count = levels_of(WIDTH, HEIGHT);
    std::vector<Pixels> model(count);
    std::vector<D3D11_SUBRESOURCE_DATA> initial(count);
    for (UINT level = 0; level < count; ++level) {
        model[level] = filled(1, level, side(WIDTH, level), side(HEIGHT, level));
        initial[level] = {model[level].data(), side(WIDTH, level) * 4, 0};
    }
    ID3D11Texture2D *chain = texture(gpu, WIDTH, HEIGHT, 0, 1, format, D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE, 0, 0, initial.data());
    ID3D11ShaderResourceView *view;
    check(gpu.device->CreateShaderResourceView(chain, nullptr, &view), "CreateSRV");
    calibrate(gpu, view);
    draw(gpu, gpu.before_view, 1, 1, gpu.witness, view, 0, 1, nullptr);
    wait_idle(gpu);

    char what[96];
    for (UINT level = 0; level < count; ++level) {
        const UINT width = side(WIDTH, level), height = side(HEIGHT, level);
        const Pixels next = filled(2, level, width, height);
        const auto update = [&] {
            gpu.context->UpdateSubresource(chain, level, nullptr, next.data(), width * 4, 0);
        };
        const auto restore = [&] {
            gpu.context->UpdateSubresource(chain, level, nullptr, model[level].data(),
                width * 4, 0);
        };
        const UINT old_texel = sampled(format, model[level][0]);
        const UINT new_texel = sampled(format, next[0]);
        const Timing t = level ?
            under_long_load(gpu, view, level, old_texel, new_texel, update, restore) :
            under_load(gpu, view, level, old_texel, new_texel, update);
        model[level] = next;
        std::snprintf(what, sizeof(what), "%s update level %u %ux%u", name, level, width, height);
        report(gpu, what, t, level != 0);
    }
    {   // A box of level 1 that covers no whole tile.
        const D3D11_BOX box = {3, 5, 0, 77, 41, 1};
        const Pixels part = filled(3, 1, box.right - box.left, box.bottom - box.top);
        const Timing t = under_long_load(gpu, view, 1, sampled(format, model[1][0]),
            sampled(format, model[1][0]), [&] {
                gpu.context->UpdateSubresource(chain, 1, &box, part.data(),
                    (box.right - box.left) * 4, 0);
            }, [&] {
                gpu.context->UpdateSubresource(chain, 1, nullptr, model[1].data(),
                    side(WIDTH, 1) * 4, 0);
            });
        for (UINT y = box.top; y < box.bottom; ++y)
            std::memcpy(&model[1][y * side(WIDTH, 1) + box.left],
                &part[(y - box.top) * (box.right - box.left)], (box.right - box.left) * 4);
        std::snprintf(what, sizeof(what), "%s update level 1 box (3,5)-(77,41)", name);
        report(gpu, what, t, true);
    }
    {   // Level 2 from a staging texture.
        const UINT width = side(WIDTH, 2), height = side(HEIGHT, 2);
        const Pixels next = filled(4, 2, width, height);
        ID3D11Texture2D *staging = texture(gpu, width, height, 1, 1, format, D3D11_USAGE_STAGING,
            0, D3D11_CPU_ACCESS_WRITE, 0);
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        check(gpu.context->Map(staging, 0, D3D11_MAP_WRITE, 0, &mapped), "MapStaging");
        for (UINT y = 0; y < height; ++y)
            std::memcpy(static_cast<char *>(mapped.pData) + y * mapped.RowPitch,
                &next[y * width], width * 4);
        gpu.context->Unmap(staging, 0);
        const Timing t = under_long_load(gpu, view, 2, sampled(format, model[2][0]),
            sampled(format, next[0]), [&] {
                gpu.context->CopySubresourceRegion(chain, 2, 0, 0, 0, staging, 0, nullptr);
            }, [&] {
                gpu.context->UpdateSubresource(chain, 2, nullptr, model[2].data(), width * 4, 0);
            });
        model[2] = next;
        std::snprintf(what, sizeof(what), "%s staging copy into level 2", name);
        report(gpu, what, t, true);
        staging->Release();
    }

    for (UINT level = 0; level < count; ++level) {
        const UINT width = side(WIDTH, level), height = side(HEIGHT, level);
        result.read.push_back(read_level(gpu, chain, level, width, height, format));
        ID3D11Texture2D *target = texture(gpu, width, height, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM,
            D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0);
        ID3D11RenderTargetView *target_view;
        check(gpu.device->CreateRenderTargetView(target, nullptr, &target_view), "LevelRTV");
        draw(gpu, target_view, width, height, gpu.draw_level, view, level, 1, nullptr);
        result.drawn.push_back(read_level(gpu, target, 0, width, height,
            DXGI_FORMAT_R8G8B8A8_UNORM));
        target_view->Release();
        target->Release();
        Pixels expected = model[level];
        for (UINT &value : expected) value = sampled(format, value);
        const unsigned read_wrong = differing(result.read[level], model[level]);
        const unsigned draw_wrong = differing(result.drawn[level], expected);
        std::printf("%s %s level %u %ux%u: read-back wrong=%u draw wrong=%u of %u\n",
            gpu.warp ? "warp" : "vgpu", name, level, width, height, read_wrong, draw_wrong,
            width * height);
        failures += read_wrong != 0;
        failures += draw_wrong != 0;
    }
    view->Release();
    chain->Release();

    run_control(gpu, format, name);

    {   // GenerateMips after an upload into level 0 through the same path.
        std::vector<Pixels> zero(count);
        std::vector<D3D11_SUBRESOURCE_DATA> blank(count);
        for (UINT level = 0; level < count; ++level) {
            zero[level].assign(side(WIDTH, level) * side(HEIGHT, level), 0);
            blank[level] = {zero[level].data(), side(WIDTH, level) * 4, 0};
        }
        ID3D11Texture2D *mips = texture(gpu, WIDTH, HEIGHT, 0, 1, format, D3D11_USAGE_DEFAULT,
            D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0,
            D3D11_RESOURCE_MISC_GENERATE_MIPS, blank.data());
        ID3D11ShaderResourceView *mips_view;
        check(gpu.device->CreateShaderResourceView(mips, nullptr, &mips_view), "MipsSRV");
        draw(gpu, gpu.before_view, 1, 1, gpu.witness, mips_view, 0, 1, nullptr);
        const Pixels base = mip_base(WIDTH, HEIGHT);
        const Timing t = under_load(gpu, mips_view, 0, 0, sampled(format, base[0]), [&] {
            gpu.context->UpdateSubresource(mips, 0, nullptr, base.data(), WIDTH * 4, 0);
        });
        std::snprintf(what, sizeof(what), "%s update level 0 before GenerateMips", name);
        report(gpu, what, t, false);
        gpu.context->GenerateMips(mips_view);
        for (UINT level = 0; level < count; ++level)
            result.generated.push_back(read_level(gpu, mips, level, side(WIDTH, level),
                side(HEIGHT, level), format));
        const unsigned base_wrong = differing(result.generated[0], base);
        std::printf("%s %s GenerateMips level 0: wrong=%u\n", gpu.warp ? "warp" : "vgpu", name,
            base_wrong);
        failures += base_wrong != 0;
        std::snprintf(what, sizeof(what), "%s %ux%u", name, WIDTH, HEIGHT);
        judge_rule(gpu, what, result.generated, base, WIDTH, HEIGHT);
        mips_view->Release();
        mips->Release();

        // The same chain with level 0 given at creation: no upload involved.
        blank[0] = {base.data(), WIDTH * 4, 0};
        ID3D11Texture2D *given = texture(gpu, WIDTH, HEIGHT, 0, 1, format, D3D11_USAGE_DEFAULT,
            D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0,
            D3D11_RESOURCE_MISC_GENERATE_MIPS, blank.data());
        ID3D11ShaderResourceView *given_view;
        check(gpu.device->CreateShaderResourceView(given, nullptr, &given_view), "GivenSRV");
        gpu.context->GenerateMips(given_view);
        unsigned apart = 0;
        for (UINT level = 0; level < count; ++level)
            apart += differing(result.generated[level], read_level(gpu, given, level,
                side(WIDTH, level), side(HEIGHT, level), format));
        std::printf("%s %s GenerateMips after the upload against level 0 given at creation: "
            "differ=%u texels over %u levels\n", gpu.warp ? "warp" : "vgpu", name, apart, count);
        failures += apart != 0;
        given_view->Release();
        given->Release();
    }
    check_device(gpu, name);
    return result;
}

// GenerateMips on a chain whose sides are powers of two, level 0 given at
// creation: no source level has an odd side but the one-texel ones.
static std::vector<Pixels> run_power_of_two(Gpu &gpu, DXGI_FORMAT format, const char *name)
{
    const UINT width = 1024, height = 512, count = levels_of(width, height);
    const Pixels base = mip_base(width, height);
    std::vector<Pixels> zero(count);
    std::vector<D3D11_SUBRESOURCE_DATA> initial(count);
    for (UINT level = 0; level < count; ++level) {
        zero[level].assign(side(width, level) * side(height, level), 0);
        initial[level] = {zero[level].data(), side(width, level) * 4, 0};
    }
    initial[0] = {base.data(), width * 4, 0};
    ID3D11Texture2D *chain = texture(gpu, width, height, 0, 1, format, D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0,
        D3D11_RESOURCE_MISC_GENERATE_MIPS, initial.data());
    ID3D11ShaderResourceView *view;
    check(gpu.device->CreateShaderResourceView(chain, nullptr, &view), "PowerOfTwoSRV");
    gpu.context->GenerateMips(view);
    std::vector<Pixels> generated;
    for (UINT level = 0; level < count; ++level)
        generated.push_back(read_level(gpu, chain, level, side(width, level),
            side(height, level), format));
    char what[64];
    std::snprintf(what, sizeof(what), "%s %ux%u", name, width, height);
    judge_rule(gpu, what, generated, base, width, height);
    view->Release();
    chain->Release();
    return generated;
}

// One line for each level of two GenerateMips results: texels that differ, the
// largest channel difference and the channels off by more than one.
static void compare_generated(const char *name, const std::vector<Pixels> &ours,
    const std::vector<Pixels> &theirs)
{
    for (size_t level = 0; level < ours.size(); ++level) {
        unsigned largest = 0, past_one = 0;
        for (size_t i = 0; i < ours[level].size(); ++i)
            for (UINT shift = 0; shift < 32; shift += 8) {
                const int d = std::abs(static_cast<int>((ours[level][i] >> shift) & 255u) -
                    static_cast<int>((theirs[level][i] >> shift) & 255u));
                if (static_cast<unsigned>(d) > largest) largest = d;
                past_one += d > 1;
            }
        std::printf("%s level %zu vs warp: GenerateMips differ=%u largest=%u "
            "channels-past-1=%u of %zu texels\n", name, level,
            differing(ours[level], theirs[level]), largest, past_one, ours[level].size());
    }
}

struct LevelZeroReceipt {
    bool present;
    osvgpu_level_zero_render_trace data;
};

static LevelZeroReceipt level_zero_receipt()
{
    LevelZeroReceipt receipt = {};
    DWORD bytes = sizeof(receipt.data);
    const LSTATUS status = RegGetValueW(HKEY_LOCAL_MACHINE,
        L"SYSTEM\\CurrentControlSet\\Services\\osvgpu-wddm\\Parameters",
        OSVGPU_LEVEL_ZERO_TRACE_VALUE, RRF_RT_REG_BINARY, nullptr, &receipt.data, &bytes);
    if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND) return {};
    if (status != ERROR_SUCCESS || bytes != sizeof(receipt.data) ||
        receipt.data.version != OSVGPU_LEVEL_ZERO_TRACE_VERSION) {
        std::printf("Invalid level-zero KMD receipt: status=%ld bytes=%lu version=%u\n",
            status, bytes, receipt.data.version);
        std::exit(resource_result("mip upload", 2));
    }
    receipt.present = true;
    return receipt;
}

static UINT64 utc_100ns()
{
    FILETIME now;
    GetSystemTimePreciseAsFileTime(&now);
    return (static_cast<UINT64>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
}

static void save_probe_file(const char *directory, const char *name,
    const void *data, DWORD bytes)
{
    const std::string file_name = std::string(directory) + "\\" + name;
    const HANDLE file = CreateFileA(file_name.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
        nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        check(HRESULT_FROM_WIN32(GetLastError()), "Create raw level file");
    DWORD written = 0;
    const bool saved = WriteFile(file, data, bytes, &written, nullptr) && written == bytes;
    const bool closed = CloseHandle(file) != FALSE;
    if (!saved || !closed) check(E_FAIL, "Save raw level file");
}

static void save_level_zero_bytes(const char *directory, const char *path, const char *adapter,
    const char *format, UINT level, UINT width, UINT height, const Pixels &pixels)
{
    char name[128];
    std::snprintf(name, sizeof(name), "%s-%s-%s-l%02u-%ux%u.raw", path, adapter,
        format, level, width, height);
    save_probe_file(directory, name, pixels.data(),
        static_cast<DWORD>(pixels.size() * sizeof(UINT)));
}

static bool same_receipt(const LevelZeroReceipt &a, const LevelZeroReceipt &b)
{
    return a.present && b.present && !std::memcmp(&a.data, &b.data, sizeof(a.data));
}

using LevelZeroProbe = BOOL (WINAPI *)(UINT, osvgpu_level_zero_branch *);

static bool branch_matches(const osvgpu_level_zero_branch &branch, UINT sequence,
    UINT format, bool lock)
{
    return branch.sequence == sequence && branch.format == format &&
        branch.direct_upload == !lock && branch.status == S_OK &&
        branch.trace_status == ERROR_SUCCESS &&
        branch.route == (lock ? OSVGPU_LEVEL_ZERO_ROUTE_LOCK : OSVGPU_LEVEL_ZERO_ROUTE_RING);
}

static bool receipt_matches(const LevelZeroReceipt &previous, const LevelZeroReceipt &current,
    UINT sequence, UINT pid, UINT format, UINT64 begin, UINT64 end)
{
    const auto &r = current.data;
    return current.present && !same_receipt(previous, current) &&
        r.utc_100ns >= begin && r.utc_100ns <= end && r.probe_pid == pid &&
        r.sequence == sequence && r.operation == OSVGPU_WDDM_COMMAND_COPY_COLOR_LEVEL &&
        r.level == 0 && r.format == format && r.x == 0 && r.y == 0 &&
        r.width == OSVGPU_LEVEL_ZERO_TRACE_WIDTH && r.height == OSVGPU_LEVEL_ZERO_TRACE_HEIGHT;
}

struct LevelZeroTrace {
    ULONG pid;
    unsigned counts[4] = {};
    unsigned invalid = 0;
};

static VOID WINAPI level_zero_trace_event(EVENT_RECORD *event)
{
    static const GUID provider =
        {0xbf351d43, 0x6f0d, 0x405a, {0x93, 0x55, 0xfa, 0x1f, 0x39, 0x0d, 0xd3, 0xc9}};
    auto &trace = *static_cast<LevelZeroTrace *>(event->UserContext);
    const auto &header = event->EventHeader;
    if (header.ProcessId != trace.pid || !IsEqualGUID(header.ProviderId, provider) ||
        !(header.Flags & EVENT_HEADER_FLAG_STRING_ONLY) || !event->UserData)
        return;
    if (event->UserDataLength % sizeof(WCHAR)) return;
    const std::wstring payload(static_cast<const WCHAR *>(event->UserData),
        event->UserDataLength / sizeof(WCHAR));
    if (payload.find(L"osvgpu-level-zero-v2 ") != 0) return;
    osvgpu_level_zero_branch branch = {};
    int end = 0;
    const int fields = std::swscanf(payload.c_str(),
        L"osvgpu-level-zero-v2 seq=%u format=%u direct_upload=%u route=%u status=0x%x%n",
        &branch.sequence, &branch.format, &branch.direct_upload, &branch.route,
        &branch.status, &end);
    if (fields != 5 || !end || payload.c_str()[end] ||
        branch.sequence < 1 || branch.sequence > 4) {
        ++trace.invalid;
        return;
    }
    const bool lock = branch.sequence % 2 == 0;
    const UINT format = branch.sequence <= 2 ? DXGI_FORMAT_R8G8B8A8_UNORM
                                            : DXGI_FORMAT_B8G8R8A8_UNORM;
    ++trace.counts[branch.sequence - 1];
    trace.invalid += !branch_matches(branch, branch.sequence, format, lock);
    std::printf("ETL pid=%lu tid=%lu %ls\n", header.ProcessId, header.ThreadId, payload.c_str());
}

static int validate_level_zero_trace(char *path, ULONG pid)
{
    LevelZeroTrace trace = {pid};
    EVENT_TRACE_LOGFILEA log = {};
    log.LogFileName = path;
    log.ProcessTraceMode = PROCESS_TRACE_MODE_EVENT_RECORD;
    log.EventRecordCallback = level_zero_trace_event;
    log.Context = &trace;
    TRACEHANDLE handle = OpenTraceA(&log);
    if (handle == INVALID_PROCESSTRACE_HANDLE) {
        std::printf("FAIL OpenTrace: %lu\n", GetLastError());
        return 2;
    }
    const ULONG status = ProcessTrace(&handle, 1, nullptr, nullptr);
    const ULONG close_status = CloseTrace(handle);
    const bool passed = status == ERROR_SUCCESS && close_status == ERROR_SUCCESS &&
        !log.EventsLost && !log.LogfileHeader.EventsLost && !log.LogfileHeader.BuffersLost &&
        !trace.invalid && std::all_of(std::begin(trace.counts), std::end(trace.counts),
            [](unsigned count) { return count == 1; });
    std::printf("%s level-zero ETL: counts=%u/%u/%u/%u invalid=%u events_lost=%lu/%lu "
        "buffers_lost=%lu process=%lu close=%lu\n", passed ? "PASS" : "FAIL",
        trace.counts[0], trace.counts[1], trace.counts[2], trace.counts[3], trace.invalid,
        log.EventsLost, log.LogfileHeader.EventsLost, log.LogfileHeader.BuffersLost,
        status, close_status);
    return passed ? 0 : 1;
}

static int level_zero_self_test()
{
    // Each number is the low byte of a texel. The first pair averages to
    // 0.5 -> 0 and the second to 1.5 -> 2. Drop the trailing 255.
    // The next level reduces 0 and 2 to 1, with the height fixed at one.
    const std::vector<Pixels> expected = {{0, 1, 1, 2, 255}, {0, 2}, {1}};
    const auto chain = warp_box_chain(expected[0], 5, 1);
    const osvgpu_level_zero_branch branch = {7, 28, 1, OSVGPU_LEVEL_ZERO_ROUTE_RING, 0, 0};
    const LevelZeroReceipt receipt = {true, {15, OSVGPU_LEVEL_ZERO_TRACE_VERSION, 1, 2,
        OSVGPU_WDDM_COMMAND_COPY_COLOR_LEVEL, 0, 28, 0, 0, 320, 240, 7, 1}};
    const bool box_ok = chain == expected;
    const bool bytes_ok = differing(chain[1], expected[1]) == 0;
    const bool route_ok = branch_matches(branch, 7, 28, false);
    const bool receipt_ok = receipt_matches({}, receipt, 7, 1, 28, 10, 20);
    const bool passed = box_ok && bytes_ok && route_ok && receipt_ok;
    std::printf("%s level-zero self-test box=%u bytes=%u route=%u receipt=%u\n",
        passed ? "PASS" : "FAIL", unsigned(box_ok), unsigned(bytes_ok),
        unsigned(route_ok), unsigned(receipt_ok));
    return passed ? 0 : 1;
}

static std::vector<Pixels> probe_level_zero(Gpu &gpu, DXGI_FORMAT format, const char *name,
    bool expect_lock, const char *directory, LevelZeroReceipt &positive,
    LevelZeroProbe probe, UINT sequence)
{
    const UINT width = OSVGPU_LEVEL_ZERO_TRACE_WIDTH, height = OSVGPU_LEVEL_ZERO_TRACE_HEIGHT;
    const UINT count = levels_of(width, height);
    const char *path = expect_lock ? "lock" : "ring";
    const char *adapter = gpu.warp ? "warp" : "vgpu";
    std::vector<Pixels> before(count);
    std::vector<D3D11_SUBRESOURCE_DATA> initial(count);
    for (UINT level = 0; level < count; ++level) {
        before[level] = filled(1, level, side(width, level), side(height, level));
        initial[level] = {before[level].data(), side(width, level) * 4, 0};
    }
    const Pixels base = mip_base(width, height);
    ID3D11Texture2D *chain = texture(gpu, width, height, count, 1, format, D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0,
        D3D11_RESOURCE_MISC_GENERATE_MIPS, initial.data());
    ID3D11ShaderResourceView *view;
    check(gpu.device->CreateShaderResourceView(chain, nullptr, &view), "LevelZeroSRV");
    draw(gpu, gpu.before_view, 1, 1, gpu.witness, view, 0, 1, nullptr);
    gpu.context->Flush();

    const LevelZeroReceipt previous = gpu.warp ? LevelZeroReceipt{} : level_zero_receipt();
    const UINT64 begin = utc_100ns();
    const bool armed = gpu.warp || (probe && probe(sequence, nullptr));
    gpu.context->UpdateSubresource(chain, 0, nullptr, base.data(), width * 4, 0);
    osvgpu_level_zero_branch branch = {};
    const bool observed = armed && probe && probe(0, &branch);
    if (expect_lock) gpu.context->Flush();
    const UINT64 end = utc_100ns();
    const LevelZeroReceipt current = gpu.warp ? LevelZeroReceipt{} : level_zero_receipt();
    gpu.context->GenerateMips(view);

    if (!gpu.warp) {
        const auto &receipt = current.data;
        const bool changed = !same_receipt(previous, current);
        const bool matched = receipt_matches(previous, current, sequence, GetCurrentProcessId(),
            static_cast<UINT>(format), begin, end);
        const bool correlated = observed &&
            branch_matches(branch, sequence, static_cast<UINT>(format), expect_lock);
        const bool accepted = correlated && (expect_lock
            ? same_receipt(positive, previous) && same_receipt(positive, current) &&
                positive.data.utc_100ns < begin
            : matched);
        std::printf("branch %s %s pid=%lu tid=%lu seq=%u observed=%u branch_seq=%u "
            "format=%u direct_upload=%u route=%u status=0x%08x etw=%u\n",
            path, name, GetCurrentProcessId(), GetCurrentThreadId(), sequence, unsigned(observed),
            branch.sequence, branch.format, branch.direct_upload, branch.route, branch.status,
            branch.trace_status);
        if (!expect_lock) positive = matched ? current : LevelZeroReceipt{};
        if (previous.present) {
            char file[96];
            std::snprintf(file, sizeof(file), "%s-%s-before.receipt", path, name);
            save_probe_file(directory, file, &previous.data, sizeof(previous.data));
        }
        if (current.present) {
            char file[96];
            std::snprintf(file, sizeof(file), "%s-%s-after.receipt", path, name);
            save_probe_file(directory, file, &current.data, sizeof(current.data));
        }
        std::printf("update %s %s pid=%lu tid=%lu begin=%llu end=%llu "
            "previous=%llu present=%u changed=%u kmd=%llu pid=%u tid=%u "
            "op=%u level=%u format=%u x=%u y=%u width=%u height=%u kmd_seq=%u probe_pid=%u accepted=%u\n",
            path, name, GetCurrentProcessId(), GetCurrentThreadId(),
            static_cast<unsigned long long>(begin), static_cast<unsigned long long>(end),
            static_cast<unsigned long long>(previous.data.utc_100ns),
            static_cast<unsigned>(current.present), static_cast<unsigned>(changed),
            static_cast<unsigned long long>(receipt.utc_100ns), receipt.pid, receipt.tid,
            receipt.operation, receipt.level, receipt.format, receipt.x, receipt.y,
            receipt.width, receipt.height, receipt.sequence, receipt.probe_pid,
            static_cast<unsigned>(accepted));
        failures += !accepted;
    }

    const UINT witness_value = read_pixel(gpu, gpu.pixel_before);
    const UINT old_texel = sampled(format, before[0][0]);
    std::printf("%s %s %s prior GPU witness=0x%08x expected=0x%08x\n",
        adapter, path, name, witness_value, old_texel);
    failures += witness_value != old_texel;

    const std::vector<Pixels> reference = gpu.warp ? warp_box_chain(base, width, height)
        : chain_of(reduce_linear, base, width, height);
    std::vector<Pixels> actual;
    for (UINT level = 0; level < count; ++level) {
        const UINT w = side(width, level), h = side(height, level);
        actual.push_back(read_level(gpu, chain, level, w, h, format));
        save_level_zero_bytes(directory, path, adapter, name, level, w, h, actual.back());
        save_level_zero_bytes(directory, path, gpu.warp ? "box" : "linear",
            name, level, w, h, reference[level]);
        const unsigned wrong = differing(actual.back(), reference[level]);
        std::printf("%s %s %s level %u %ux%u vs %s: differ=%u\n",
            adapter, path, name, level, w, h, gpu.warp ? "box" : "linear", wrong);
        failures += wrong != 0;
    }
    check_device(gpu, name);
    view->Release();
    chain->Release();
    return actual;
}

// B8G8R8X8_UNORM (cards #179 and #250). The driver creates it as a sampled
// DEFAULT texture only, with creation data: there is no BGRX8 staging texture,
// so its bytes are seen by drawing it. A shader reads its alpha as one, and the
// fourth byte uploaded here differs from texel to texel.
static const DXGI_FORMAT BGRX = DXGI_FORMAT_B8G8R8X8_UNORM;

// Draws one level into an RGBA8 target, compares that with the model and keeps
// it for the comparison with WARP.
static void judge_drawn(Gpu &gpu, ID3D11ShaderResourceView *view, UINT level, UINT width,
    UINT height, const Pixels &model, const char *what, std::vector<Pixels> &drawn)
{
    ID3D11Texture2D *target = texture(gpu, width, height, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM,
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0);
    ID3D11RenderTargetView *target_view;
    check(gpu.device->CreateRenderTargetView(target, nullptr, &target_view), "BgrxRTV");
    draw(gpu, target_view, width, height, gpu.draw_level, view, level, 1, nullptr);
    drawn.push_back(read_level(gpu, target, 0, width, height, DXGI_FORMAT_R8G8B8A8_UNORM));
    target_view->Release();
    target->Release();
    Pixels expected = model;
    for (UINT &value : expected) value = sampled(BGRX, value);
    const unsigned wrong = differing(drawn.back(), expected);
    std::printf("%s %s %ux%u: draw wrong=%u of %u\n", gpu.warp ? "warp" : "vgpu", what,
        width, height, wrong, width * height);
    failures += wrong != 0;
}

static void write_box(Pixels &model, UINT width, const D3D11_BOX &box, const Pixels &part)
{
    for (UINT y = box.top; y < box.bottom; ++y)
        std::memcpy(&model[y * width + box.left],
            &part[(y - box.top) * (box.right - box.left)], (box.right - box.left) * 4);
}

// A 1280x800 chain: every level and a box of level 1, written while queued work
// samples the texture.
static void run_bgrx_chain(Gpu &gpu, std::vector<Pixels> &drawn)
{
    const UINT count = levels_of(WIDTH, HEIGHT);
    std::vector<Pixels> model(count);
    std::vector<D3D11_SUBRESOURCE_DATA> initial(count);
    for (UINT level = 0; level < count; ++level) {
        model[level] = filled(1, level, side(WIDTH, level), side(HEIGHT, level));
        initial[level] = {model[level].data(), side(WIDTH, level) * 4, 0};
    }
    ID3D11Texture2D *chain = texture(gpu, WIDTH, HEIGHT, 0, 1, BGRX, D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE, 0, 0, initial.data());
    ID3D11ShaderResourceView *view;
    check(gpu.device->CreateShaderResourceView(chain, nullptr, &view), "BgrxChainSRV");
    calibrate(gpu, view);
    draw(gpu, gpu.before_view, 1, 1, gpu.witness, view, 0, 1, nullptr);
    wait_idle(gpu);

    char what[96];
    for (UINT level = 0; level < count; ++level) {
        const UINT width = side(WIDTH, level), height = side(HEIGHT, level);
        const Pixels next = filled(2, level, width, height);
        const auto update = [&] {
            gpu.context->UpdateSubresource(chain, level, nullptr, next.data(), width * 4, 0);
        };
        const auto restore = [&] {
            gpu.context->UpdateSubresource(chain, level, nullptr, model[level].data(),
                width * 4, 0);
        };
        const UINT old_texel = sampled(BGRX, model[level][0]);
        const UINT new_texel = sampled(BGRX, next[0]);
        const Timing t = level ?
            under_long_load(gpu, view, level, old_texel, new_texel, update, restore) :
            under_load(gpu, view, level, old_texel, new_texel, update);
        model[level] = next;
        std::snprintf(what, sizeof(what), "BGRX8 chain update level %u %ux%u", level, width,
            height);
        report(gpu, what, t, level != 0);
    }
    const D3D11_BOX box = {3, 5, 0, 77, 41, 1};
    const Pixels part = filled(3, 1, box.right - box.left, box.bottom - box.top);
    const Timing t = under_long_load(gpu, view, 1, sampled(BGRX, model[1][0]),
        sampled(BGRX, model[1][0]), [&] {
            gpu.context->UpdateSubresource(chain, 1, &box, part.data(),
                (box.right - box.left) * 4, 0);
        }, [&] {
            gpu.context->UpdateSubresource(chain, 1, nullptr, model[1].data(),
                side(WIDTH, 1) * 4, 0);
        });
    write_box(model[1], side(WIDTH, 1), box, part);
    report(gpu, "BGRX8 chain update level 1 box (3,5)-(77,41)", t, true);
    for (UINT level = 0; level < count; ++level) {
        std::snprintf(what, sizeof(what), "BGRX8 chain level %u", level);
        judge_drawn(gpu, view, level, side(WIDTH, level), side(HEIGHT, level), model[level],
            what, drawn);
    }
    view->Release();
    chain->Release();
}

// A single level: the whole of it, then a box wider than one ring surface. Each
// is drawn before the next one. The whole update of a level larger than the ring
// (judged == false) may wait.
static void run_bgrx_single(Gpu &gpu, UINT width, UINT height, bool judged,
    std::vector<Pixels> &drawn)
{
    Pixels model = filled(1, 0, width, height);
    const D3D11_SUBRESOURCE_DATA data = {model.data(), width * 4, 0};
    ID3D11Texture2D *single = texture(gpu, width, height, 1, 1, BGRX, D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE, 0, 0, &data);
    ID3D11ShaderResourceView *view;
    check(gpu.device->CreateShaderResourceView(single, nullptr, &view), "BgrxSingleSRV");
    draw(gpu, gpu.before_view, 1, 1, gpu.witness, view, 0, 1, nullptr);
    wait_idle(gpu);

    char what[96];
    const Pixels next = filled(2, 0, width, height);
    const auto update = [&] {
        gpu.context->UpdateSubresource(single, 0, nullptr, next.data(), width * 4, 0);
    };
    const auto restore = [&] {
        gpu.context->UpdateSubresource(single, 0, nullptr, model.data(), width * 4, 0);
    };
    const UINT old_texel = sampled(BGRX, model[0]), new_texel = sampled(BGRX, next[0]);
    const Timing whole = judged ?
        under_long_load(gpu, view, 0, old_texel, new_texel, update, restore) :
        under_load(gpu, view, 0, old_texel, new_texel, update);
    model = next;
    std::snprintf(what, sizeof(what), "BGRX8 single %ux%u whole update", width, height);
    report(gpu, what, whole, judged);
    std::snprintf(what, sizeof(what), "BGRX8 single after the whole update");
    judge_drawn(gpu, view, 0, width, height, model, what, drawn);

    const D3D11_BOX box = {3, 5, 0, 3 + 547, 5 + 291, 1};
    const Pixels part = filled(3, 0, box.right - box.left, box.bottom - box.top);
    const Timing boxed = under_long_load(gpu, view, 0, sampled(BGRX, model[0]),
        sampled(BGRX, model[0]), [&] {
            gpu.context->UpdateSubresource(single, 0, &box, part.data(),
                (box.right - box.left) * 4, 0);
        }, [&] {
            gpu.context->UpdateSubresource(single, 0, nullptr, model.data(), width * 4, 0);
        });
    write_box(model, width, box, part);
    std::snprintf(what, sizeof(what), "BGRX8 single %ux%u box (3,5)-(550,296)", width, height);
    report(gpu, what, boxed, true);
    std::snprintf(what, sizeof(what), "BGRX8 single after the box");
    judge_drawn(gpu, view, 0, width, height, model, what, drawn);
    view->Release();
    single->Release();
}

static std::vector<Pixels> run_bgrx(Gpu &gpu)
{
    std::vector<Pixels> drawn;
    run_bgrx_chain(gpu, drawn);
    // 640x400 fits in the ring (four pieces of at most 512x256). 1280x800 takes
    // more pieces than the ring has surfaces.
    run_bgrx_single(gpu, 640, 400, true, drawn);
    run_bgrx_single(gpu, WIDTH, HEIGHT, false, drawn);
    run_control(gpu, DXGI_FORMAT_B8G8R8A8_UNORM, "B8G8R8A8");
    check_device(gpu, "BGRX8");
    return drawn;
}

int main(int argc, char **argv)
{
    enum class Mode { Default, Bgrx, LevelZero, SelfTest, Validate };
    Mode mode = Mode::Default;
    bool warp_only = false;
    char *path_arg = nullptr;
    unsigned pid = 0;
    probe_options options;
    if (!resource_parse(argc, argv, options, [&](int count, char *const *args) {
        if (mode != Mode::Default) return 0;
        if (!std::strcmp(args[0], "--bgrx")) {
            mode = Mode::Bgrx;
            return 1;
        }
        if (!std::strcmp(args[0], "--level-zero-self-test")) {
            mode = Mode::SelfTest;
            return 1;
        }
        if (count < 3) return 0;
        path_arg = args[2];
        if (!std::strcmp(args[0], "--level-zero")) {
            mode = Mode::LevelZero;
            warp_only = !std::strcmp(args[1], "warp");
            return warp_only || !std::strcmp(args[1], "paired") ? 3 : 0;
        }
        if (!std::strcmp(args[0], "--validate-level-zero-trace")) {
            mode = Mode::Validate;
            path_arg = args[1];
            return resource_uint(args[2], pid) && pid ? 3 : 0;
        }
        return 0;
    }) || !resource_adapter(options, warp_only) ||
        ((mode == Mode::SelfTest || mode == Mode::Validate) && options.adapter != PROBE_OURS))
        return resource_result("arguments", 2);
    if (resource_wine_reference(options.adapter)) return resource_result("device creation", 2);
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (mode == Mode::SelfTest) return resource_result("level-zero self-test", level_zero_self_test());
    if (mode == Mode::Validate) return resource_result("level-zero trace", validate_level_zero_trace(path_arg, pid));
    const bool level_zero = mode == Mode::LevelZero;
    const char *output_path = options.out_dir ? options.out_dir : path_arg;
    if (level_zero) {
        const DWORD attributes = GetFileAttributesA(output_path);
        if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
            std::fprintf(stderr, "The raw-output directory must already exist\n");
            return resource_result("output directory", 2);
        }
    }
    const struct { DXGI_FORMAT format; const char *name; } formats[] = {
        {DXGI_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8"}, {DXGI_FORMAT_B8G8R8A8_UNORM, "B8G8R8A8"}};
    if (options.adapter != PROBE_OURS) {
        Gpu reference;
        open_gpu(reference, options.adapter);
        if (level_zero) {
            for (const auto &f : formats) {
                LevelZeroReceipt unused = {};
                probe_level_zero(reference, f.format, f.name, false, output_path, unused, nullptr, 0);
            }
        } else if (mode == Mode::Bgrx) {
            run_bgrx(reference);
        } else {
            for (const auto &f : formats) {
                run_format(reference, f.format, f.name);
                run_power_of_two(reference, f.format, f.name);
            }
        }
        resource_check(probe_d3d11_drain(reference.device, reference.context, 5000), "device drain");
        if (level_zero && options.adapter == PROBE_WARP)
            std::printf("%s level-zero WARP: %u failure(s)\n", failures ? "FAIL" : "PASS", failures);
        return resource_result("mip upload", failures ? 1 : 0);
    }
    if (level_zero) {
        Gpu ring, lock;
        // The UMD reads the flag at device creation. Each device retains its own value.
        if (!SetEnvironmentVariableW(L"OSVGPU_DIRECT_UPLOAD", L"1"))
            check(HRESULT_FROM_WIN32(GetLastError()), "Enable direct upload");
        open_gpu(ring, PROBE_OURS);
        if (!SetEnvironmentVariableW(L"OSVGPU_DIRECT_UPLOAD", L"0"))
            check(HRESULT_FROM_WIN32(GetLastError()), "Disable direct upload");
        open_gpu(lock, PROBE_OURS);
        const HMODULE umd = GetModuleHandleW(L"osvgpu-wddm-umd.dll");
        const auto address = umd ? GetProcAddress(umd, "OsvgpuLevelZeroUploadProbe") : nullptr;
        LevelZeroProbe probe = nullptr;
        static_assert(sizeof(probe) == sizeof(address));
        std::memcpy(&probe, &address, sizeof(probe));
        if (!probe) {
            std::puts("FAIL level-zero paired: loaded UMD has no probe export");
            return resource_result("mip upload", 2);
        }
        WCHAR path[MAX_PATH];
        const DWORD length = GetModuleFileNameW(umd, path, ARRAYSIZE(path));
        if (!length || length >= ARRAYSIZE(path)) return resource_result("mip upload", 2);
        std::printf("loaded_umd=%ls\n", path);
        UINT sequence = 0;
        for (const auto &f : formats) {
            LevelZeroReceipt positive = {};
            const auto uploaded = probe_level_zero(ring, f.format, f.name, false,
                output_path, positive, probe, ++sequence);
            const auto locked = probe_level_zero(lock, f.format, f.name, true,
                output_path, positive, probe, ++sequence);
            for (size_t level = 0; level < uploaded.size(); ++level) {
                const unsigned apart = differing(uploaded[level], locked[level]);
                std::printf("%s level %zu ring vs lock: differ=%u\n", f.name, level, apart);
                failures += apart != 0;
            }
        }
        std::printf("%s level-zero byte and KMD checks: %u failure(s)\n",
            failures ? "FAIL" : "PASS", failures);
        return resource_result("mip upload", failures ? 1 : 0);
    }

    Gpu vgpu, warp;
    open_gpu(vgpu, PROBE_OURS);
    open_gpu(warp, PROBE_WARP);

    if (mode == Mode::Bgrx) {
        const std::vector<Pixels> ours = run_bgrx(vgpu), theirs = run_bgrx(warp);
        unsigned apart = 0;
        size_t texels = 0;
        for (size_t i = 0; i < ours.size(); ++i) {
            apart += differing(ours[i], theirs[i]);
            texels += ours[i].size();
        }
        std::printf("BGRX8 vs warp: draw differ=%u of %zu texels in %zu draws\n", apart, texels,
            ours.size());
        failures += apart != 0;
        resource_check(probe_d3d11_drain(vgpu.device, vgpu.context, 5000), "device drain");
        resource_check(probe_d3d11_drain(warp.device, warp.context, 5000), "device drain");
        std::printf("%s bgrx upload: %u failure(s)\n", failures ? "FAIL" : "PASS", failures);
        return resource_result("mip upload", failures ? 1 : 0);
    }
    for (const auto &f : formats) {
        const Result ours = run_format(vgpu, f.format, f.name);
        const Result theirs = run_format(warp, f.format, f.name);
        for (size_t level = 0; level < ours.read.size(); ++level) {
            const unsigned read = differing(ours.read[level], theirs.read[level]);
            const unsigned drawn = differing(ours.drawn[level], theirs.drawn[level]);
            std::printf("%s level %zu vs warp: read-back differ=%u draw differ=%u "
                "of %zu texels\n", f.name, level, read, drawn, ours.read[level].size());
            failures += read != 0;
            failures += drawn != 0;
        }
        char name[48];
        std::snprintf(name, sizeof(name), "%s %ux%u", f.name, WIDTH, HEIGHT);
        compare_generated(name, ours.generated, theirs.generated);
        const std::vector<Pixels> ours_two = run_power_of_two(vgpu, f.format, f.name);
        const std::vector<Pixels> theirs_two = run_power_of_two(warp, f.format, f.name);
        std::snprintf(name, sizeof(name), "%s 1024x512", f.name);
        compare_generated(name, ours_two, theirs_two);
    }
    resource_check(probe_d3d11_drain(vgpu.device, vgpu.context, 5000), "device drain");
    resource_check(probe_d3d11_drain(warp.device, warp.context, 5000), "device drain");
    std::printf("%s mip upload: %u failure(s)\n", failures ? "FAIL" : "PASS", failures);
    return resource_result("mip upload", failures ? 1 : 0);
}
