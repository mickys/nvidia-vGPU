// SPDX-License-Identifier: MIT
// A8_UNORM and R8_UNORM render targets (card #170, native pass #206): the same
// operations run on the Open Source vGPU adapter and on WARP, and every texel
// read back is compared.
//
//   creation with initial data, ClearRenderTargetView, a draw of a pattern, a
//   draw limited by a scissor, blends, write masks, UpdateSubresource of a
//   rectangle followed by a blend over it, a copy into a second texture, and a
//   draw that samples the target into an RGBA8 target
//
// Judged exactly, except the blends marked "rounded": their exact result is not
// a multiple of 1/255, so they may differ from WARP by 1. The number of texels
// that differ and the largest difference are printed for every comparison.
// Also judged: a device is created at 10_1 and at 10_0 alone, and
// CheckFormatSupport reports a render target exactly when a texture with
// render-target and shader-resource binds can be created. The two devices that
// are compared are made with the feature level list 11_0, 10_1, 10_0 (a failure
// to make one ends the test), never with the runtime's default list.
//
// --mrt-d2d runs only the cases card #206 left out (card #211):
//   a two-target draw with an R8 or A8 target beside an RGBA8 one, in both slot
//   orders: clears, a draw, an additive blend and per-target write masks;
//   Direct2D into an A8 DXGI surface (pixel-aligned rectangles whose alpha the
//   test works out, antialiased shapes, text) and into an A8 compatible bitmap
//   target that then serves as an opacity mask.
// Antialiased Direct2D scenes allow a difference above 2 only where WARP's own
// picture has an edge, and never above 48. That is only half of the Direct2D
// scene test's rule: it also replays each vGPU draw on a WARP Direct3D device,
// and this test does not, so a pass of these scenes does not show whose the
// differences are (card #243).
//
// --d2d-replay takes the two antialiased scenes of --mrt-d2d whose pictures
// differ from WARP's, the shapes and the opacity mask, to find whose the
// differences are (card #243):
//   every draw Direct2D makes on the vGPU is repeated alone on WARP
//   (osvgpu_d3d11_draw_replay.hpp) and must match within 2. The replay trusts
//   the buffers, textures and render target read back from the vGPU (nothing
//   here checks them). A control run leaves the mirror's draw out and must be
//   reported, which shows the comparison sees a draw's change;
//   each scene is also drawn by Direct2D on the default WARP device and on one
//   limited to feature level 10_1, the vGPU device's level, and the whole
//   pictures are compared and printed in full;
//   the Draw calls Direct2D makes on a hooked WARP device are counted, since a
//   picture it makes without them is not what the replayed draws give.
// Judged: the draws, the control, and that the counter counts a Draw on the
// WARP device. The picture comparisons and WARP's draw count are printed, not
// judged.
//
// Usage: test_d3d11_byte_targets [--mrt-d2d | --d2d-replay]
// Exit 0: every check passed. 1: a check failed. 2: setup failure.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <d2d1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <dxgi.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "native_harness/d3d.h"
#include "../src/um/osvgpu_d3d11_draw_replay.hpp"

namespace {

const char shader[] = R"(
cbuffer constants : register(b0) { uint4 salt; float4 colour; };
Texture2D source : register(t0);
SamplerState point_sampler : register(s0);
float4 vs(uint id : SV_VertexID) : SV_Position
{
    return float4(id == 2 ? 3 : -1, id == 1 ? 3 : -1, 0, 1);
}
float4 ps_pattern(float4 position : SV_Position) : SV_Target
{
    uint x = (uint)position.x, y = (uint)position.y;
    uint r = (x * 7 + y * 31 + salt.x) & 255;
    uint a = (x * 13 + y * 5 + salt.y) & 255;
    return float4(r / 255.0, 0.5, 0.25, a / 255.0);
}
float4 ps_constant(float4 position : SV_Position) : SV_Target
{
    return colour;
}
float4 ps_sample(float4 position : SV_Position) : SV_Target
{
    float2 extent = float2(salt.z, salt.w);
    return source.Sample(point_sampler, position.xy / extent);
}
)";

unsigned checks, failures;

void judge(const char *what, bool good)
{
    ++checks;
    if (!good) ++failures;
    printf("check %s %s\n", what, good ? "PASS" : "FAIL");
}

void need(HRESULT status, const char *what)
{
    if (SUCCEEDED(status)) return;
    printf("%s failed hr=0x%08lx\n", what, static_cast<unsigned long>(status));
    probe_result(stdout, "D3D11 operation", false);
    std::exit(probe_finish(stdout, 2));
}

struct gpu {
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    ID3D11VertexShader *vertex = nullptr;
    ID3D11PixelShader *pattern = nullptr, *constant = nullptr, *sample = nullptr;
    ID3D11SamplerState *sampler = nullptr;
    ID3D11Buffer *constants = nullptr;
    ID3D11RasterizerState *scissored = nullptr;
};

static void drain(const gpu &side)
{
    if (FAILED(probe_d3d11_drain(side.device, side.context, 5000))) {
        probe_result(stdout, "context drain", false);
        std::exit(probe_finish(stdout, 1));
    }
}


struct constant_data {
    UINT salt[4];
    float colour[4];
};

gpu create_gpu(probe_adapter adapter, UINT flags = 0)
{
    gpu g;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0};
    if (FAILED(probe_d3d11_create(adapter, flags, levels, 3, &g.device, &g.context))) {
        probe_result(stdout, "device creation", false);
        std::exit(probe_finish(stdout, 2));
    }
    printf("%s feature level 0x%x from the list 11_0/10_1/10_0\n",
        adapter == PROBE_OURS ? "ours" : adapter == PROBE_WARP ? "warp" : "basic-render",
        g.device->GetFeatureLevel());
    const char *const entries[] = {"vs", "ps_pattern", "ps_constant", "ps_sample"};
    ID3DBlob *code[4] = {};
    for (UINT i = 0; i < 4; ++i)
        need(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, entries[i],
            i ? "ps_4_0" : "vs_4_0", 0, 0, &code[i], nullptr), "D3DCompile");
    need(g.device->CreateVertexShader(code[0]->GetBufferPointer(), code[0]->GetBufferSize(),
        nullptr, &g.vertex), "CreateVertexShader");
    ID3D11PixelShader **const pixels[] = {&g.pattern, &g.constant, &g.sample};
    for (UINT i = 0; i < 3; ++i)
        need(g.device->CreatePixelShader(code[i + 1]->GetBufferPointer(),
            code[i + 1]->GetBufferSize(), nullptr, pixels[i]), "CreatePixelShader");
    D3D11_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxAnisotropy = 1;
    sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    need(g.device->CreateSamplerState(&sampler, &g.sampler), "CreateSamplerState");
    const D3D11_BUFFER_DESC constants = {sizeof(constant_data), D3D11_USAGE_DEFAULT,
        D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    need(g.device->CreateBuffer(&constants, nullptr, &g.constants), "CreateBuffer");
    D3D11_RASTERIZER_DESC raster = {};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    raster.ScissorEnable = TRUE;
    need(g.device->CreateRasterizerState(&raster, &g.scissored), "CreateRasterizerState");
    return g;
}

// One readback: the bytes of every texel, rows packed.
struct snapshot {
    std::string label;
    std::vector<BYTE> bytes;
    unsigned tolerance;
};

std::vector<BYTE> read_back(gpu &g, ID3D11Texture2D *texture)
{
    D3D11_TEXTURE2D_DESC desc;
    texture->GetDesc(&desc);
    const UINT texel = desc.Format == DXGI_FORMAT_R8_UNORM ||
        desc.Format == DXGI_FORMAT_A8_UNORM ? 1u : 4u;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *staging = nullptr;
    need(g.device->CreateTexture2D(&desc, nullptr, &staging), "CreateStaging");
    g.context->CopyResource(staging, texture);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    need(g.context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped), "Map");
    std::vector<BYTE> out(size_t(desc.Width) * desc.Height * texel);
    for (UINT y = 0; y < desc.Height; ++y)
        memcpy(&out[size_t(y) * desc.Width * texel],
            static_cast<const BYTE *>(mapped.pData) + size_t(y) * mapped.RowPitch,
            size_t(desc.Width) * texel);
    g.context->Unmap(staging, 0);
    staging->Release();
    return out;
}

struct blend_case {
    const char *name;
    D3D11_BLEND source, destination;
    D3D11_BLEND_OP op;
    float colour[4];
    unsigned tolerance;
};

// The colour and alpha equations are given the same factors: R8 stores the red
// result of the first, A8 the result of the second. A colour factor has its
// alpha counterpart in the alpha equation.
D3D11_BLEND alpha_factor(D3D11_BLEND factor)
{
    if (factor == D3D11_BLEND_SRC_COLOR) return D3D11_BLEND_SRC_ALPHA;
    if (factor == D3D11_BLEND_DEST_COLOR) return D3D11_BLEND_DEST_ALPHA;
    return factor;
}

const blend_case blends[] = {
    {"add one one", D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD,
        {64 / 255.f, 0.5f, 0.5f, 64 / 255.f}, 0},
    {"reverse subtract one one", D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_REV_SUBTRACT,
        {64 / 255.f, 0.5f, 0.5f, 64 / 255.f}, 0},
    {"min", D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_MIN,
        {99 / 255.f, 0.5f, 0.5f, 99 / 255.f}, 0},
    {"max", D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_MAX,
        {99 / 255.f, 0.5f, 0.5f, 99 / 255.f}, 0},
    {"src alpha 0", D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD,
        {200 / 255.f, 0, 0, 0}, 0},
    {"src alpha 1", D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD,
        {200 / 255.f, 0, 0, 1}, 0},
    {"src alpha 100/255, rounded", D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA,
        D3D11_BLEND_OP_ADD, {200 / 255.f, 0, 0, 100 / 255.f}, 1},
    {"one, inverse src alpha, rounded", D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA,
        D3D11_BLEND_OP_ADD, {40 / 255.f, 0, 0, 170 / 255.f}, 1},
    {"destination times source, rounded", D3D11_BLEND_ZERO, D3D11_BLEND_SRC_COLOR,
        D3D11_BLEND_OP_ADD, {180 / 255.f, 0, 0, 180 / 255.f}, 1},
    {"destination alpha factor, rounded", D3D11_BLEND_DEST_ALPHA, D3D11_BLEND_ZERO,
        D3D11_BLEND_OP_ADD, {150 / 255.f, 0, 0, 150 / 255.f}, 1},
};

struct scene {
    gpu *g;
    DXGI_FORMAT format;
    UINT width, height;
    ID3D11Texture2D *texture = nullptr, *copy = nullptr, *colour = nullptr;
    ID3D11RenderTargetView *view = nullptr, *colour_view = nullptr;
    ID3D11ShaderResourceView *resource = nullptr, *copy_resource = nullptr;

    void constants(const constant_data &data)
    {
        g->context->UpdateSubresource(g->constants, 0, nullptr, &data, 0, 0);
    }

    void draw(ID3D11RenderTargetView *target, ID3D11PixelShader *pixel,
              ID3D11BlendState *blend = nullptr, const D3D11_RECT *scissor = nullptr)
    {
        ID3D11DeviceContext *context = g->context;
        const D3D11_VIEWPORT viewport = {0, 0, float(width), float(height), 0, 1};
        context->OMSetRenderTargets(1, &target, nullptr);
        context->OMSetBlendState(blend, nullptr, 0xffffffffu);
        context->RSSetViewports(1, &viewport);
        context->RSSetState(scissor ? g->scissored : nullptr);
        if (scissor) context->RSSetScissorRects(1, scissor);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(g->vertex, nullptr, 0);
        context->PSSetShader(pixel, nullptr, 0);
        context->PSSetConstantBuffers(0, 1, &g->constants);
        context->PSSetSamplers(0, 1, &g->sampler);
        context->Draw(3, 0);
        ID3D11RenderTargetView *none = nullptr;
        context->OMSetRenderTargets(1, &none, nullptr);
        context->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
        context->RSSetState(nullptr);
    }

    void pattern(UINT salt)
    {
        constants({{salt, salt + 91u, width, height}, {0, 0, 0, 0}});
        draw(view, g->pattern);
    }
};

void run_scene(gpu &g, DXGI_FORMAT format, UINT width, UINT height, std::vector<snapshot> &out)
{
    scene s{&g, format, width, height};
    const auto take = [&](const char *label, ID3D11Texture2D *texture, unsigned tolerance = 0) {
        out.push_back({label, read_back(g, texture), tolerance});
    };

    std::vector<BYTE> initial(size_t(width + 24) * height, 0xcd);
    for (UINT y = 0; y < height; ++y)
        for (UINT x = 0; x < width; ++x)
            initial[size_t(y) * (width + 24) + x] = static_cast<BYTE>(x * 3u + y * 11u + 5u);
    D3D11_TEXTURE2D_DESC desc = {width, height, 1, 1, format, {1, 0}, D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, 0};
    const D3D11_SUBRESOURCE_DATA data = {initial.data(), width + 24, 0};
    need(g.device->CreateTexture2D(&desc, &data, &s.texture), "CreateTarget");
    need(g.device->CreateRenderTargetView(s.texture, nullptr, &s.view), "CreateRTV");
    need(g.device->CreateShaderResourceView(s.texture, nullptr, &s.resource), "CreateSRV");
    take("initial data", s.texture);

    const float clears[][4] = {{0, 0, 0, 0}, {1, 1, 1, 1},
        {37 / 255.f, 0.9f, 0.1f, 211 / 255.f}, {0.25f, 0.5f, 0.75f, 0.4f}};
    const char *const clear_names[] = {"clear 0", "clear 1", "clear 37 and 211",
        "clear 0.25 and 0.4"};
    for (UINT i = 0; i < 4; ++i) {
        g.context->ClearRenderTargetView(s.view, clears[i]);
        take(clear_names[i], s.texture);
    }

    s.pattern(3);
    take("pattern draw", s.texture);

    const D3D11_RECT scissor = {LONG(width / 4 + 1), LONG(height / 4 + 1),
        LONG(width - width / 8), LONG(height - height / 8)};
    s.constants({{0, 0, width, height}, {123 / 255.f, 0, 0, 231 / 255.f}});
    s.draw(s.view, g.constant, nullptr, &scissor);
    take("scissored constant draw", s.texture);

    for (const blend_case &b : blends) {
        s.pattern(57);
        D3D11_BLEND_DESC blend = {};
        D3D11_RENDER_TARGET_BLEND_DESC &rt = blend.RenderTarget[0];
        rt.BlendEnable = TRUE;
        rt.SrcBlend = b.source;
        rt.DestBlend = b.destination;
        rt.BlendOp = rt.BlendOpAlpha = b.op;
        rt.SrcBlendAlpha = alpha_factor(b.source);
        rt.DestBlendAlpha = alpha_factor(b.destination);
        rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        ID3D11BlendState *state = nullptr;
        need(g.device->CreateBlendState(&blend, &state), "CreateBlendState");
        constant_data constant = {{0, 0, width, height}, {}};
        memcpy(constant.colour, b.colour, sizeof(constant.colour));
        s.constants(constant);
        s.draw(s.view, g.constant, state);
        state->Release();
        take(b.name, s.texture, b.tolerance);
    }

    const struct { const char *name; UINT8 mask; } masks[] = {
        {"write mask red only", D3D11_COLOR_WRITE_ENABLE_RED},
        {"write mask alpha only", D3D11_COLOR_WRITE_ENABLE_ALPHA},
        {"write mask green and blue", D3D11_COLOR_WRITE_ENABLE_GREEN |
            D3D11_COLOR_WRITE_ENABLE_BLUE}};
    for (const auto &m : masks) {
        s.pattern(19);
        D3D11_BLEND_DESC blend = {};
        blend.RenderTarget[0].SrcBlend = blend.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        blend.RenderTarget[0].DestBlend = blend.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
        blend.RenderTarget[0].BlendOp = blend.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        blend.RenderTarget[0].RenderTargetWriteMask = m.mask;
        ID3D11BlendState *state = nullptr;
        need(g.device->CreateBlendState(&blend, &state), "CreateBlendState");
        s.constants({{0, 0, width, height}, {201 / 255.f, 1, 1, 77 / 255.f}});
        s.draw(s.view, g.constant, state);
        state->Release();
        take(m.name, s.texture);
    }

    // A rectangle from the CPU into the block-linear target, then the GPU adds
    // over all of it.
    s.pattern(101);
    const UINT left = width > 8 ? 5 : 0, top = height > 8 ? 3 : 0;
    const UINT across = width - left - (width > 8 ? 2 : 0);
    const UINT down = height - top - (height > 8 ? 1 : 0);
    std::vector<BYTE> rows(size_t(across + 13) * down);
    for (size_t i = 0; i < rows.size(); ++i) rows[i] = static_cast<BYTE>(i * 5u + 1u);
    const D3D11_BOX box = {left, top, 0, left + across, top + down, 1};
    g.context->UpdateSubresource(s.texture, 0, &box, rows.data(), across + 13, 0);
    take("rectangle update of a drawn target", s.texture);
    {
        D3D11_BLEND_DESC blend = {};
        blend.RenderTarget[0] = {TRUE, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD,
            D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
        ID3D11BlendState *state = nullptr;
        need(g.device->CreateBlendState(&blend, &state), "CreateBlendState");
        s.constants({{0, 0, width, height}, {30 / 255.f, 0, 0, 30 / 255.f}});
        s.draw(s.view, g.constant, state);
        state->Release();
    }
    take("add over the update", s.texture);

    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    need(g.device->CreateTexture2D(&desc, nullptr, &s.copy), "CreateCopy");
    need(g.device->CreateShaderResourceView(s.copy, nullptr, &s.copy_resource), "CreateCopySRV");
    s.pattern(163);
    g.context->CopyResource(s.copy, s.texture);
    take("copy of a drawn target into a sampled texture", s.copy);

    D3D11_TEXTURE2D_DESC colour = {width, height, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    need(g.device->CreateTexture2D(&colour, nullptr, &s.colour), "CreateColour");
    need(g.device->CreateRenderTargetView(s.colour, nullptr, &s.colour_view), "CreateColourRTV");
    const struct { const char *name; ID3D11ShaderResourceView *view; UINT salt; } sampled[] = {
        {"target sampled after a draw", s.resource, 201},
        {"copy sampled", s.copy_resource, 0}};
    for (const auto &source : sampled) {
        if (source.salt) s.pattern(source.salt);
        const float blank[4] = {0.2f, 0.4f, 0.6f, 0.8f};
        g.context->ClearRenderTargetView(s.colour_view, blank);
        s.constants({{0, 0, width, height}, {0, 0, 0, 0}});
        g.context->PSSetShaderResources(0, 1, &source.view);
        s.draw(s.colour_view, g.sample);
        ID3D11ShaderResourceView *none = nullptr;
        g.context->PSSetShaderResources(0, 1, &none);
        take(source.name, s.colour);
    }

    s.colour_view->Release();
    s.colour->Release();
    s.copy_resource->Release();
    s.copy->Release();
    s.resource->Release();
    s.view->Release();
    s.texture->Release();
}

void compare(const char *name, UINT width, UINT height, const std::vector<snapshot> &ours,
             const std::vector<snapshot> &reference)
{
    for (size_t i = 0; i < ours.size() && i < reference.size(); ++i) {
        const snapshot &a = ours[i], &b = reference[i];
        const size_t texel = a.bytes.size() / (size_t(width) * height);
        size_t wrong = 0, first = 0;
        unsigned largest = 0;
        for (size_t k = 0; k < a.bytes.size(); ++k) {
            const unsigned d = a.bytes[k] > b.bytes[k] ? a.bytes[k] - b.bytes[k] :
                b.bytes[k] - a.bytes[k];
            if (!d) continue;
            if (!wrong) first = k;
            ++wrong;
            if (d > largest) largest = d;
        }
        char label[200];
        snprintf(label, sizeof(label), "%s %ux%u %s: differing bytes=%zu of %zu, largest=%u, "
            "allowed=%u", name, width, height, a.label.c_str(), wrong, a.bytes.size(), largest,
            a.tolerance);
        judge(label, a.bytes.size() == b.bytes.size() && largest <= a.tolerance);
        if (wrong)
            printf("  first difference x=%zu y=%zu byte=%zu ours=%u warp=%u\n",
                (first / texel) % width, first / texel / width, first % texel,
                a.bytes[first], b.bytes[first]);
    }
}

// What the reference itself must have drawn, so that two blank images cannot
// agree: the pattern's stored channel, texel for texel.
void reference_pattern(const char *name, DXGI_FORMAT format, UINT width, UINT height,
                       const std::vector<snapshot> &reference)
{
    for (const snapshot &s : reference) {
        if (s.label != "pattern draw") continue;
        size_t wrong = 0;
        for (UINT y = 0; y < height; ++y)
            for (UINT x = 0; x < width; ++x) {
                const UINT want = format == DXGI_FORMAT_R8_UNORM ?
                    (x * 7 + y * 31 + 3) & 255 : (x * 13 + y * 5 + 94) & 255;
                wrong += s.bytes[size_t(y) * width + x] != want;
            }
        char label[128];
        snprintf(label, sizeof(label), "%s %ux%u WARP's pattern is the expected one, wrong=%zu",
            name, width, height, wrong);
        judge(label, !wrong);
    }
}

void feature_levels(probe_adapter adapter)
{
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    for (D3D_FEATURE_LEVEL level : levels) {
        ID3D11Device *device = nullptr;
        ID3D11DeviceContext *context = nullptr;
        const HRESULT status = probe_d3d11_create(adapter, 0, &level, 1, &device, &context);
        const D3D_FEATURE_LEVEL selected = device ? device->GetFeatureLevel() : D3D_FEATURE_LEVEL_9_1;
        char label[96];
        snprintf(label, sizeof(label), "device at feature level 0x%x alone hr=0x%08lx got=0x%x",
            level, static_cast<unsigned long>(status), selected);
        judge(label, SUCCEEDED(status) && selected == level);
        if (context) context->Release();
        if (device) device->Release();
    }
}

void support_agrees(gpu &g, const char *name, DXGI_FORMAT format)
{
    UINT support = 0;
    const HRESULT status = g.device->CheckFormatSupport(format, &support);
    const D3D11_TEXTURE2D_DESC desc = {64, 64, 1, 1, format, {1, 0}, D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, 0};
    ID3D11Texture2D *texture = nullptr;
    const HRESULT created = g.device->CreateTexture2D(&desc, nullptr, &texture);
    char label[200];
    snprintf(label, sizeof(label), "%s CheckFormatSupport hr=0x%08lx support=0x%08x "
        "render_target=%u blendable=%u, create SRV+RT hr=0x%08lx", name,
        static_cast<unsigned long>(status), support,
        !!(support & D3D11_FORMAT_SUPPORT_RENDER_TARGET),
        !!(support & D3D11_FORMAT_SUPPORT_BLENDABLE), static_cast<unsigned long>(created));
    judge(label, SUCCEEDED(status) && (support & D3D11_FORMAT_SUPPORT_RENDER_TARGET) &&
        (support & D3D11_FORMAT_SUPPORT_BLENDABLE) && SUCCEEDED(created));
    if (texture) texture->Release();
}

const char mrt_shader[] = R"(
cbuffer constants : register(b0) { uint4 salt; float4 colour; };
struct two { float4 first : SV_Target0; float4 second : SV_Target1; };
two ps_mrt_pattern(float4 position : SV_Position)
{
    uint x = (uint)position.x, y = (uint)position.y;
    two o;
    o.first = float4((x * 3 + y * 5 + salt.x) & 255, (x * 11 + y) & 255,
        (x + y * 7) & 255, (x * 5 + y * 13 + salt.y) & 255) / 255.0;
    o.second = float4((x * 7 + y * 31 + salt.x) & 255, 128, 64,
        (x * 13 + y * 5 + salt.y) & 255) / 255.0;
    return o;
}
two ps_mrt_constant(float4 position : SV_Position)
{
    two o;
    o.first = colour;
    o.second = colour.gbar;
    return o;
}
)";

struct mrt_shaders {
    ID3D11PixelShader *pattern = nullptr, *constant = nullptr;
};

mrt_shaders create_mrt_shaders(gpu &g)
{
    mrt_shaders m;
    const char *const entries[] = {"ps_mrt_pattern", "ps_mrt_constant"};
    ID3D11PixelShader **const out[] = {&m.pattern, &m.constant};
    for (UINT i = 0; i < 2; ++i) {
        ID3DBlob *code = nullptr;
        need(D3DCompile(mrt_shader, sizeof(mrt_shader) - 1, nullptr, nullptr, nullptr,
            entries[i], "ps_4_0", 0, 0, &code, nullptr), "D3DCompile mrt");
        need(g.device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(),
            nullptr, out[i]), "CreatePixelShader mrt");
        code->Release();
    }
    return m;
}

// One snapshot of each target after each step; labels name the slot.
void run_mrt(gpu &g, const mrt_shaders &m, const DXGI_FORMAT (&formats)[2], UINT width,
             UINT height, std::vector<snapshot> (&out)[2])
{
    ID3D11Texture2D *texture[2] = {};
    ID3D11RenderTargetView *view[2] = {};
    for (UINT i = 0; i < 2; ++i) {
        const D3D11_TEXTURE2D_DESC desc = {width, height, 1, 1, formats[i], {1, 0},
            D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, 0};
        need(g.device->CreateTexture2D(&desc, nullptr, &texture[i]), "CreateMrtTarget");
        need(g.device->CreateRenderTargetView(texture[i], nullptr, &view[i]), "CreateMrtRTV");
    }
    const auto take = [&](const char *label) {
        for (UINT i = 0; i < 2; ++i) out[i].push_back({label, read_back(g, texture[i]), 0});
    };
    const float first[4] = {0.2f, 0.4f, 0.6f, 0.8f};
    const float second[4] = {37 / 255.f, 0.9f, 0.1f, 211 / 255.f};
    g.context->ClearRenderTargetView(view[0], first);
    g.context->ClearRenderTargetView(view[1], second);
    take("clears");
    const auto draw = [&](ID3D11PixelShader *pixel, const constant_data &data,
                          ID3D11BlendState *blend) {
        ID3D11DeviceContext *context = g.context;
        context->UpdateSubresource(g.constants, 0, nullptr, &data, 0, 0);
        const D3D11_VIEWPORT viewport = {0, 0, float(width), float(height), 0, 1};
        context->OMSetRenderTargets(2, view, nullptr);
        context->OMSetBlendState(blend, nullptr, 0xffffffffu);
        context->RSSetViewports(1, &viewport);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(g.vertex, nullptr, 0);
        context->PSSetShader(pixel, nullptr, 0);
        context->PSSetConstantBuffers(0, 1, &g.constants);
        context->Draw(3, 0);
        ID3D11RenderTargetView *none[2] = {};
        context->OMSetRenderTargets(2, none, nullptr);
        context->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
    };
    draw(m.pattern, {{3, 94, 0, 0}, {0, 0, 0, 0}}, nullptr);
    take("pattern draw");
    const constant_data colour = {{0, 0, 0, 0}, {64 / 255.f, 32 / 255.f, 16 / 255.f, 80 / 255.f}};
    const auto state = [&](BOOL independent, BOOL blend, UINT8 mask0, UINT8 mask1) {
        D3D11_BLEND_DESC desc = {};
        desc.IndependentBlendEnable = independent;
        for (UINT i = 0; i < 2; ++i)
            desc.RenderTarget[i] = {blend, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD,
                D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, i ? mask1 : mask0};
        ID3D11BlendState *made = nullptr;
        need(g.device->CreateBlendState(&desc, &made), "CreateMrtBlend");
        return made;
    };
    const struct { const char *name; BOOL independent, blend; UINT8 mask0, mask1; } steps[] = {
        {"additive blend on both", FALSE, TRUE, D3D11_COLOR_WRITE_ENABLE_ALL,
            D3D11_COLOR_WRITE_ENABLE_ALL},
        {"write mask: slot 0 only", TRUE, FALSE, D3D11_COLOR_WRITE_ENABLE_ALL, 0},
        {"write mask: slot 1 only", TRUE, FALSE, 0, D3D11_COLOR_WRITE_ENABLE_ALL}};
    for (const auto &step : steps) {
        draw(m.pattern, {{41, 7, 0, 0}, {0, 0, 0, 0}}, nullptr);
        ID3D11BlendState *made = state(step.independent, step.blend, step.mask0, step.mask1);
        draw(m.constant, colour, made);
        made->Release();
        take(step.name);
    }
    for (UINT i = 0; i < 2; ++i) {
        view[i]->Release();
        texture[i]->Release();
    }
}

// WARP's patterned targets must hold the expected values, so that two blank
// pictures cannot agree. Every byte of a one-byte target is checked; of an
// RGBA8 target only red and alpha.
void reference_mrt_pattern(const char *name, UINT slot, DXGI_FORMAT format, UINT width,
                           UINT height, const std::vector<snapshot> &reference)
{
    for (const snapshot &s : reference) {
        if (s.label != "pattern draw") continue;
        size_t wrong = 0;
        for (UINT y = 0; y < height; ++y)
            for (UINT x = 0; x < width; ++x) {
                const UINT red = slot ? (x * 7 + y * 31 + 3) & 255 : (x * 3 + y * 5 + 3) & 255;
                const UINT alpha = slot ? (x * 13 + y * 5 + 94) & 255 :
                    (x * 5 + y * 13 + 94) & 255;
                const size_t at = size_t(y) * width + x;
                if (format == DXGI_FORMAT_R8_UNORM) wrong += s.bytes[at] != red;
                else if (format == DXGI_FORMAT_A8_UNORM) wrong += s.bytes[at] != alpha;
                else wrong += s.bytes[at * 4] != red || s.bytes[at * 4 + 3] != alpha;
            }
        char label[160];
        snprintf(label, sizeof(label), "%s slot %u %ux%u WARP's pattern is the expected one, "
            "wrong=%zu", name, slot, width, height, wrong);
        judge(label, !wrong);
    }
}

void mrt_cases(gpu &ours, gpu &warp)
{
    const mrt_shaders a = create_mrt_shaders(ours), b = create_mrt_shaders(warp);
    const struct { const char *name; DXGI_FORMAT formats[2]; } pairs[] = {
        {"RGBA8+R8", {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8_UNORM}},
        {"RGBA8+A8", {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_A8_UNORM}},
        {"R8+RGBA8", {DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM}},
        {"A8+RGBA8", {DXGI_FORMAT_A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM}}};
    const struct { UINT width, height; } sizes[] = {{100, 20}, {513, 257}};
    for (const auto &p : pairs)
        for (const auto &size : sizes) {
            printf("=== MRT %s %ux%u\n", p.name, size.width, size.height);
            std::vector<snapshot> x[2], y[2];
            run_mrt(ours, a, p.formats, size.width, size.height, x);
            run_mrt(warp, b, p.formats, size.width, size.height, y);
            for (UINT slot = 0; slot < 2; ++slot) {
                reference_mrt_pattern(p.name, slot, p.formats[slot], size.width, size.height,
                    y[slot]);
                char name[64];
                snprintf(name, sizeof(name), "MRT %s slot %u", p.name, slot);
                compare(name, size.width, size.height, x[slot], y[slot]);
            }
            char label[96];
            snprintf(label, sizeof(label), "MRT %s %ux%u device still there", p.name,
                size.width, size.height);
            judge(label, ours.device->GetDeviceRemovedReason() == S_OK);
        }
}

constexpr UINT D2D_WIDTH = 128, D2D_HEIGHT = 64;

enum d2d_scene { D2D_ALIASED, D2D_ANTIALIASED, D2D_TEXT, D2D_MASK };

// The alpha the aliased rectangles must leave: source over, premultiplied.
int aliased_alpha(UINT x, UINT y)
{
    const bool one = x >= 4 && x < 40 && y >= 4 && y < 28;
    const bool half = x >= 20 && x < 60 && y >= 12 && y < 36;
    const bool quarter = x >= 70 && x < 90 && y >= 6 && y < 30;
    if (one) return 255;
    if (half) return 128;
    return quarter ? 64 : 0;
}

void aliased_rectangles(ID2D1RenderTarget *target, ID2D1SolidColorBrush *brush)
{
    target->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
    const struct { D2D1_RECT_F rect; float alpha; } rectangles[] = {
        {D2D1::RectF(4, 4, 40, 28), 1.0f}, {D2D1::RectF(20, 12, 60, 36), 0.5f},
        {D2D1::RectF(70, 6, 90, 30), 0.25f}};
    for (const auto &r : rectangles) {
        brush->SetColor(D2D1::ColorF(1, 1, 1, r.alpha));
        target->FillRectangle(r.rect, brush);
    }
}

// One scene on one device. The picture is the A8 surface, or for D2D_MASK the
// BGRA8 surface the A8 compatible target was used on. False if Direct2D or
// Direct3D refused a step.
bool run_d2d(gpu &g, d2d_scene scene, std::vector<BYTE> &picture)
{
    const DXGI_FORMAT format = scene == D2D_MASK ? DXGI_FORMAT_B8G8R8A8_UNORM :
        DXGI_FORMAT_A8_UNORM;
    const D3D11_TEXTURE2D_DESC desc = {D2D_WIDTH, D2D_HEIGHT, 1, 1, format, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, 0};
    ID3D11Texture2D *texture = nullptr;
    IDXGISurface *surface = nullptr;
    ID2D1Factory *factory = nullptr;
    ID2D1RenderTarget *target = nullptr;
    ID2D1BitmapRenderTarget *mask = nullptr;
    ID2D1Bitmap *bitmap = nullptr;
    ID2D1SolidColorBrush *brush = nullptr, *mask_brush = nullptr;
    IDWriteFactory *write = nullptr;
    IDWriteTextFormat *text = nullptr;
    HRESULT status = g.device->CreateTexture2D(&desc, nullptr, &texture);
    const auto step = [&](const char *what) {
        if (SUCCEEDED(status)) return true;
        printf("  %s hr=0x%08lx\n", what, static_cast<unsigned long>(status));
        return false;
    };
    bool good = step("CreateTexture2D");
    if (good) {
        status = texture->QueryInterface(__uuidof(IDXGISurface),
            reinterpret_cast<void **>(&surface));
        good = step("IDXGISurface");
    }
    if (good) {
        status = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &factory);
        good = step("D2D1CreateFactory");
    }
    if (good) {
        status = factory->CreateDxgiSurfaceRenderTarget(surface, D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(format, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f), &target);
        good = step("CreateDxgiSurfaceRenderTarget");
    }
    if (good) {
        status = target->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &brush);
        good = step("CreateSolidColorBrush");
    }
    if (good && scene == D2D_MASK) {
        status = target->CreateCompatibleRenderTarget(D2D1::SizeF(D2D_WIDTH, D2D_HEIGHT),
            D2D1::SizeU(D2D_WIDTH, D2D_HEIGHT),
            D2D1::PixelFormat(DXGI_FORMAT_A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            D2D1_COMPATIBLE_RENDER_TARGET_OPTIONS_NONE, &mask);
        good = step("CreateCompatibleRenderTarget A8");
        if (good) {
            status = mask->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &mask_brush);
            good = step("mask brush");
        }
        if (good) {
            mask->BeginDraw();
            mask->Clear(D2D1::ColorF(0, 0, 0, 0));
            aliased_rectangles(mask, mask_brush);
            mask->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            mask_brush->SetColor(D2D1::ColorF(1, 1, 1, 0.75f));
            mask->FillEllipse(D2D1::Ellipse(D2D1::Point2F(108, 44), 16, 14), mask_brush);
            status = mask->EndDraw();
            good = step("mask EndDraw");
        }
        if (good) {
            status = mask->GetBitmap(&bitmap);
            good = step("GetBitmap");
        }
    }
    if (good && scene == D2D_TEXT) {
        status = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown **>(&write));
        if (SUCCEEDED(status))
            status = write->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 26.0f, L"en-us", &text);
        good = step("DirectWrite");
    }
    if (good) {
        target->BeginDraw();
        target->Clear(scene == D2D_MASK ? D2D1::ColorF(0, 0, 0, 1) : D2D1::ColorF(0, 0, 0, 0));
        if (scene == D2D_ALIASED) {
            aliased_rectangles(target, brush);
        } else if (scene == D2D_ANTIALIASED) {
            target->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            brush->SetColor(D2D1::ColorF(1, 1, 1, 0.8f));
            target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(40.3f, 31.6f), 28, 22), brush);
            brush->SetColor(D2D1::ColorF(1, 1, 1, 1));
            target->DrawLine(D2D1::Point2F(4, 60), D2D1::Point2F(120, 8), brush, 3.0f);
            brush->SetColor(D2D1::ColorF(1, 1, 1, 0.6f));
            target->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(76.5f, 30.5f, 122.5f,
                58.5f), 9, 9), brush);
        } else if (scene == D2D_TEXT) {
            target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
            const WCHAR words[] = L"Ag 211 wq";
            target->DrawText(words, UINT32(wcslen(words)), text, D2D1::RectF(3, 8, 126, 60),
                brush);
        } else {
            target->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
            brush->SetColor(D2D1::ColorF(1, 0, 0, 1));
            const D2D1_RECT_F whole = D2D1::RectF(0, 0, D2D_WIDTH, D2D_HEIGHT);
            target->FillOpacityMask(bitmap, brush, D2D1_OPACITY_MASK_CONTENT_GRAPHICS, &whole,
                &whole);
        }
        status = target->EndDraw();
        good = step("EndDraw");
    }
    if (good) picture = read_back(g, texture);
    if (text) text->Release();
    if (write) write->Release();
    if (bitmap) bitmap->Release();
    if (mask_brush) mask_brush->Release();
    if (mask) mask->Release();
    if (brush) brush->Release();
    if (target) target->Release();
    if (factory) factory->Release();
    if (surface) surface->Release();
    if (texture) texture->Release();
    return good;
}

void d2d_cases(gpu &ours, gpu &warp)
{
    const struct { d2d_scene scene; const char *name; bool exact; } scenes[] = {
        {D2D_ALIASED, "A8 surface, aliased rectangles", true},
        {D2D_ANTIALIASED, "A8 surface, antialiased shapes", false},
        {D2D_TEXT, "A8 surface, grayscale text", false},
        {D2D_MASK, "A8 compatible target as opacity mask on BGRA8", false}};
    for (const auto &c : scenes) {
        printf("=== D2D %s\n", c.name);
        std::vector<BYTE> a, b;
        const bool drawn = run_d2d(ours, c.scene, a);
        const bool referenced = run_d2d(warp, c.scene, b);
        char label[240];
        snprintf(label, sizeof(label), "D2D %s: drawn without a refused call ours=%u warp=%u, "
            "device removed reason 0x%08lx", c.name, drawn, referenced,
            static_cast<unsigned long>(ours.device->GetDeviceRemovedReason()));
        judge(label, drawn && referenced && ours.device->GetDeviceRemovedReason() == S_OK);
        if (!drawn || !referenced || a.size() != b.size()) continue;
        const UINT texel = UINT(a.size() / (D2D_WIDTH * D2D_HEIGHT));
        const auto value = [&](const std::vector<BYTE> &p, int x, int y, UINT k) {
            return int(p[(size_t(y) * D2D_WIDTH + x) * texel + k]);
        };
        unsigned over = 0, off_edge = 0, largest = 0, ink = 0, ink_ours = 0;
        for (int y = 0; y < int(D2D_HEIGHT); ++y)
            for (int x = 0; x < int(D2D_WIDTH); ++x) {
                unsigned difference = 0;
                bool inked = false, inked_ours = false;
                for (UINT k = 0; k < texel; ++k) {
                    const unsigned d = unsigned(std::abs(value(a, x, y, k) - value(b, x, y, k)));
                    if (d > difference) difference = d;
                    // The clear colour: 0, and opaque black under the mask.
                    if (!(texel == 4 && k == 3)) {
                        inked |= value(b, x, y, k) != 0;
                        inked_ours |= value(a, x, y, k) != 0;
                    }
                }
                ink += inked;
                ink_ours += inked_ours;
                if (difference > largest) largest = difference;
                if (difference <= (c.exact ? 1u : 2u)) continue;
                ++over;
                bool edge = false;
                for (int v = -1; v <= 1; ++v)
                    for (int u = -1; u <= 1; ++u) {
                        const int p = x + u, q = y + v;
                        if (p < 0 || q < 0 || p >= int(D2D_WIDTH) || q >= int(D2D_HEIGHT))
                            continue;
                        for (UINT k = 0; k < texel; ++k)
                            edge |= std::abs(value(b, p, q, k) - value(b, x, y, k)) > 8;
                    }
                off_edge += !edge;
            }
        snprintf(label, sizeof(label), "D2D %s against WARP: ink ours=%u warp=%u, largest=%u, "
            "pixels over %u=%u, of them away from an edge=%u", c.name, ink_ours, ink, largest,
            c.exact ? 1u : 2u, over, off_edge);
        judge(label, ink > 100 && ink_ours > 100 &&
            (c.exact ? !over : !off_edge && largest <= 48u));
        if (c.scene == D2D_ALIASED)
            for (const std::vector<BYTE> *p : {&a, &b}) {
                unsigned wrong = 0;
                for (UINT y = 0; y < D2D_HEIGHT; ++y)
                    for (UINT x = 0; x < D2D_WIDTH; ++x)
                        wrong += std::abs(int((*p)[y * D2D_WIDTH + x]) - aliased_alpha(x, y)) > 1;
                snprintf(label, sizeof(label), "D2D %s: %s against the alpha the test works "
                    "out, wrong=%u", c.name, p == &a ? "ours" : "WARP", wrong);
                judge(label, !wrong);
            }
    }
}

// A WARP device limited to the level the vGPU device gets.
gpu create_warp_10_1()
{
    gpu g;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_1;
    if (FAILED(probe_d3d11_create(PROBE_WARP, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        &level, 1, &g.device, &g.context))) {
        probe_result(stdout, "device creation", false);
        std::exit(probe_finish(stdout, 2));
    }
    return g;
}

struct picture_difference {
    unsigned largest = 0, over = 0, differing = 0;
};

picture_difference compare_pictures(const std::vector<BYTE> &a, const std::vector<BYTE> &b,
    UINT texel)
{
    picture_difference out;
    for (size_t at = 0; at < a.size(); at += texel) {
        unsigned d = 0;
        for (UINT k = 0; k < texel; ++k) {
            const unsigned one = unsigned(std::abs(int(a[at + k]) - int(b[at + k])));
            if (one > d) d = one;
        }
        if (d > out.largest) out.largest = d;
        out.differing += d > 0;
        out.over += d > 2;
    }
    return out;
}

void print_picture(const char *who, const char *scene, const std::vector<BYTE> &p, UINT texel)
{
    for (UINT y = 0; y < D2D_HEIGHT; ++y) {
        printf("picture %s %s y=%u ", scene, who, y);
        for (UINT x = 0; x < D2D_WIDTH * texel; ++x)
            printf("%02x", p[size_t(y) * D2D_WIDTH * texel + x]);
        printf("\n");
    }
}

void d2d_replay_cases()
{
    gpu ours = create_gpu(PROBE_OURS, D3D11_CREATE_DEVICE_BGRA_SUPPORT);
    gpu warp = create_gpu(PROBE_WARP, D3D11_CREATE_DEVICE_BGRA_SUPPORT);
    gpu warp101 = create_warp_10_1();
    // A device of its own for the draws that are watched: made here, hooked
    // before Direct2D has used it.
    gpu watched = create_gpu(PROBE_OURS, D3D11_CREATE_DEVICE_BGRA_SUPPORT);
    printf("feature levels ours=0x%x watched=0x%x warp=0x%x warp101=0x%x\n",
        ours.device->GetFeatureLevel(), watched.device->GetFeatureLevel(),
        warp.device->GetFeatureLevel(), warp101.device->GetFeatureLevel());
    judge("replay: the vGPU devices are at feature level 10_1, like WARP 10_1",
        ours.device->GetFeatureLevel() == D3D_FEATURE_LEVEL_10_1 &&
        watched.device->GetFeatureLevel() == D3D_FEATURE_LEVEL_10_1 &&
        warp101.device->GetFeatureLevel() == D3D_FEATURE_LEVEL_10_1);
    // And a WARP device whose Draw calls are counted, not replayed.
    gpu counted = create_warp_10_1();
    if (!draw_replay::attach(watched.device, watched.context) ||
        !draw_replay::attach(counted.device, counted.context)) {
        puts("the draw hooks could not be installed");
        std::exit(probe_finish(stdout, 2));
    }
    const struct { d2d_scene scene; const char *name; UINT texel; } scenes[] = {
        {D2D_ANTIALIASED, "shapes", 1}, {D2D_MASK, "mask", 4}};
    for (const auto &c : scenes) {
        printf("=== D2D replay %s\n", c.name);
        // The unwatched vGPU picture, and WARP's at both levels.
        std::vector<BYTE> plain, at_default, at_101, seen, omitted;
        draw_replay::scene_name = c.name;
        draw_replay::mirroring = false;
        const bool drawn = run_d2d(ours, c.scene, plain) &&
            run_d2d(warp, c.scene, at_default) && run_d2d(warp101, c.scene, at_101);

        // How Direct2D draws the same scene on WARP.
        std::vector<BYTE> counted_picture;
        draw_replay::draw_number = 0;
        draw_replay::printing = false;
        memset(draw_replay::slot_calls, 0, sizeof(draw_replay::slot_calls));
        const bool counted_drawn = run_d2d(counted, c.scene, counted_picture);
        printf("warp draws %s: Direct2D made %u Draw calls on the hooked WARP 10_1 device "
            "(drawn=%u, picture equal to the unhooked one=%u)\n", c.name,
            draw_replay::draw_number, counted_drawn, counted_picture == at_101);
        draw_replay::report_methods("on-warp");

        const auto watch = [&](bool omit, std::vector<BYTE> &picture) {
            draw_replay::draw_number = 0;
            draw_replay::replay_draws = draw_replay::replay_failed = 0;
            draw_replay::replay_worst = 0;
            draw_replay::replay_tolerance = 2;
            draw_replay::omit_mirror_draw = omit;
            draw_replay::printing = true;
            draw_replay::print_texels = omit ? 0 : 64;
            draw_replay::mirroring = true;
            const bool good = run_d2d(watched, c.scene, picture);
            draw_replay::mirroring = false;
            return good;
        };
        const bool replayed = watch(false, seen);
        const unsigned draws = draw_replay::draw_number, compared = draw_replay::replay_draws;
        const unsigned failed = draw_replay::replay_failed;
        const int worst = draw_replay::replay_worst;
        printf("methods of the watched run:\n");
        draw_replay::report_methods("watched");
        puts("control: the mirror's draw left out");
        const bool controlled = watch(true, omitted);
        const unsigned control_draws = draw_replay::replay_draws;
        const unsigned control_failed = draw_replay::replay_failed;
        draw_replay::omit_mirror_draw = false;
        draw_replay::print_texels = 0;

        char label[200];
        snprintf(label, sizeof(label), "replay %s: every scene run was drawn, device still there",
            c.name);
        judge(label, drawn && replayed && controlled &&
            ours.device->GetDeviceRemovedReason() == S_OK &&
            watched.device->GetDeviceRemovedReason() == S_OK);
        snprintf(label, sizeof(label), "replay %s: all %u vGPU draws repeated on WARP within 2 "
            "(compared=%u differing_draws=%u largest=%d)", c.name, draws, compared, failed, worst);
        judge(label, draws && compared == draws && !failed);
        snprintf(label, sizeof(label), "replay %s: control, the left-out mirror draw is reported "
            "(compared=%u differing_draws=%u)", c.name, control_draws, control_failed);
        judge(label, control_draws == draws && control_failed);
        if (!drawn || !replayed || plain.size() != at_default.size() ||
            plain.size() != at_101.size() || plain.size() != seen.size())
            continue;
        const struct { const char *what; const std::vector<BYTE> *a, *b; } pairs[] = {
            {"vgpu against warp-default", &plain, &at_default},
            {"vgpu against warp-10_1", &plain, &at_101},
            {"warp-10_1 against warp-default", &at_101, &at_default},
            {"vgpu watched against vgpu", &seen, &plain}};
        for (const auto &p : pairs) {
            const picture_difference d = compare_pictures(*p.a, *p.b, c.texel);
            printf("compare %s %s: largest=%u texels_over_2=%u texels_differing=%u\n", c.name,
                p.what, d.largest, d.over, d.differing);
        }
        print_picture("vgpu", c.name, plain, c.texel);
        print_picture("warp-default", c.name, at_default, c.texel);
        print_picture("warp-10_1", c.name, at_101, c.texel);
    }
    // The counter does count on that device: one Draw of this test's own.
    draw_replay::scene_name = "counter";
    draw_replay::draw_number = 0;
    counted.context->Draw(3, 0);
    judge("replay: the counter counts a Draw on the hooked WARP device",
        draw_replay::draw_number == 1);
    // The helper's account of depth: a draw with a depth view cannot be repeated.
    judge("replay: no watched draw had a depth view", draw_replay::report_depth());
    drain(ours);
    drain(warp);
    drain(warp101);
    drain(watched);
    drain(counted);
}

} // namespace

enum class byte_mode { normal, mrt_d2d, d2d_replay };

static int parse_mode(int, char *const argv[], void *data)
{
    auto &mode = *static_cast<byte_mode *>(data);
    if (mode != byte_mode::normal) return 0;
    if (!strcmp(argv[0], "--mrt-d2d")) mode = byte_mode::mrt_d2d;
    else if (!strcmp(argv[0], "--d2d-replay")) mode = byte_mode::d2d_replay;
    else return 0;
    return 1;
}

static int finish_checks()
{
    printf("%s checks=%u failures=%u\n", failures ? "FAIL" : "PASS", checks, failures);
    const bool passed = failures == 0;
    probe_result(stdout, "byte targets", passed);
    return probe_finish(stdout, passed ? 0 : 1);
}

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    byte_mode mode = byte_mode::normal;
    probe_options options;
    if (!probe_parse(argc, argv, parse_mode, &mode, &options) ||
        (mode != byte_mode::normal && options.adapter != PROBE_OURS)) {
        probe_result(stdout, "arguments", false);
        return probe_finish(stdout, 2);
    }
    if (mode == byte_mode::d2d_replay) {
        d2d_replay_cases();
        return finish_checks();
    }
    if (mode == byte_mode::mrt_d2d) {
        gpu ours = create_gpu(PROBE_OURS, D3D11_CREATE_DEVICE_BGRA_SUPPORT),
            warp = create_gpu(PROBE_WARP, D3D11_CREATE_DEVICE_BGRA_SUPPORT);
        mrt_cases(ours, warp);
        d2d_cases(ours, warp);
        drain(ours);
        drain(warp);
        return finish_checks();
    }
    const bool paired = options.adapter == PROBE_OURS;
    gpu ours = create_gpu(options.adapter);
    feature_levels(options.adapter);
    gpu warp;
    if (paired) warp = create_gpu(PROBE_WARP);
    const struct { DXGI_FORMAT format; const char *name; } formats[] = {
        {DXGI_FORMAT_R8_UNORM, "R8"}, {DXGI_FORMAT_A8_UNORM, "A8"}};
    // Inside one 64x8 block, not a multiple of it, and a full screen.
    const struct { UINT width, height; } sizes[] = {{16, 4}, {100, 20}, {513, 257}, {1280, 800}};
    for (const auto &f : formats) {
        support_agrees(ours, f.name, f.format);
        for (const auto &size : sizes) {
            std::vector<snapshot> a, b;
            printf("=== %s %ux%u\n", f.name, size.width, size.height);
            run_scene(ours, f.format, size.width, size.height, a);
            if (paired) {
                run_scene(warp, f.format, size.width, size.height, b);
                reference_pattern(f.name, f.format, size.width, size.height, b);
                compare(f.name, size.width, size.height, a, b);
            } else {
                reference_pattern(f.name, f.format, size.width, size.height, a);
            }
            char label[96];
            snprintf(label, sizeof(label), "%s %ux%u device still there", f.name, size.width,
                size.height);
            judge(label, ours.device->GetDeviceRemovedReason() == S_OK);
        }
    }
    drain(ours);
    if (paired) {
        drain(warp);
    }
    return finish_checks();
}
