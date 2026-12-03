// SPDX-License-Identifier: MIT
// Card #191: at what precision does the vGPU filter sRGB texels linearly, and
// from which values does a dark texel's share get lost (rest of #154)?
// A 512x1 texture holds 256 pairs: texel 2i is the anchor code A, texel 2i+1
// is code i, both in red, alpha 255, green and blue 0. A 4352x4 float target
// renders one row per case; column i*17+k of a row samples between the pair's
// texel centres at weight k/16 on code i with a MIN_MAG_MIP_LINEAR sampler
// (k=0 and k=16 are linear-filter samples at the texel centres, not point
// samples). All coordinates are exact binary fractions.
//
// Cases (rows): sRGB anchor 255, sRGB anchor 128, UNORM anchor 255, UNORM
// anchor 128. The UNORM rows are the control: no conversion happens, so they
// show the filter's own precision. Each adapter (the vGPU and WARP in one
// process) draws the same four rows; the exact value is the decoded-texel
// bilinear blend. Raw values print one per line for offline analysis.
//
// Card #225: the same four cases are drawn again, into rows 4 to 7, with a
// MIN_MAG_MIP_POINT sampler ("point-" lines). There k=0 reads the anchor and
// k=16 reads code i, so these rows give each texel's own decoded value. The
// exact value of a point sample is the nearer texel's; at k=8, halfway, either
// texel may be taken, and that column is only printed. Each point case also
// says how many of its texel-centre samples (k=0 and k=16) differ from the
// linear ones.
//
// Card #252: with --roundtrip only the round trip runs (the specification's
// 19.1.2, Data Invertability). A 256x1 R8G8B8A8_UNORM_SRGB texture holds every
// code once in each channel. It is read at exact texel centres, with a point
// and with a linear sampler, and the sample is written unchanged, blending off,
// into a 256x1 target. Into an sRGB target the bytes must come back as they
// went in. The control writes the same samples into a UNORM target, where R, G
// and B must come back converted to linear, so a draw that only copied bytes
// would show. "rt" lines give every texel's bytes as RRGGBBAA.
//
// Usage: test_d3d11_srgb_precision [--roundtrip]
// Records only. Exit 0: every picture was made. 2: setup failure.
// This holds for --roundtrip too: it exits 0 whether or not the bytes come back
// unchanged, so it cannot catch a regression. Its lines have to be read.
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

static const char shader[] = R"(
Texture2D image : register(t0);
SamplerState state : register(s0);
struct Vertex { float4 position : SV_Position; };
float4 vs(uint id : SV_VertexID) : SV_Position
{
    return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1);
}
// Column i*17+k samples u at weight k/16 between texels 2i and 2i+1 of the
// 512-texel pair texture: u = (2i + 0.5 + k/16) / 512, an exact binary
// fraction at every k.
float4 ps(float4 p : SV_Position) : SV_Target
{
    float col = floor(p.x - 0.5);
    float j = floor(col / 17.0);
    float k = col - j * 17.0;
    float u = (2.0 * j + 0.5 + k / 16.0) / 512.0;
    return image.Sample(state, float2(u, 0.5));
}
)";

static const UINT WIDTH = 256 * 17, CASES = 4, ROWS = 2 * CASES;

static void check(HRESULT status, const char *what)
{
    if (SUCCEEDED(status)) return;
    printf("%s failed hr=0x%08lx\n", what, static_cast<unsigned long>(status));
    probe_result(stdout, "setup", false);
    std::exit(probe_finish(stdout, 2));
}

static double decode(double s)
{
    return s <= 0.04045 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4);
}

// The sRGB code, not rounded, of a linear value.
static double encoded(double v)
{
    return 255 * (v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1 / 2.4) - 0.055);
}

typedef std::vector<float> picture; // WIDTH * ROWS * 4

struct gpu {
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    ID3D11VertexShader *vertex = nullptr;
    ID3D11PixelShader *pixel = nullptr;
    ID3D11Texture2D *target = nullptr, *staging = nullptr;
    ID3D11RenderTargetView *view = nullptr;
};

static DXGI_FORMAT target_format = DXGI_FORMAT_R32G32B32A32_FLOAT;

static gpu open_gpu(probe_adapter adapter)
{
    gpu g;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0;
    const HRESULT status = probe_d3d11_create(adapter, 0, &level, 1, &g.device, &g.context);
    if (FAILED(status)) {
        fprintf(stderr, "D3D11CreateDevice failed hr=0x%08lx\n", static_cast<unsigned long>(status));
        probe_result(stdout, "device creation", false);
        std::exit(probe_finish(stdout, 2));
    }
    const char *const entries[] = {"vs", "ps"};
    ID3DBlob *code[2] = {};
    for (UINT i = 0; i < 2; ++i)
        check(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, entries[i],
            i ? "ps_4_0" : "vs_4_0", 0, 0, &code[i], nullptr), "D3DCompile");
    check(g.device->CreateVertexShader(code[0]->GetBufferPointer(), code[0]->GetBufferSize(),
        nullptr, &g.vertex), "CreateVertexShader");
    check(g.device->CreatePixelShader(code[1]->GetBufferPointer(), code[1]->GetBufferSize(),
        nullptr, &g.pixel), "CreatePixelShader");
    D3D11_TEXTURE2D_DESC desc = {WIDTH, ROWS, 1, 1, target_format, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    HRESULT made = g.device->CreateTexture2D(&desc, nullptr, &g.target);
    if (SUCCEEDED(made)) made = g.device->CreateRenderTargetView(g.target, nullptr, &g.view);
    if (FAILED(made) && adapter == PROBE_OURS && target_format == DXGI_FORMAT_R32G32B32A32_FLOAT) {
        printf("R32G32B32A32_FLOAT target refused hr=0x%08lx, using R16G16B16A16_FLOAT\n",
            static_cast<unsigned long>(made));
        if (g.target) g.target->Release();
        target_format = desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        made = g.device->CreateTexture2D(&desc, nullptr, &g.target);
        if (SUCCEEDED(made)) made = g.device->CreateRenderTargetView(g.target, nullptr, &g.view);
    }
    check(made, "CreateTarget");
    desc.Format = target_format;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(g.device->CreateTexture2D(&desc, nullptr, &g.staging), "CreateStaging");
    return g;
}

static const char roundtrip_shader[] = R"(
Texture2D image : register(t0);
SamplerState state : register(s0);
float4 ps(float4 p : SV_Position) : SV_Target
{
    // Pixel x has its centre at x + 0.5, which is texel x's centre.
    return image.Sample(state, float2(p.x / 256.0, 0.5));
}
)";

// Draws the 256 texels into a 256x1 target of `format` and returns its bytes.
static std::vector<BYTE> through(gpu &g, const std::vector<BYTE> &texels,
    D3D11_FILTER filter, DXGI_FORMAT format)
{
    ID3DBlob *code = nullptr;
    check(D3DCompile(roundtrip_shader, sizeof(roundtrip_shader) - 1, nullptr, nullptr,
        nullptr, "ps", "ps_4_0", 0, 0, &code, nullptr), "D3DCompile roundtrip");
    ID3D11PixelShader *pixel = nullptr;
    check(g.device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(),
        nullptr, &pixel), "CreatePixelShader roundtrip");
    D3D11_TEXTURE2D_DESC desc = {256, 1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    const D3D11_SUBRESOURCE_DATA data = {texels.data(), 256 * 4, 0};
    ID3D11Texture2D *texture = nullptr, *target = nullptr, *staging = nullptr;
    ID3D11ShaderResourceView *source = nullptr;
    ID3D11RenderTargetView *view = nullptr;
    check(g.device->CreateTexture2D(&desc, &data, &texture), "CreateTexture roundtrip");
    check(g.device->CreateShaderResourceView(texture, nullptr, &source), "CreateSRV roundtrip");
    desc.Format = format;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    check(g.device->CreateTexture2D(&desc, nullptr, &target), "CreateTarget roundtrip");
    check(g.device->CreateRenderTargetView(target, nullptr, &view), "CreateRTV roundtrip");
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(g.device->CreateTexture2D(&desc, nullptr, &staging), "CreateStaging roundtrip");
    const D3D11_SAMPLER_DESC sampling = {filter,
        D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP,
        D3D11_TEXTURE_ADDRESS_CLAMP, 0, 1, D3D11_COMPARISON_NEVER, {0, 0, 0, 0},
        0, D3D11_FLOAT32_MAX};
    ID3D11SamplerState *sampler = nullptr;
    check(g.device->CreateSamplerState(&sampling, &sampler), "CreateSampler roundtrip");
    // A marker no case writes everywhere, so an untouched target shows.
    const float marker[4] = {1, 0, 1, 0};
    g.context->ClearRenderTargetView(view, marker);
    const D3D11_VIEWPORT viewport = {0, 0, 256, 1, 0, 1};
    g.context->OMSetRenderTargets(1, &view, nullptr);
    g.context->RSSetViewports(1, &viewport);
    g.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g.context->VSSetShader(g.vertex, nullptr, 0);
    g.context->PSSetShader(pixel, nullptr, 0);
    g.context->PSSetSamplers(0, 1, &sampler);
    g.context->PSSetShaderResources(0, 1, &source);
    g.context->Draw(3, 0);
    ID3D11ShaderResourceView *none = nullptr;
    g.context->PSSetShaderResources(0, 1, &none);
    g.context->OMSetRenderTargets(0, nullptr, nullptr);
    g.context->CopyResource(staging, target);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    check(g.context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped), "Map roundtrip");
    std::vector<BYTE> out(256 * 4);
    memcpy(out.data(), mapped.pData, out.size());
    g.context->Unmap(staging, 0);
    check(g.device->GetDeviceRemovedReason(), "DeviceRemovedReason roundtrip");
    sampler->Release();
    view->Release();
    source->Release();
    staging->Release();
    target->Release();
    texture->Release();
    pixel->Release();
    code->Release();
    return out;
}

static void roundtrip(gpu &ours, gpu &warp)
{
    // R runs up, G down and B starts half way, so each holds every code once;
    // alpha, which is not converted, runs up too.
    std::vector<BYTE> texels(256 * 4);
    for (UINT i = 0; i < 256; ++i) {
        texels[i * 4 + 0] = static_cast<BYTE>(i);
        texels[i * 4 + 1] = static_cast<BYTE>(255 - i);
        texels[i * 4 + 2] = static_cast<BYTE>(i + 128);
        texels[i * 4 + 3] = static_cast<BYTE>(i);
    }
    const D3D11_FILTER filters[] = {D3D11_FILTER_MIN_MAG_MIP_POINT,
        D3D11_FILTER_MIN_MAG_MIP_LINEAR};
    const char *const filter_names[] = {"point", "linear"};
    const DXGI_FORMAT formats[] = {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
        DXGI_FORMAT_R8G8B8A8_UNORM};
    const char *const format_names[] = {"srgb-target", "unorm-target"};
    for (UINT f = 0; f < 2; ++f) {
        for (UINT t = 0; t < 2; ++t) {
            const std::vector<BYTE> our = through(ours, texels, filters[f], formats[t]);
            const std::vector<BYTE> other = through(warp, texels, filters[f], formats[t]);
            UINT unlike_input[2] = {0, 0}, most[2] = {0, 0}, unlike_warp = 0;
            for (UINT i = 0; i < 256 * 4; ++i) {
                const BYTE got[2] = {our[i], other[i]};
                for (UINT d = 0; d < 2; ++d) {
                    const UINT off = static_cast<UINT>(std::abs(int(got[d]) - int(texels[i])));
                    unlike_input[d] += off != 0;
                    most[d] = std::max(most[d], off);
                }
                unlike_warp += our[i] != other[i];
            }
            for (UINT i = 0; i < 256; ++i) {
                const BYTE *in = &texels[i * 4], *a = &our[i * 4], *b = &other[i * 4];
                printf("rt %s %s texel=%u in=%02x%02x%02x%02x vgpu=%02x%02x%02x%02x "
                    "warp=%02x%02x%02x%02x\n", filter_names[f], format_names[t], i,
                    in[0], in[1], in[2], in[3], a[0], a[1], a[2], a[3],
                    b[0], b[1], b[2], b[3]);
            }
            printf("roundtrip %s %s: bytes unlike the input, of 1024: vgpu %u (largest "
                "difference %u), warp %u (largest difference %u); vgpu unlike warp %u\n",
                filter_names[f], format_names[t], unlike_input[0], most[0],
                unlike_input[1], most[1], unlike_warp);
        }
    }
}

static float from_half(unsigned short h)
{
    const int exponent = (h >> 10) & 31, mantissa = h & 1023;
    const double value = exponent ? std::ldexp(1024.0 + mantissa, exponent - 25) :
        std::ldexp(static_cast<double>(mantissa), -24);
    return static_cast<float>(h & 0x8000 ? -value : value);
}

// Renders one case into `row`: pairs (anchor, code) in red, sRGB or UNORM
// storage, sampled with `filter`.
static void draw(gpu &g, UINT row, UINT anchor, bool srgb, D3D11_FILTER filter)
{
    std::vector<BYTE> texels(512 * 4);
    for (UINT i = 0; i < 256; ++i) {
        texels[i * 8 + 0] = static_cast<BYTE>(anchor);
        texels[i * 8 + 3] = 255;
        texels[i * 8 + 4] = static_cast<BYTE>(i);
        texels[i * 8 + 7] = 255;
    }
    const D3D11_TEXTURE2D_DESC desc = {512, 1, 1, 1,
        srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    const D3D11_SUBRESOURCE_DATA data = {texels.data(), 512 * 4, 0};
    ID3D11Texture2D *texture = nullptr;
    ID3D11ShaderResourceView *source = nullptr;
    check(g.device->CreateTexture2D(&desc, &data, &texture), "CreateTexture");
    check(g.device->CreateShaderResourceView(texture, nullptr, &source), "CreateSRV");
    const D3D11_SAMPLER_DESC sampling = {filter,
        D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP,
        D3D11_TEXTURE_ADDRESS_CLAMP, 0, 1, D3D11_COMPARISON_NEVER, {0, 0, 0, 0},
        0, D3D11_FLOAT32_MAX};
    ID3D11SamplerState *sampler = nullptr;
    check(g.device->CreateSamplerState(&sampling, &sampler), "CreateSampler");
    const D3D11_VIEWPORT viewport = {0, float(row), float(WIDTH), 1, 0, 1};
    g.context->OMSetRenderTargets(1, &g.view, nullptr);
    g.context->RSSetViewports(1, &viewport);
    g.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g.context->VSSetShader(g.vertex, nullptr, 0);
    g.context->PSSetShader(g.pixel, nullptr, 0);
    g.context->PSSetSamplers(0, 1, &sampler);
    g.context->PSSetShaderResources(0, 1, &source);
    g.context->Draw(3, 0);
    ID3D11ShaderResourceView *none = nullptr;
    g.context->PSSetShaderResources(0, 1, &none);
    sampler->Release();
    source->Release();
    texture->Release();
}

static picture readback(gpu &g)
{
    g.context->CopyResource(g.staging, g.target);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    check(g.context->Map(g.staging, 0, D3D11_MAP_READ, 0, &mapped), "Map");
    picture out(WIDTH * ROWS * 4);
    for (UINT y = 0; y < ROWS; ++y) {
        const BYTE *row = static_cast<const BYTE *>(mapped.pData) + size_t(y) * mapped.RowPitch;
        for (UINT i = 0; i < WIDTH * 4; ++i) {
            if (target_format == DXGI_FORMAT_R32G32B32A32_FLOAT) {
                memcpy(&out[y * WIDTH * 4 + i], row + i * 4, 4);
            } else {
                unsigned short half;
                memcpy(&half, row + i * 2, 2);
                out[y * WIDTH * 4 + i] = from_half(half);
            }
        }
    }
    g.context->Unmap(g.staging, 0);
    check(g.device->GetDeviceRemovedReason(), "DeviceRemovedReason");
    return out;
}

static int parse_mode(int, char *const argv[], void *data)
{
    auto &roundtrip = *static_cast<bool *>(data);
    if (roundtrip || strcmp(argv[0], "--roundtrip")) return 0;
    roundtrip = true;
    return 1;
}

int main(int argc, char **argv)
{
    bool only_roundtrip = false;
    probe_options options;
    if (!probe_parse(argc, argv, parse_mode, &only_roundtrip, &options) ||
        options.adapter != PROBE_OURS) {
        probe_result(stdout, "arguments", false);
        return probe_finish(stdout, 2);
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    gpu ours = open_gpu(PROBE_OURS);
    gpu warp = open_gpu(PROBE_WARP);
    if (only_roundtrip) {
        roundtrip(ours, warp);
        check(probe_d3d11_drain(ours.device, ours.context, 5000), "vGPU drain");
        check(probe_d3d11_drain(warp.device, warp.context, 5000), "WARP drain");
        puts("DONE");
        probe_result(stdout, "measurements", true);
        return probe_finish(stdout, 0);
    }
    printf("target format %u\n", static_cast<unsigned>(target_format));

    const UINT anchors[CASES] = {255, 128, 255, 128};
    const bool srgb[CASES] = {true, true, false, false};
    const char *const names[CASES] = {"srgb-anchor255", "srgb-anchor128",
        "unorm-anchor255", "unorm-anchor128"};
    for (UINT row = 0; row < CASES; ++row) {
        for (gpu *g : {&ours, &warp}) {
            draw(*g, row, anchors[row], srgb[row], D3D11_FILTER_MIN_MAG_MIP_LINEAR);
            draw(*g, row + CASES, anchors[row], srgb[row],
                D3D11_FILTER_MIN_MAG_MIP_POINT);
        }
    }
    const picture our = readback(ours);
    const picture other = readback(warp);

    double most_ours_exact = 0, most_warp_exact = 0, most_ours_warp = 0;
    for (UINT row = 0; row < CASES; ++row) {
        double max_oe = 0, max_we = 0, max_ow = 0;
        for (UINT i = 0; i < 256; ++i) {
            const double va = srgb[row] ? decode(anchors[row] / 255.0) : anchors[row] / 255.0;
            const double vc = srgb[row] ? decode(i / 255.0) : i / 255.0;
            for (UINT k = 0; k < 17; ++k) {
                const double w = k / 16.0;
                const double exact = va * (1 - w) + vc * w;
                const size_t at = (row * WIDTH + i * 17 + k) * 4;
                const double o = our[at], b = other[at];
                max_oe = std::max(max_oe, std::fabs(o - exact));
                max_we = std::max(max_we, std::fabs(b - exact));
                max_ow = std::max(max_ow, std::fabs(o - b));
                printf("raw %s code=%u k=%u vgpu=%.8f warp=%.8f exact=%.8f\n", names[row],
                    i, k, o, b, exact);
            }
        }
        printf("case %s: vgpu vs exact max_levels=%.4f warp vs exact max_levels=%.4f "
            "vgpu vs warp max_levels=%.4f\n", names[row], max_oe * 255, max_we * 255,
            max_ow * 255);
        most_ours_exact = std::max(most_ours_exact, max_oe);
        most_warp_exact = std::max(most_warp_exact, max_we);
        most_ours_warp = std::max(most_ours_warp, max_ow);
    }
    printf("summary: vgpu vs exact max_levels=%.4f warp vs exact max_levels=%.4f "
        "vgpu vs warp max_levels=%.4f\n", most_ours_exact * 255, most_warp_exact * 255,
        most_ours_warp * 255);

    for (UINT row = 0; row < CASES; ++row) {
        double max_oe = 0, max_we = 0, max_ow = 0, ours_codes = 0, warp_codes = 0;
        UINT ours_differ = 0, warp_differ = 0;
        for (UINT i = 0; i < 256; ++i) {
            for (UINT k = 0; k < 17; ++k) {
                const UINT code = k < 8 ? anchors[row] : i;
                const double exact = srgb[row] ? decode(code / 255.0) : code / 255.0;
                const size_t linear = (row * WIDTH + i * 17 + k) * 4;
                const size_t at = linear + size_t(CASES) * WIDTH * 4;
                const double o = our[at], b = other[at];
                printf("raw point-%s code=%u k=%u vgpu=%.8f warp=%.8f exact=%.8f\n",
                    names[row], i, k, o, b, exact);
                max_ow = std::max(max_ow, std::fabs(o - b));
                if (k == 8) continue;
                max_oe = std::max(max_oe, std::fabs(o - exact));
                max_we = std::max(max_we, std::fabs(b - exact));
                if (srgb[row]) {
                    ours_codes = std::max(ours_codes, std::fabs(encoded(o) - code));
                    warp_codes = std::max(warp_codes, std::fabs(encoded(b) - code));
                }
                if (k == 0 || k == 16) {
                    ours_differ += our[at] != our[linear];
                    warp_differ += other[at] != other[linear];
                }
            }
        }
        printf("point case %s (k!=8): vgpu vs exact max_levels=%.4f warp vs exact "
            "max_levels=%.4f", names[row], max_oe * 255, max_we * 255);
        if (srgb[row])
            printf(" vgpu max_codes=%.4f warp max_codes=%.4f", ours_codes, warp_codes);
        printf("; vgpu vs warp, all columns, max_levels=%.4f; texel-centre samples "
            "unlike the linear ones: vgpu %u of 512, warp %u of 512\n", max_ow * 255,
            ours_differ, warp_differ);
    }
    check(probe_d3d11_drain(ours.device, ours.context, 5000), "vGPU drain");
    check(probe_d3d11_drain(warp.device, warp.context, 5000), "WARP drain");
    puts("DONE");
    probe_result(stdout, "measurements", true);
    return probe_finish(stdout, 0);
}
