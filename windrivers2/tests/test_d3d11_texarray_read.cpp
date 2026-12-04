// SPDX-License-Identifier: MIT
// Card #226: native pass for #194. Texture2DArray SampleLevel and Load in a
// ps_4_0 pixel shader on the vGPU and on WARP in one process.
// A 8x4 RGBA8 Texture2DArray with 4 layers and 4 mips holds a pattern keyed by
// (layer, mip, x, y, channel); texel (0,0) exists at every level, and uv
// (1/16, 1/8) reads it with a point sampler at every level.
//   SampleLevel (t1, point sampler): layers 0..3 x levels 0..3
//   Load (t0, no sampler): the same layers and levels, so layers other than 0
//   are read at several mips (#226 item 3)
//   The card's original shaders (t1): SampleLevel(point, float3(0.001, 0.001,
//   0), 0), and Load(int4(0, 0, 0, level)) with the level from a constant
//   buffer (#226 item 1)
//   Load out of range: layer -1, layer 4 (one past the last), mip 4 (one past
//   the last), recorded (#226 item 4)
// The target is cleared to a non-zero colour before the draws, and one
// never-drawn pixel (row 4, column 3) prints as the control, so a written
// zero can be told from an untouched pixel.
// Drawn into an R8G8B8A8_UNORM 8x5 target; UNORM byte values round-trip
// exactly through it.
//
// Usage: test_d3d11_texarray_read
// Prints one line per reading and a verdict. Exit 0: every in-range reading
// matches the pattern on both adapters. 1: mismatch. 2: setup failure.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "native_harness/d3d.h"

static const char shader[] = R"(
Texture2DArray array0 : register(t0);
Texture2DArray array1 : register(t1);
SamplerState state : register(s0);
cbuffer Params : register(b0) { uint level; };
struct Vertex { float4 position : SV_Position; };
float4 vs(uint id : SV_VertexID) : SV_Position
{
    return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1);
}
// cols 0-3 x rows 0-3: SampleLevel at layer (col), mip (row), texel (0,0).
float4 ps_sample(float4 p : SV_Position) : SV_Target
{
    uint layer = (uint)(p.x - 0.5);
    uint mip = (uint)(p.y - 0.5);
    return array1.SampleLevel(state, float3(1.0 / 16.0, 1.0 / 8.0, layer), mip);
}
// cols 4-7 x rows 0-3: Load texel (0,0) at layer (col - 4), mip (row).
float4 ps_load(float4 p : SV_Position) : SV_Target
{
    uint layer = (uint)(p.x - 4.5);
    uint mip = (uint)(p.y - 0.5);
    return array0.Load(int4(0, 0, layer, mip));
}
// row 4 col 4: the card's original SampleLevel shader (t1, layer 0, level 0).
float4 ps_orig_sample(float4 p : SV_Position) : SV_Target
{
    return array1.SampleLevel(state, float3(0.001, 0.001, 0), 0);
}
// row 4 col 5: the card's original Load shader (t1, layer 0, level from b0).
float4 ps_orig_load(float4 p : SV_Position) : SV_Target
{
    return array1.Load(int4(0, 0, 0, level));
}
// row 4: col 0 layer -1, col 1 layer 4, col 2 mip 4 (all out of range).
float4 ps_oob(float4 p : SV_Position) : SV_Target
{
    uint col = (uint)(p.x - 0.5);
    int layer = col == 0 ? -1 : col == 1 ? 4 : 0;
    uint mip = col == 2 ? 4 : 0;
    return array0.Load(int4(0, 0, layer, mip));
}
)";

static const UINT WIDTH = 8, HEIGHT = 5, LAYERS = 4, MIPS = 4;
// The clear colour: non-zero, so an untouched pixel is told from a written
// zero. Row 4 column 3 is never drawn and prints as the control.
static const float CLEAR[4] = {1, 0, 1, 1};

static void check(HRESULT status, const char *what)
{
    if (SUCCEEDED(status)) return;
    printf("%s failed hr=0x%08lx\n", what, static_cast<unsigned long>(status));
    probe_result(stdout, "D3D11 operation", false);
    std::exit(probe_finish(stdout, 2));
}

static BYTE pattern(UINT layer, UINT mip, UINT x, UINT y, UINT ch)
{
    return static_cast<BYTE>((17 + layer * 53 + mip * 31 + y * 11 + x * 5 + ch * 3) & 0xff);
}

struct gpu {
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    ID3D11VertexShader *vertex = nullptr;
    ID3D11PixelShader *sample = nullptr, *load = nullptr, *orig_sample = nullptr,
        *orig_load = nullptr, *oob = nullptr;
    ID3D11Buffer *params = nullptr;
    ID3D11Texture2D *target = nullptr, *staging = nullptr;
    ID3D11RenderTargetView *view = nullptr;
};

static gpu open_gpu(probe_adapter adapter, const char *name)
{
    gpu g;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0;
    if (FAILED(probe_d3d11_create(adapter, 0, &level, 1, &g.device, &g.context))) {
        probe_result(stdout, "device creation", false);
        std::exit(probe_finish(stdout, 2));
    }
    const char *const entries[] = {"vs", "ps_sample", "ps_load", "ps_orig_sample",
        "ps_orig_load", "ps_oob"};
    ID3D11PixelShader **target_ps[] = {nullptr, &g.sample, &g.load, &g.orig_sample,
        &g.orig_load, &g.oob};
    for (UINT i = 0; i < 6; ++i) {
        ID3DBlob *code = nullptr, *errors = nullptr;
        HRESULT hr = D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr,
            entries[i], i ? "ps_4_0" : "vs_4_0", 0, 0, &code, &errors);
        if (FAILED(hr) && errors) {
            printf("%s compiler output: %s\n", entries[i],
                static_cast<const char *>(errors->GetBufferPointer()));
            errors->Release();
        }
        check(hr, entries[i]);
        if (!target_ps[i]) {
            check(g.device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(),
                nullptr, &g.vertex), "CreateVertexShader");
        } else {
            HRESULT made = g.device->CreatePixelShader(code->GetBufferPointer(),
                code->GetBufferSize(), nullptr, target_ps[i]);
            printf("%s CreatePixelShader %s hr=0x%08lx\n", name, entries[i],
                static_cast<unsigned long>(made));
            check(made, entries[i]);
        }
        code->Release();
    }
    const D3D11_TEXTURE2D_DESC desc = {WIDTH, HEIGHT, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM,
        {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    check(g.device->CreateTexture2D(&desc, nullptr, &g.target), "CreateTarget");
    check(g.device->CreateRenderTargetView(g.target, nullptr, &g.view), "CreateRTV");
    D3D11_TEXTURE2D_DESC copy = desc;
    copy.Usage = D3D11_USAGE_STAGING;
    copy.BindFlags = 0;
    copy.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(g.device->CreateTexture2D(&copy, nullptr, &g.staging), "CreateStaging");
    const UINT levels[4] = {2, 0, 0, 0}; // the constant buffer's level = 2
    const D3D11_BUFFER_DESC buf_desc = {16, D3D11_USAGE_IMMUTABLE,
        D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    const D3D11_SUBRESOURCE_DATA buf_data = {levels, 0, 0};
    check(g.device->CreateBuffer(&buf_desc, &buf_data, &g.params), "CreateParams");
    return g;
}

static void draw(gpu &g, ID3D11PixelShader *pixel, UINT x, UINT y, UINT w, UINT h,
    ID3D11SamplerState *sampler, ID3D11ShaderResourceView *array0,
    ID3D11ShaderResourceView *array1)
{
    const D3D11_VIEWPORT viewport = {float(x), float(y), float(w), float(h), 0, 1};
    g.context->OMSetRenderTargets(1, &g.view, nullptr);
    g.context->RSSetViewports(1, &viewport);
    g.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g.context->VSSetShader(g.vertex, nullptr, 0);
    g.context->PSSetShader(pixel, nullptr, 0);
    g.context->PSSetSamplers(0, 1, &sampler);
    g.context->PSSetConstantBuffers(0, 1, &g.params);
    ID3D11ShaderResourceView *resources[2] = {array0, array1};
    g.context->PSSetShaderResources(0, 2, resources);
    g.context->Draw(3, 0);
    ID3D11ShaderResourceView *none[2] = {};
    g.context->PSSetShaderResources(0, 2, none);
}

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    probe_options options;
    if (!probe_parse(argc, argv, nullptr, nullptr, &options)) {
        probe_result(stdout, "arguments", false);
        return probe_finish(stdout, 2);
    }
    const bool paired = options.adapter == PROBE_OURS;
    const char *name = paired ? "vgpu" : options.adapter == PROBE_WARP ? "warp" : "basic-render";
    gpu ours = open_gpu(options.adapter, name);
    gpu warp;
    if (paired) warp = open_gpu(PROBE_WARP, "warp");
    const UINT device_count = paired ? 2 : 1;

    // The array: pattern texels at every layer and level.
    std::vector<BYTE> texels(LAYERS * MIPS * 8 * 4 * 4);
    std::vector<D3D11_SUBRESOURCE_DATA> data(LAYERS * MIPS);
    for (UINT layer = 0; layer < LAYERS; ++layer)
        for (UINT mip = 0; mip < MIPS; ++mip) {
            const UINT w = 8 >> mip ? 8 >> mip : 1, h = 4 >> mip ? 4 >> mip : 1;
            BYTE *level = texels.data() + (layer * MIPS + mip) * 8 * 4 * 4;
            for (UINT y = 0; y < h; ++y)
                for (UINT x = 0; x < w; ++x)
                    for (UINT ch = 0; ch < 4; ++ch)
                        level[(y * 8 + x) * 4 + ch] = pattern(layer, mip, x, y, ch);
            data[layer * MIPS + mip] = {level, 8 * 4, 0};
        }
    const D3D11_TEXTURE2D_DESC array_desc = {8, 4, MIPS, LAYERS, DXGI_FORMAT_R8G8B8A8_UNORM,
        {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    D3D11_SHADER_RESOURCE_VIEW_DESC view_desc = {};
    view_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    view_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    view_desc.Texture2DArray = {0, MIPS, 0, LAYERS};
    ID3D11Texture2D *arrays[2] = {};
    ID3D11ShaderResourceView *views[2][2] = {};
    for (UINT i = 0; i < device_count; ++i) {
        gpu &g = i ? warp : ours;
        check(g.device->CreateTexture2D(&array_desc, data.data(), &arrays[i]), "CreateArray");
        check(g.device->CreateShaderResourceView(arrays[i], &view_desc, &views[i][0]),
            "CreateSRV(t0)");
        check(g.device->CreateShaderResourceView(arrays[i], &view_desc, &views[i][1]),
            "CreateSRV(t1)");
    }
    const D3D11_SAMPLER_DESC sampling = {D3D11_FILTER_MIN_MAG_MIP_POINT,
        D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP,
        D3D11_TEXTURE_ADDRESS_CLAMP, 0, 1, D3D11_COMPARISON_NEVER, {0, 0, 0, 0},
        0, D3D11_FLOAT32_MAX};
    ID3D11SamplerState *samplers[2] = {};
    for (UINT i = 0; i < device_count; ++i)
        check((i ? warp : ours).device->CreateSamplerState(&sampling, &samplers[i]),
            "CreateSampler");

    for (UINT i = 0; i < device_count; ++i) {
        gpu &g = i ? warp : ours;
        g.context->ClearRenderTargetView(g.view, CLEAR);
        draw(g, g.sample, 0, 0, 4, 4, samplers[i], views[i][0], views[i][1]);
        draw(g, g.load, 4, 0, 4, 4, samplers[i], views[i][0], views[i][1]);
        draw(g, g.orig_sample, 4, 4, 1, 1, samplers[i], views[i][0], views[i][1]);
        draw(g, g.orig_load, 5, 4, 1, 1, samplers[i], views[i][0], views[i][1]);
        draw(g, g.oob, 0, 4, 3, 1, samplers[i], views[i][0], views[i][1]);
    }

    unsigned failures = 0;
    for (UINT i = 0; i < device_count; ++i) {
        gpu &g = i ? warp : ours;
        const char *backend = i ? "warp" : name;
        g.context->CopyResource(g.staging, g.target);
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        check(g.context->Map(g.staging, 0, D3D11_MAP_READ, 0, &mapped), "Map");
        for (UINT row = 0; row < 4; ++row)
            for (UINT col = 0; col < 8; ++col) {
                const UINT layer = col % 4, mip = row;
                const char *how = col < 4 ? "SampleLevel" : "Load";
                const BYTE *px = static_cast<const BYTE *>(mapped.pData) +
                    row * mapped.RowPitch + col * 4;
                unsigned wrong = 0;
                for (UINT ch = 0; ch < 4; ++ch)
                    wrong += px[ch] != pattern(layer, mip, 0, 0, ch);
                if (wrong) ++failures;
                printf("%s %s layer=%u mip=%u texel(0,0): %u,%u,%u,%u %s\n", backend, how,
                    layer, mip, px[0], px[1], px[2], px[3],
                    wrong ? "WRONG" : "matches pattern");
            }
        const BYTE *last = static_cast<const BYTE *>(mapped.pData) + 4 * mapped.RowPitch;
        // Row 4: cols 0-2 out of range (recorded), col 3 the never-drawn
        // control (the clear colour), cols 4-5 the original shaders.
        printf("%s Load layer=-1 mip=0: %u,%u,%u,%u\n", backend,
            last[0], last[1], last[2], last[3]);
        printf("%s Load layer=4 mip=0: %u,%u,%u,%u\n", backend,
            last[4], last[5], last[6], last[7]);
        printf("%s Load layer=0 mip=4: %u,%u,%u,%u\n", backend,
            last[8], last[9], last[10], last[11]);
        printf("%s control (never drawn, the clear colour): %u,%u,%u,%u\n", backend,
            last[12], last[13], last[14], last[15]);
        unsigned orig_wrong = 0;
        for (UINT ch = 0; ch < 4; ++ch) {
            orig_wrong += last[16 + ch] != pattern(0, 0, 0, 0, ch);
            orig_wrong += last[20 + ch] != pattern(0, 2, 0, 0, ch);
        }
        if (orig_wrong) failures += orig_wrong;
        printf("%s orig SampleLevel(t1, layer 0, level 0): %u,%u,%u,%u %s\n", backend,
            last[16], last[17], last[18], last[19], orig_wrong ? "" : "(matches)");
        printf("%s orig Load(t1, layer 0, level 2 from b0): %u,%u,%u,%u %s\n", backend,
            last[20], last[21], last[22], last[23], orig_wrong ? "" : "(matches)");
        g.context->Unmap(g.staging, 0);
        if (FAILED(probe_d3d11_drain(g.device, g.context, 5000))) {
            probe_result(stdout, "context drain", false);
            std::exit(probe_finish(stdout, 1));
        }
        printf("%s: device not removed\n", backend);
    }
    printf(failures ? "FAIL: %u readings differ\n" : "PASS: every in-range reading matches\n",
        failures);
    const bool passed = failures == 0;
    probe_result(stdout, "texture array readback", passed);
    return probe_finish(stdout, passed ? 0 : 1);
}
