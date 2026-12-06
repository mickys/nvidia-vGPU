// SPDX-License-Identifier: MIT
// UpdateSubresource of a rectangle on sRGB and typeless RGBA8 and BGRA8
// textures the GPU has used (card #132), with an RGBA8 UNORM control. Each
// texture is made with initial data, once to sample and once to sample and
// render to. Draws that sample it, meant to run for tens of milliseconds, are
// queued, the update is made right after, and a staging copy must hold the new
// rectangle and, everywhere else, the initial data, byte for byte. A draw queued
// before the update must still see the old texel and one queued after it the new
// texel. The load is sized once, at the start; the timing line says whether it
// ran long enough ("unmeasurable": nothing shows the draws were still running).
//
// Usage: test_d3d11_format_upload [--warp]
// Judged: every byte, both witness draws, the device still there. Recorded: how
// long the update took beside the queued work. A lock waits for that work.
// Exit 0: all correct. 1: a call failed or a byte differed. 2: setup failure.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "native_harness/d3d.h"

static const UINT WIDTH = 256, HEIGHT = 128, LOAD_SIZE = 2048;
// The rectangle: not at the origin, not a whole tile, wider source pitch.
static const UINT LEFT = 41, TOP = 23, ACROSS = 99, DOWN = 70, SOURCE_PITCH = ACROSS * 4 + 52;

static const char shader[] = R"(
Texture2D source : register(t0);
SamplerState point_sampler : register(s0);
float4 vs(uint id : SV_VertexID) : SV_Position
{
    return float4(id == 2 ? 3 : -1, id == 1 ? 3 : -1, 0, 1);
}
// The load adds almost nothing per instance but reads the texture every pixel.
float4 load(float4 p : SV_Position) : SV_Target
{
    return source.Sample(point_sampler, float2(0.5 / 256.0, 0.5 / 128.0)) / 255.0;
}
// The first texel of the rectangle.
float4 witness(float4 p : SV_Position) : SV_Target
{
    return source.Load(int3(41, 23, 0));
}
)";

static ID3D11Device *device;
static ID3D11DeviceContext *context;
static ID3D11Query *query;
static ID3D11VertexShader *vertex_shader;
static ID3D11PixelShader *load_shader, *witness_shader;
static unsigned failures, checks;

static void need(HRESULT status, const char *what)
{
    if (SUCCEEDED(status)) return;
    printf("%s failed hr=0x%08lx removed_reason=0x%08lx\n", what,
        static_cast<unsigned long>(status),
        static_cast<unsigned long>(device ? device->GetDeviceRemovedReason() : S_OK));
    probe_result(stdout, "setup", false);
    std::exit(probe_finish(stdout, 2));
}

static bool ok(HRESULT status, const char *what)
{
    if (SUCCEEDED(status)) return true;
    printf("%s failed hr=0x%08lx\n", what, static_cast<unsigned long>(status));
    ++failures;
    return false;
}

static void report(const char *name, const char *what, size_t wrong, size_t total)
{
    ++checks;
    printf("check %s, %s wrong=%zu of %zu\n", name, what, wrong, total);
    if (wrong) ++failures;
}

static double now_ms()
{
    static LARGE_INTEGER frequency;
    if (!frequency.QuadPart) QueryPerformanceFrequency(&frequency);
    LARGE_INTEGER value;
    QueryPerformanceCounter(&value);
    return value.QuadPart * 1e3 / frequency.QuadPart;
}

static void wait_idle()
{
    context->End(query);
    context->Flush();
    BOOL done = FALSE;
    HRESULT status;
    while ((status = context->GetData(query, &done, sizeof(done), 0)) == S_FALSE) Sleep(0);
    need(status, "GetData");
}

// Bytes in memory order; every byte of every texel and both salts differ.
static void texel_bytes(UINT salt, UINT x, UINT y, BYTE out[4])
{
    out[0] = static_cast<BYTE>(x * 7u + y * 3u + salt);
    out[1] = static_cast<BYTE>(x * 5u + y * 11u + salt * 3u + 1u);
    out[2] = static_cast<BYTE>(x * 13u + y * 29u + salt * 5u + 2u);
    out[3] = static_cast<BYTE>(x + y * 17u + salt * 7u + 3u);
}

static ID3D11RenderTargetView *make_target(UINT extent, DXGI_FORMAT format, ID3D11Texture2D **out)
{
    const D3D11_TEXTURE2D_DESC desc = {extent, extent, 1, 1, format, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    need(device->CreateTexture2D(&desc, nullptr, out), "CreateTarget");
    ID3D11RenderTargetView *view = nullptr;
    need(device->CreateRenderTargetView(*out, nullptr, &view), "CreateRTV");
    return view;
}

static void draw(ID3D11RenderTargetView *target, UINT extent, ID3D11PixelShader *pixel,
    ID3D11ShaderResourceView *source, UINT instances, ID3D11BlendState *blend)
{
    const D3D11_VIEWPORT viewport = {0, 0, float(extent), float(extent), 0, 1};
    context->OMSetRenderTargets(1, &target, nullptr);
    context->OMSetBlendState(blend, nullptr, ~0u);
    context->RSSetViewports(1, &viewport);
    context->VSSetShader(vertex_shader, nullptr, 0);
    context->PSSetShader(pixel, nullptr, 0);
    context->PSSetShaderResources(0, 1, &source);
    context->DrawInstanced(3, instances, 0, 0);
    ID3D11ShaderResourceView *none = nullptr;
    context->PSSetShaderResources(0, 1, &none);
}

static bool read_pixel(ID3D11Texture2D *target, ID3D11Texture2D *staging, BYTE out[4])
{
    context->CopyResource(staging, target);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (!ok(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped), "MapWitness")) return false;
    memcpy(out, mapped.pData, 4);
    context->Unmap(staging, 0);
    return true;
}

struct format_case {
    const char *name;
    DXGI_FORMAT texture, view;
};

static ID3D11RenderTargetView *load_view, *before_view, *after_view;
static ID3D11Texture2D *load_target, *before_target, *after_target, *pixel_staging;
static ID3D11BlendState *additive;
static UINT load_instances;

// What a witness draw writes into its RGBA8 UNORM pixel for a texel with these
// memory bytes, read through a view of this format.
static void sampled_value(DXGI_FORMAT view, const BYTE memory[4], double out[4])
{
    const bool bgra = view == DXGI_FORMAT_B8G8R8A8_UNORM ||
        view == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    const bool srgb = view == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
        view == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    const BYTE rgba[4] = {memory[bgra ? 2 : 0], memory[1], memory[bgra ? 0 : 2], memory[3]};
    for (UINT i = 0; i < 4; ++i) {
        double value = rgba[i] / 255.0;
        if (srgb && i < 3)
            value = value <= 0.04045 ? value / 12.92 : pow((value + 0.055) / 1.055, 2.4);
        out[i] = value * 255.0;
    }
}

static unsigned witness_wrong(const char *name, const char *what, DXGI_FORMAT view,
    const BYTE memory[4], const BYTE got[4])
{
    double want[4];
    sampled_value(view, memory, want);
    unsigned wrong = 0;
    // sRGB decode has a tolerance in D3D; allow one step either way.
    for (UINT i = 0; i < 4; ++i) wrong += got[i] > want[i] + 1.0 || got[i] < want[i] - 1.0;
    printf("witness %s %s got=%u,%u,%u,%u want=%.1f,%.1f,%.1f,%.1f\n", name, what,
        got[0], got[1], got[2], got[3], want[0], want[1], want[2], want[3]);
    return wrong;
}

static void run(const format_case &format, bool render_target)
{
    char name[96];
    snprintf(name, sizeof(name), "%s %s", format.name,
        render_target ? "SRV+RT" : "SRV");
    std::vector<BYTE> initial(WIDTH * HEIGHT * 4), want;
    for (UINT y = 0; y < HEIGHT; ++y)
        for (UINT x = 0; x < WIDTH; ++x) texel_bytes(17, x, y, &initial[(y * WIDTH + x) * 4]);
    want = initial;
    std::vector<BYTE> source(size_t(SOURCE_PITCH) * DOWN, 0xcd);
    for (UINT y = 0; y < DOWN; ++y)
        for (UINT x = 0; x < ACROSS; ++x) {
            BYTE *at = &source[size_t(y) * SOURCE_PITCH + x * 4];
            texel_bytes(140, x, y, at);
            memcpy(&want[((TOP + y) * WIDTH + LEFT + x) * 4], at, 4);
        }

    D3D11_TEXTURE2D_DESC desc = {WIDTH, HEIGHT, 1, 1, format.texture, {1, 0},
        D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE | (render_target ? UINT(D3D11_BIND_RENDER_TARGET) : 0u), 0, 0};
    const D3D11_SUBRESOURCE_DATA data = {initial.data(), WIDTH * 4, 0};
    ID3D11Texture2D *texture = nullptr, *staging = nullptr;
    if (!ok(device->CreateTexture2D(&desc, &data, &texture), "CreateTexture2D")) {
        report(name, "texture created", 1, 1);
        return;
    }
    const D3D11_SHADER_RESOURCE_VIEW_DESC view_desc = [&] {
        D3D11_SHADER_RESOURCE_VIEW_DESC out = {};
        out.Format = format.view;
        out.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        out.Texture2D.MipLevels = 1;
        return out;
    }();
    ID3D11ShaderResourceView *view = nullptr;
    if (!ok(device->CreateShaderResourceView(texture, &view_desc, &view), "CreateSRV")) {
        report(name, "view created", 1, 1);
        texture->Release();
        return;
    }
    wait_idle();

    // The GPU uses the texture, and goes on using it while the update is made.
    const double start = now_ms();
    draw(load_view, LOAD_SIZE, load_shader, view, load_instances, additive);
    draw(before_view, 1, witness_shader, view, 1, nullptr);
    context->Flush();
    const D3D11_BOX box = {LEFT, TOP, 0, LEFT + ACROSS, TOP + DOWN, 1};
    const double queued = now_ms();
    context->UpdateSubresource(texture, 0, &box, source.data(), SOURCE_PITCH, 0);
    const double call_ms = now_ms() - queued;
    draw(after_view, 1, witness_shader, view, 1, nullptr);
    wait_idle();
    const double work_ms = now_ms() - start;
    printf("timing %s update_call_ms=%.3f gpu_work_ms=%.1f %s\n", name, call_ms, work_ms,
        work_ms < 20.0 ? "unmeasurable" : call_ms > work_ms / 4.0 ? "waited" : "no-wait");

    BYTE got[4];
    unsigned wrong = 1;
    if (read_pixel(before_target, pixel_staging, got))
        wrong = witness_wrong(name, "draw-before", format.view,
            &initial[(TOP * WIDTH + LEFT) * 4], got);
    report(name, "draw queued before the update sees the old texel", wrong, 4);
    wrong = 1;
    if (read_pixel(after_target, pixel_staging, got))
        wrong = witness_wrong(name, "draw-after", format.view,
            &want[(TOP * WIDTH + LEFT) * 4], got);
    report(name, "draw queued after the update sees the new texel", wrong, 4);

    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    size_t bytes_wrong = want.size();
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (ok(device->CreateTexture2D(&desc, nullptr, &staging), "CreateStaging")) {
        context->CopyResource(staging, texture);
        if (ok(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped), "MapStaging")) {
            bytes_wrong = 0;
            for (UINT y = 0; y < HEIGHT; ++y) {
                const BYTE *row = static_cast<const BYTE *>(mapped.pData) +
                    size_t(y) * mapped.RowPitch;
                for (UINT x = 0; x < WIDTH * 4; ++x) {
                    if (row[x] == want[size_t(y) * WIDTH * 4 + x]) continue;
                    if (!bytes_wrong)
                        printf("first_wrong %s x=%u y=%u byte=%u got=%02x want=%02x\n", name,
                            x / 4, y, x % 4, row[x], want[size_t(y) * WIDTH * 4 + x]);
                    ++bytes_wrong;
                }
            }
            context->Unmap(staging, 0);
        }
        staging->Release();
    }
    report(name, "bytes after the update, readback", bytes_wrong, want.size());
    const HRESULT removed = device->GetDeviceRemovedReason();
    printf("removed_reason %s 0x%08lx\n", name, static_cast<unsigned long>(removed));
    report(name, "device still there", removed != S_OK, 1);
    view->Release();
    texture->Release();
}

static int parse_warp(int, char *const argv[], void *data)
{
    auto &warp = *static_cast<bool *>(data);
    if (warp || strcmp(argv[0], "--warp")) return 0;
    warp = true;
    return 1;
}

int main(int argc, char **argv)
{
    const int identity = probe_reference_identity(argc, argv);
    if (identity >= 0) return identity;

    bool warp_alias = false;
    probe_options options;
    if (!probe_parse(argc, argv, parse_warp, &warp_alias, &options) ||
        (warp_alias && options.adapter != PROBE_OURS)) {
        probe_result(stdout, "arguments", false);
        return probe_finish(stdout, 2);
    }
    if (warp_alias) options.adapter = PROBE_WARP;
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0};
    const HRESULT status = probe_d3d11_create(options.adapter, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        levels, ARRAYSIZE(levels), &device, &context);
    if (FAILED(status)) {
        fprintf(stderr, "D3D11CreateDevice failed hr=0x%08lx\n", static_cast<unsigned long>(status));
        probe_result(stdout, "device creation", false);
        return probe_finish(stdout, 2);
    }
    printf("feature level 0x%x\n", device->GetFeatureLevel());

    const char *const entries[] = {"vs", "load", "witness"};
    ID3DBlob *code[3] = {};
    for (UINT i = 0; i < 3; ++i)
        need(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, entries[i],
            i ? "ps_4_0" : "vs_4_0", 0, 0, &code[i], nullptr), "D3DCompile");
    need(device->CreateVertexShader(code[0]->GetBufferPointer(), code[0]->GetBufferSize(),
        nullptr, &vertex_shader), "CreateVertexShader");
    ID3D11PixelShader **pixels[] = {&load_shader, &witness_shader};
    for (UINT i = 0; i < 2; ++i)
        need(device->CreatePixelShader(code[i + 1]->GetBufferPointer(),
            code[i + 1]->GetBufferSize(), nullptr, pixels[i]), "CreatePixelShader");
    const D3D11_SAMPLER_DESC sampler_desc = {D3D11_FILTER_MIN_MAG_MIP_POINT,
        D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP,
        0, 1, D3D11_COMPARISON_NEVER, {0, 0, 0, 0}, 0, D3D11_FLOAT32_MAX};
    ID3D11SamplerState *sampler = nullptr;
    need(device->CreateSamplerState(&sampler_desc, &sampler), "CreateSamplerState");
    D3D11_BLEND_DESC blend_desc = {};
    blend_desc.RenderTarget[0] = {TRUE, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD,
        D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
    need(device->CreateBlendState(&blend_desc, &additive), "CreateBlendState");
    const D3D11_QUERY_DESC query_desc = {D3D11_QUERY_EVENT, 0};
    need(device->CreateQuery(&query_desc, &query), "CreateQuery");
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->PSSetSamplers(0, 1, &sampler);
    load_view = make_target(LOAD_SIZE, DXGI_FORMAT_R8G8B8A8_UNORM, &load_target);
    before_view = make_target(1, DXGI_FORMAT_R8G8B8A8_UNORM, &before_target);
    after_view = make_target(1, DXGI_FORMAT_R8G8B8A8_UNORM, &after_target);
    const D3D11_TEXTURE2D_DESC pixel_desc = {1, 1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
    need(device->CreateTexture2D(&pixel_desc, nullptr, &pixel_staging), "CreatePixelStaging");

    // About 80 ms of queued work, well under the two second timeout.
    const D3D11_TEXTURE2D_DESC probe_desc = {WIDTH, HEIGHT, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM,
        {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture2D *probe = nullptr;
    ID3D11ShaderResourceView *probe_view = nullptr;
    need(device->CreateTexture2D(&probe_desc, nullptr, &probe), "CreateProbe");
    need(device->CreateShaderResourceView(probe, nullptr, &probe_view), "CreateProbeSRV");
    draw(load_view, LOAD_SIZE, load_shader, probe_view, 1, additive);
    wait_idle();
    const double start = now_ms();
    draw(load_view, LOAD_SIZE, load_shader, probe_view, 64, additive);
    wait_idle();
    const double sample_ms = now_ms() - start;
    load_instances = options.adapter != PROBE_OURS ? 8 : static_cast<UINT>(std::min(8192.0,
        std::max(64.0, 64.0 * 80.0 / std::max(sample_ms, 0.5))));
    printf("load instances=%u sample_64_ms=%.2f\n", load_instances, sample_ms);

    static const format_case formats[] = {
        {"RGBA8_UNORM-control", DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM},
        {"RGBA8_SRGB", DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB},
        {"RGBA8_TYPELESS(sRGB view)", DXGI_FORMAT_R8G8B8A8_TYPELESS,
            DXGI_FORMAT_R8G8B8A8_UNORM_SRGB},
        {"BGRA8_SRGB", DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB},
        {"BGRA8_TYPELESS(UNORM view)", DXGI_FORMAT_B8G8R8A8_TYPELESS,
            DXGI_FORMAT_B8G8R8A8_UNORM},
    };
    for (const format_case &format : formats)
        for (int render_target = 0; render_target < 2; ++render_target)
            run(format, render_target != 0);
    const HRESULT removed = device->GetDeviceRemovedReason();
    printf("%s checks=%u failures=%u removed_reason=0x%08lx\n",
        failures || removed != S_OK ? "FAIL" : "PASS", checks, failures,
        static_cast<unsigned long>(removed));
    if (SUCCEEDED(removed)) need(probe_d3d11_drain(device, context, 5000), "drain");
    const bool passed = !failures && removed == S_OK;
    probe_result(stdout, "format upload", passed);
    return probe_finish(stdout, passed ? 0 : 1);
}
