// SPDX-License-Identifier: MIT
// test_d3d11_default_sampler.cpp through the Direct3D 10 runtime: a shader that
// samples through an empty sampler slot must get Direct3D's default state.
//
// Usage: test_d3d10_default_sampler [--empty-slot] [--reference warp|basic-render]
// --warp is a compatibility alias for --reference warp.
// --empty-slot draws with nothing bound to the sampled Texture2D slot, once
// sampling and once asking for its size, and prints what each drew; it judges
// nothing. Run it on the vGPU and with --warp and compare the lines.
// Exit 0: all pixels as expected. Exit 1: wrong pixels. Exit 2: setup failure.
#include <windows.h>
#include <d3d10.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <cfloat>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "native_harness/d3d.h"

static const char shader[] = R"(
Texture2D image : register(t0);
SamplerState state : register(s0);
struct Vertex { float4 position : SV_Position; float2 uv : TEXCOORD0; };
Vertex vs(float2 p : POSITION, float2 uv : TEXCOORD0)
{
    Vertex v;
    v.position = float4(p, 0, 1);
    v.uv = uv;
    return v;
}
float4 ps(Vertex v) : SV_Target { return image.Sample(state, v.uv); }
float4 ps_size(Vertex v) : SV_Target
{
    uint w, h, m;
    image.GetDimensions(0, w, h, m);
    return float4(0, w / 255.0, h / 255.0, m / 255.0);
}
)";

static const UINT EXTENT = 64, TEXELS = 4, MIP_EXTENT = 64, MIP_LEVELS = 7;
static ID3D10Device *device;

struct ProbeError { const char *operation; };

static void check(HRESULT hr, const char *operation)
{
    if (FAILED(hr)) {
        std::fprintf(stderr, "%s failed (0x%08lx)\n", operation, static_cast<unsigned long>(hr));
        throw ProbeError{operation};
    }
}

// R, G, B, A in memory order, as DXGI_FORMAT_R8G8B8A8_UNORM stores them.
static UINT rgba(UINT r, UINT g, UINT b) { return r | (g << 8) | (b << 16) | 0xff000000u; }
static UINT texel(UINT x, UINT y) { return rgba(20 + x * 70, 20 + y * 70, 40 + (x ^ y) * 50); }
static UINT level_color(UINT level) { return rgba(10 + level * 35, 250 - level * 35, 90 + level * 20); }

static ID3D10ShaderResourceView *texture(UINT extent, UINT levels, bool by_level)
{
    std::vector<std::vector<UINT>> pixels(levels);
    std::vector<D3D10_SUBRESOURCE_DATA> initial(levels);
    for (UINT level = 0; level < levels; ++level) {
        const UINT size = extent >> level;
        for (UINT y = 0; y < size; ++y)
            for (UINT x = 0; x < size; ++x)
                pixels[level].push_back(by_level ? level_color(level) : texel(x, y));
        initial[level] = {pixels[level].data(), size * 4, 0};
    }
    D3D10_TEXTURE2D_DESC desc = {extent, extent, levels, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D10_USAGE_DEFAULT, D3D10_BIND_SHADER_RESOURCE, 0, 0};
    ID3D10Texture2D *resource = nullptr;
    check(device->CreateTexture2D(&desc, initial.data(), &resource), "CreateTexture");
    ID3D10ShaderResourceView *view = nullptr;
    check(device->CreateShaderResourceView(resource, nullptr, &view), "CreateSRV");
    resource->Release();
    return view;
}

static ID3D10SamplerState *sampler(D3D10_FILTER filter, D3D10_TEXTURE_ADDRESS_MODE address)
{
    D3D10_SAMPLER_DESC desc = {filter, address, address, address, 0, 1, D3D10_COMPARISON_NEVER,
        {1, 1, 1, 1}, -FLT_MAX, FLT_MAX};
    ID3D10SamplerState *result = nullptr;
    check(device->CreateSamplerState(&desc, &result), "CreateSamplerState");
    return result;
}

struct Canvas {
    ID3D10Texture2D *target, *staging;
    ID3D10RenderTargetView *view;
};

// One quad over the whole target with texture coordinates from low to high.
// With set_sampler false the sampler slot is left as it is.
static std::vector<UINT> draw(const Canvas &canvas, ID3D10Buffer *vertices,
    ID3D10ShaderResourceView *image, ID3D10SamplerState *state, UINT viewport, float low, float high,
    bool set_sampler = true)
{
    const float quad[6][4] = {
        {-1, 1, low, low}, {1, 1, high, low}, {-1, -1, low, high},
        {-1, -1, low, high}, {1, 1, high, low}, {1, -1, high, high},
    };
    void *bytes = nullptr;
    check(vertices->Map(D3D10_MAP_WRITE_DISCARD, 0, &bytes), "MapVertices");
    std::memcpy(bytes, quad, sizeof(quad));
    vertices->Unmap();
    const float magenta[4] = {1, 0, 1, 1};
    device->ClearRenderTargetView(canvas.view, magenta);
    device->OMSetRenderTargets(1, &canvas.view, nullptr);
    const D3D10_VIEWPORT port = {0, 0, viewport, viewport, 0, 1};
    device->RSSetViewports(1, &port);
    device->PSSetShaderResources(0, 1, &image);
    if (set_sampler) device->PSSetSamplers(0, 1, &state);
    device->Draw(6, 0);
    device->CopyResource(canvas.staging, canvas.target);
    D3D10_MAPPED_TEXTURE2D mapped = {};
    check(canvas.staging->Map(0, D3D10_MAP_READ, 0, &mapped), "MapReadback");
    std::vector<UINT> out(viewport * viewport);
    for (UINT y = 0; y < viewport; ++y)
        std::memcpy(&out[y * viewport], static_cast<const char *>(mapped.pData) + y * mapped.RowPitch,
            viewport * 4);
    canvas.staging->Unmap(0);
    return out;
}

static unsigned long long hash(const std::vector<UINT> &pixels)
{
    unsigned long long h = 1469598103934665603ull;
    for (UINT value : pixels) h = (h ^ value) * 1099511628211ull;
    return h;
}

static bool close_to(UINT a, UINT b)
{
    for (UINT shift = 0; shift < 32; shift += 8)
        if (std::abs(static_cast<int>((a >> shift) & 255) - static_cast<int>((b >> shift) & 255)) > 1)
            return false;
    return true;
}

static int failures;
static void expect(bool condition, const char *what)
{
    std::printf("%s %s\n", condition ? "ok  " : "FAIL", what);
    failures += !condition;
}

static int run_sampler(probe_adapter adapter, bool empties)
{
    check(probe_d3d10_create(adapter, 0, &device), "device creation");

    ID3DBlob *vs_code = nullptr, *ps_code = nullptr;
    check(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "vs", "vs_4_0", 0, 0,
        &vs_code, nullptr), "CompileVS");
    check(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "ps", "ps_4_0", 0, 0,
        &ps_code, nullptr), "CompilePS");
    ID3D10VertexShader *vs;
    ID3D10PixelShader *ps;
    ID3D10InputLayout *layout;
    check(device->CreateVertexShader(vs_code->GetBufferPointer(), vs_code->GetBufferSize(), &vs),
        "CreateVertexShader");
    check(device->CreatePixelShader(ps_code->GetBufferPointer(), ps_code->GetBufferSize(), &ps),
        "CreatePixelShader");
    const D3D10_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D10_INPUT_PER_VERTEX_DATA, 0},
    };
    check(device->CreateInputLayout(elements, 2, vs_code->GetBufferPointer(),
        vs_code->GetBufferSize(), &layout), "CreateInputLayout");
    D3D10_BUFFER_DESC vertex_desc = {96, D3D10_USAGE_DYNAMIC, D3D10_BIND_VERTEX_BUFFER,
        D3D10_CPU_ACCESS_WRITE, 0};
    ID3D10Buffer *vertices;
    check(device->CreateBuffer(&vertex_desc, nullptr, &vertices), "CreateVertices");

    Canvas canvas;
    D3D10_TEXTURE2D_DESC desc = {EXTENT, EXTENT, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D10_USAGE_DEFAULT, D3D10_BIND_RENDER_TARGET, 0, 0};
    check(device->CreateTexture2D(&desc, nullptr, &canvas.target), "CreateTarget");
    desc.Usage = D3D10_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    check(device->CreateTexture2D(&desc, nullptr, &canvas.staging), "CreateStaging");
    check(device->CreateRenderTargetView(canvas.target, nullptr, &canvas.view), "CreateRTV");
    D3D10_RASTERIZER_DESC raster_desc = {D3D10_FILL_SOLID, D3D10_CULL_NONE, FALSE, 0, 0, 0, TRUE,
        FALSE, FALSE, FALSE};
    ID3D10RasterizerState *raster;
    check(device->CreateRasterizerState(&raster_desc, &raster), "CreateRasterizerState");

    const UINT stride = 16, offset = 0;
    device->IASetInputLayout(layout);
    device->IASetVertexBuffers(0, 1, &vertices, &stride, &offset);
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    device->VSSetShader(vs);
    device->PSSetShader(ps);
    device->RSSetState(raster);

    ID3D10SamplerState *explicit_default =
        sampler(D3D10_FILTER_MIN_MAG_MIP_LINEAR, D3D10_TEXTURE_ADDRESS_CLAMP);
    ID3D10SamplerState *point_wrap =
        sampler(D3D10_FILTER_MIN_MAG_MIP_POINT, D3D10_TEXTURE_ADDRESS_WRAP);
    ID3D10ShaderResourceView *colors = texture(TEXELS, 1, false);

    if (empties) {
        ID3DBlob *size_code = nullptr;
        check(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "ps_size",
            "ps_4_0", 0, 0, &size_code, nullptr), "CompileSizePS");
        ID3D10PixelShader *size;
        check(device->CreatePixelShader(size_code->GetBufferPointer(),
            size_code->GetBufferSize(), &size), "CreateSizePixelShader");
        const struct { const char *name; ID3D10PixelShader *ps; } reads[] = {
            {"Texture2D sample", ps}, {"Texture2D size", size}};
        for (const auto &r : reads) {
            device->PSSetShader(r.ps);
            const auto with = draw(canvas, vertices, colors, explicit_default, EXTENT, 0.0f, 1.0f);
            const auto empty = draw(canvas, vertices, nullptr, explicit_default, EXTENT, 0.0f, 1.0f);
            for (const auto *p : {&with, &empty}) {
                UINT cleared = 0, nonzero = 0;
                for (UINT value : *p) { cleared += value == 0xffff00ffu; nonzero += value != 0; }
                if (cleared == p->size())
                    std::printf("case D3D10 %s [%s]: draw dropped\n", r.name,
                        p == &with ? "bound" : "empty");
                else
                    std::printf("case D3D10 %s [%s]: drawn picture=%016llx nonzero=%u first=%08x\n",
                        r.name, p == &with ? "bound" : "empty", hash(*p), nonzero, (*p)[0]);
            }
        }
        std::printf("case D3D10 device removed reason: 0x%08lx\n",
            static_cast<unsigned long>(device->GetDeviceRemovedReason()));
        return 0;
    }

    // Magnified, with coordinates well outside 0..1 on every side. The first
    // draw is made before this device has ever set a sampler.
    const auto untouched = draw(canvas, vertices, colors, nullptr, EXTENT, -0.5f, 1.5f, false);
    const auto bound = draw(canvas, vertices, colors, explicit_default, EXTENT, -0.5f, 1.5f);
    const auto empty = draw(canvas, vertices, colors, nullptr, EXTENT, -0.5f, 1.5f);
    const auto other = draw(canvas, vertices, colors, point_wrap, EXTENT, -0.5f, 1.5f);
    const auto again = draw(canvas, vertices, colors, nullptr, EXTENT, -0.5f, 1.5f);
    device->ClearState();
    device->IASetInputLayout(layout);
    device->IASetVertexBuffers(0, 1, &vertices, &stride, &offset);
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    device->VSSetShader(vs);
    device->PSSetShader(ps);
    device->RSSetState(raster);
    const auto cleared = draw(canvas, vertices, colors, nullptr, EXTENT, -0.5f, 1.5f, false);
    std::printf("magnified bound=%016llx empty=%016llx point_wrap=%016llx empty_again=%016llx "
        "never_set=%016llx after_clear_state=%016llx\n",
        hash(bound), hash(empty), hash(other), hash(again), hash(untouched), hash(cleared));
    expect(untouched == bound, "slot never set draws the default picture");
    expect(cleared == bound, "slot reset by ClearState draws the default picture");
    expect(empty == bound, "empty slot draws the same picture as the default state bound");
    expect(again == bound, "slot emptied after another sampler draws the default picture");
    expect(other != bound, "the sampler state changes the picture (control)");
    const UINT last = EXTENT - 1, side = TEXELS - 1;
    expect(close_to(empty[0], texel(0, 0)) && close_to(empty[last], texel(side, 0)) &&
        close_to(empty[last * EXTENT], texel(0, side)) &&
        close_to(empty[last * EXTENT + last], texel(side, side)),
        "corners hold the edge texels (clamp)");
    UINT blended = 0;
    for (UINT value : empty) {
        bool exact = false;
        for (UINT i = 0; i < TEXELS * TEXELS; ++i)
            exact |= close_to(value, texel(i % TEXELS, i / TEXELS));
        blended += !exact;
    }
    std::printf("magnified pixels between texel colours: %u of %u\n", blended, EXTENT * EXTENT);
    expect(blended > 200, "pixels between texel centres are blends (linear)");

    // Eight texels per pixel: the default state must reach mip level 3.
    ID3D10ShaderResourceView *mips = texture(MIP_EXTENT, MIP_LEVELS, true);
    const auto mip_bound = draw(canvas, vertices, mips, explicit_default, 8, 0.0f, 1.0f);
    const auto mip_empty = draw(canvas, vertices, mips, nullptr, 8, 0.0f, 1.0f);
    std::printf("minified bound=%016llx empty=%016llx first=%08x expected=%08x\n",
        hash(mip_bound), hash(mip_empty), mip_empty[0], level_color(3));
    expect(mip_empty == mip_bound, "minified: empty slot matches the default state bound");
    bool level_three = true;
    for (UINT value : mip_empty) level_three &= close_to(value, level_color(3));
    expect(level_three, "minified: every pixel comes from mip level 3 (full level range)");

    const HRESULT removed = device->GetDeviceRemovedReason();
    std::printf("device_removed_reason=0x%08lx\n", static_cast<unsigned long>(removed));
    expect(removed == S_OK, "the device is still present");
    std::printf("%s: %d check(s) failed\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}

struct SamplerArgs {
    bool empty_slot = false;
    bool warp_alias = false;
};

static int parse_sampler_arg(int, char *const argv[], void *data)
{
    auto &args = *static_cast<SamplerArgs *>(data);
    if (!args.warp_alias && !std::strcmp(argv[0], "--warp")) {
        args.warp_alias = true;
        return 1;
    }
    if (!args.empty_slot && !std::strcmp(argv[0], "--empty-slot")) {
        args.empty_slot = true;
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    const int identity = probe_reference_identity(argc, argv);
    if (identity >= 0) return identity;

    SamplerArgs args;
    probe_options options;
    if (!probe_parse(argc, argv, parse_sampler_arg, &args, &options) ||
        (args.warp_alias && options.adapter != PROBE_OURS)) {
        probe_result(stdout, "arguments", false);
        return probe_finish(stdout, 2);
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const auto adapter = args.warp_alias ? PROBE_WARP : options.adapter;
    try {
        const int code = run_sampler(adapter, args.empty_slot);
        check(probe_d3d10_drain(device, 5000), "device drain");
        probe_result(stdout, "sampler", code == 0);
        return probe_finish(stdout, code);
    } catch (const ProbeError &error) {
        probe_result(stdout, error.operation, false);
        return probe_finish(stdout, 2);
    }
}
