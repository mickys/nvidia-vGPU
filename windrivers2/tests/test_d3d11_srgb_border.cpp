// SPDX-License-Identifier: MIT
// Why linear filtering of a custom BORDER colour through an sRGB view differs
// from WARP by up to two 8-bit levels (card #154). A 4x4 sRGB texture is drawn
// over coordinates -0.5..1.5, as test_d3d11_default_sampler --border-compare
// does, into a float target, three ways:
//   border         the border sampler, orange (1, 0.25, 0, 0.5)
//   border-exact   the border sampler, a colour that 8-bit texels hold exactly
//   texels         no border: the same pattern inside a 16x16 texture whose
//                  other texels hold border-exact's bytes, sampled with CLAMP
//                  so that every pixel has the same footprint
// and a point-sampled control of the same three. Each adapter's picture is also
// compared with exact arithmetic: sRGB texels decoded exactly, alpha linear,
// then bilinear weights, which are whole sixteenths here.
//
// Usage: test_d3d11_srgb_border
// Prints differences in 8-bit levels of a UNORM target (linear value times 255)
// and, for red, green and blue, in sRGB codes (the value encoded back to sRGB,
// times 255). Records only. Exit 0: every picture was made. 2: setup failure.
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
// Pixel i of 64 reads u = -0.5 + (i + 0.5) / 32. Every value here is a whole
// number of 1/512, so both addressings are exact in binary floating point.
float4 ps(float4 p : SV_Position) : SV_Target
{
    float2 uv = -0.5 + p.xy / 32.0;
    return image.Sample(state, uv);
}
float4 ps_padded(float4 p : SV_Position) : SV_Target
{
    float2 uv = -0.5 + p.xy / 32.0;
    return image.Sample(state, (uv * 4.0 + 6.0) / 16.0);
}
)";

static const UINT EXTENT = 64, PAD = 6, PADDED = 16;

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
static double encode(double v)
{
    if (!(v > 0.0)) return 0.0;
    if (v >= 1.0) return 1.0;
    return v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1.0 / 2.4) - 0.055;
}

// The pattern of --border-compare: R, G, B, A bytes of texel (x, y).
static void pattern(UINT x, UINT y, BYTE out[4])
{
    out[0] = static_cast<BYTE>(20 + x * 70);
    out[1] = static_cast<BYTE>(20 + y * 70);
    out[2] = static_cast<BYTE>(40 + (x ^ y) * 50);
    out[3] = 255;
}

// The orange as 8-bit sRGB red, green and blue and 8-bit linear alpha.
static const BYTE border_bytes[4] = {255, 137, 0, 128};

typedef std::vector<float> picture; // EXTENT * EXTENT * 4

struct gpu {
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    ID3D11VertexShader *vertex = nullptr;
    ID3D11PixelShader *plain = nullptr, *padded = nullptr;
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
    const char *const entries[] = {"vs", "ps", "ps_padded"};
    ID3DBlob *code[3] = {};
    for (UINT i = 0; i < 3; ++i)
        check(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, entries[i],
            i ? "ps_4_0" : "vs_4_0", 0, 0, &code[i], nullptr), "D3DCompile");
    check(g.device->CreateVertexShader(code[0]->GetBufferPointer(), code[0]->GetBufferSize(),
        nullptr, &g.vertex), "CreateVertexShader");
    check(g.device->CreatePixelShader(code[1]->GetBufferPointer(), code[1]->GetBufferSize(),
        nullptr, &g.plain), "CreatePixelShader");
    check(g.device->CreatePixelShader(code[2]->GetBufferPointer(), code[2]->GetBufferSize(),
        nullptr, &g.padded), "CreatePaddedPixelShader");
    D3D11_TEXTURE2D_DESC desc = {EXTENT, EXTENT, 1, 1, target_format, {1, 0},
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

static float from_half(unsigned short h)
{
    const int exponent = (h >> 10) & 31, mantissa = h & 1023;
    const double value = exponent ? std::ldexp(1024.0 + mantissa, exponent - 25) :
        std::ldexp(static_cast<double>(mantissa), -24);
    return static_cast<float>(h & 0x8000 ? -value : value);
}

// bgra: the channel order of the texture. border: the sampler's colour, or null
// to sample the padded texture with CLAMP.
static picture draw(gpu &g, bool bgra, const float *border, bool linear)
{
    const UINT size = border ? 4 : PADDED;
    std::vector<BYTE> texels(size * size * 4);
    for (UINT y = 0; y < size; ++y)
        for (UINT x = 0; x < size; ++x) {
            BYTE value[4];
            const int px = static_cast<int>(x) - (border ? 0 : static_cast<int>(PAD));
            const int py = static_cast<int>(y) - (border ? 0 : static_cast<int>(PAD));
            if (px >= 0 && px < 4 && py >= 0 && py < 4) {
                // The same bytes in both channel orders, as --border-compare
                // uploads them, so BGRA8 reads red and blue exchanged.
                pattern(px, py, value);
            } else {
                memcpy(value, border_bytes, 4);
                if (bgra) std::swap(value[0], value[2]);
            }
            memcpy(&texels[(y * size + x) * 4], value, 4);
        }
    const D3D11_TEXTURE2D_DESC desc = {size, size, 1, 1,
        bgra ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    const D3D11_SUBRESOURCE_DATA data = {texels.data(), size * 4, 0};
    ID3D11Texture2D *texture = nullptr;
    ID3D11ShaderResourceView *source = nullptr;
    check(g.device->CreateTexture2D(&desc, &data, &texture), "CreateTexture");
    check(g.device->CreateShaderResourceView(texture, nullptr, &source), "CreateSRV");
    const D3D11_TEXTURE_ADDRESS_MODE address =
        border ? D3D11_TEXTURE_ADDRESS_BORDER : D3D11_TEXTURE_ADDRESS_CLAMP;
    D3D11_SAMPLER_DESC sampling = {linear ? D3D11_FILTER_MIN_MAG_MIP_LINEAR :
        D3D11_FILTER_MIN_MAG_MIP_POINT, address, address, address, 0, 1,
        D3D11_COMPARISON_NEVER, {0, 0, 0, 0}, 0, D3D11_FLOAT32_MAX};
    if (border) memcpy(sampling.BorderColor, border, sizeof(sampling.BorderColor));
    ID3D11SamplerState *sampler = nullptr;
    check(g.device->CreateSamplerState(&sampling, &sampler), "CreateSampler");
    const D3D11_VIEWPORT viewport = {0, 0, float(EXTENT), float(EXTENT), 0, 1};
    const float clear[4] = {1, 0, 1, 1};
    g.context->ClearRenderTargetView(g.view, clear);
    g.context->OMSetRenderTargets(1, &g.view, nullptr);
    g.context->RSSetViewports(1, &viewport);
    g.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g.context->VSSetShader(g.vertex, nullptr, 0);
    g.context->PSSetShader(border ? g.plain : g.padded, nullptr, 0);
    g.context->PSSetSamplers(0, 1, &sampler);
    g.context->PSSetShaderResources(0, 1, &source);
    g.context->Draw(3, 0);
    g.context->CopyResource(g.staging, g.target);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    check(g.context->Map(g.staging, 0, D3D11_MAP_READ, 0, &mapped), "Map");
    picture out(EXTENT * EXTENT * 4);
    for (UINT y = 0; y < EXTENT; ++y) {
        const BYTE *row = static_cast<const BYTE *>(mapped.pData) + size_t(y) * mapped.RowPitch;
        for (UINT i = 0; i < EXTENT * 4; ++i) {
            if (target_format == DXGI_FORMAT_R32G32B32A32_FLOAT) {
                memcpy(&out[y * EXTENT * 4 + i], row + i * 4, 4);
            } else {
                unsigned short half;
                memcpy(&half, row + i * 2, 2);
                out[y * EXTENT * 4 + i] = from_half(half);
            }
        }
    }
    g.context->Unmap(g.staging, 0);
    check(g.device->GetDeviceRemovedReason(), "DeviceRemovedReason");
    bool untouched = true;
    for (size_t i = 0; i < out.size() && untouched; ++i) untouched = out[i] == clear[i % 4];
    if (untouched) {
        puts("a draw changed nothing");
        probe_result(stdout, "draw", false);
        std::exit(probe_finish(stdout, 2));
    }
    ID3D11ShaderResourceView *none = nullptr;
    g.context->PSSetShaderResources(0, 1, &none);
    sampler->Release();
    source->Release();
    texture->Release();
    return out;
}

// The exact picture: texels decoded exactly, outside texels the given linear
// colour, bilinear with the pixel's exact weights (or the nearest texel).
static picture reference(bool bgra, const double outside[4], bool linear)
{
    picture out(EXTENT * EXTENT * 4);
    const auto texel = [&](int x, int y, UINT c) {
        if (x < 0 || x > 3 || y < 0 || y > 3) return outside[c];
        BYTE value[4];
        pattern(x, y, value);
        if (bgra) std::swap(value[0], value[2]);
        return c < 3 ? decode(value[c] / 255.0) : value[c] / 255.0;
    };
    for (UINT py = 0; py < EXTENT; ++py)
        for (UINT px = 0; px < EXTENT; ++px) {
            const double u = (-0.5 + (px + 0.5) / 32.0) * 4.0;
            const double v = (-0.5 + (py + 0.5) / 32.0) * 4.0;
            const int x0 = static_cast<int>(std::floor(u - 0.5));
            const int y0 = static_cast<int>(std::floor(v - 0.5));
            const double fx = u - 0.5 - x0, fy = v - 0.5 - y0;
            for (UINT c = 0; c < 4; ++c) {
                double value;
                if (!linear)
                    value = texel(static_cast<int>(std::floor(u)),
                        static_cast<int>(std::floor(v)), c);
                else
                    value = (texel(x0, y0, c) * (1 - fx) + texel(x0 + 1, y0, c) * fx) * (1 - fy) +
                        (texel(x0, y0 + 1, c) * (1 - fx) + texel(x0 + 1, y0 + 1, c) * fx) * fy;
                out[(py * EXTENT + px) * 4 + c] = static_cast<float>(value);
            }
        }
    return out;
}

// Whether the pixel's linear footprint reaches outside the 4x4 pattern.
static bool blends_outside(UINT px, UINT py)
{
    const double u = (-0.5 + (px + 0.5) / 32.0) * 4.0, v = (-0.5 + (py + 0.5) / 32.0) * 4.0;
    return u < 0.5 || u > 3.5 || v < 0.5 || v > 3.5;
}

static void compare(const char *name, const picture &a, const picture &b)
{
    double most_linear = 0, most_code = 0, inner_linear = 0;
    struct region { unsigned pixels = 0, over_one = 0, max_delta = 0; };
    region edge, interior;
    UINT worst_pixel = 0, worst_channel = 0;
    for (UINT py = 0; py < EXTENT; ++py)
        for (UINT px = 0; px < EXTENT; ++px) {
            // Classify by the texture footprint. The edge region includes
            // all samples whose footprint extends into the border colour.
            const bool outside = blends_outside(px, py);
            region &stats = outside ? edge : interior;
            ++stats.pixels;
            bool over = false;
            for (UINT c = 0; c < 4; ++c) {
                const size_t at = (py * EXTENT + px) * 4 + c;
                const double levels = std::fabs(a[at] - b[at]) * 255.0;
                if (levels > most_linear) {
                    most_linear = levels;
                    worst_pixel = py * EXTENT + px;
                    worst_channel = c;
                }
                if (!outside) inner_linear = std::max(inner_linear, levels);
                if (c < 3)
                    most_code = std::max(most_code,
                        std::fabs(encode(a[at]) - encode(b[at])) * 255.0);
                // As an 8-bit UNORM target would hold them.
                const int ia = static_cast<int>(std::min(1.f, std::max(0.f, a[at])) * 255.f + 0.5f);
                const int ib = static_cast<int>(std::min(1.f, std::max(0.f, b[at])) * 255.f + 0.5f);
                const unsigned d = static_cast<unsigned>(std::abs(ia - ib));
                stats.max_delta = std::max(stats.max_delta, d);
                over |= d > 1;
            }
            stats.over_one += over;
        }
    const size_t at = worst_pixel * 4;
    printf("compare %s: max_levels=%.4f max_srgb_codes=%.4f texel_only_max_levels=%.4f "
        "unorm8_max=%u unorm8_pixels_over_1=%u (texels only %u) worst pixel=(%u,%u) channel=%u "
        "a=%.6f b=%.6f\n", name, most_linear, most_code, inner_linear,
        std::max(edge.max_delta, interior.max_delta), edge.over_one + interior.over_one,
        interior.over_one, worst_pixel % EXTENT, worst_pixel / EXTENT,
        worst_channel, a[at + worst_channel], b[at + worst_channel]);
    printf("regions %s: edge pixels=%u over_1=%u max=%u; interior pixels=%u over_1=%u max=%u\n",
        name, edge.pixels, edge.over_one, edge.max_delta,
        interior.pixels, interior.over_one, interior.max_delta);
}

int main(int argc, char **argv)
{
    probe_options options;
    if (!probe_parse(argc, argv, nullptr, nullptr, &options) ||
        options.adapter != PROBE_OURS) {
        probe_result(stdout, "arguments", false);
        return probe_finish(stdout, 2);
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    gpu ours = open_gpu(PROBE_OURS);
    gpu warp = open_gpu(PROBE_WARP);
    printf("target format %u\n", static_cast<unsigned>(target_format));

    const float orange[4] = {1, 0.25f, 0, 0.5f};
    const float exact[4] = {1, static_cast<float>(decode(137.0 / 255.0)), 0, 128.f / 255.f};
    printf("exact border linear green=%.8f alpha=%.8f; the 8-bit sRGB copy of 0.25 is %d\n",
        exact[1], exact[3], static_cast<int>(encode(0.25) * 255.0 + 0.5));
    const double outside_orange[4] = {1, 0.25, 0, 0.5};
    const double outside_exact[4] = {1, decode(137.0 / 255.0), 0, 128.0 / 255.0};

    for (int bgra = 0; bgra < 2; ++bgra)
        for (int linear = 0; linear < 2; ++linear) {
            printf("=== %s %s\n", bgra ? "B8G8R8A8_SRGB" : "R8G8B8A8_SRGB",
                linear ? "linear" : "point");
            const picture our_border = draw(ours, bgra, orange, linear);
            const picture our_exact = draw(ours, bgra, exact, linear);
            const picture our_texels = draw(ours, bgra, nullptr, linear);
            const picture warp_border = draw(warp, bgra, orange, linear);
            const picture warp_exact = draw(warp, bgra, exact, linear);
            const picture warp_texels = draw(warp, bgra, nullptr, linear);
            const picture ideal_orange = reference(bgra, outside_orange, linear);
            const picture ideal_exact = reference(bgra, outside_exact, linear);
            compare("vgpu border vs warp border", our_border, warp_border);
            compare("vgpu border-exact vs warp border-exact", our_exact, warp_exact);
            compare("vgpu texels vs warp texels", our_texels, warp_texels);
            compare("vgpu border-exact vs vgpu texels", our_exact, our_texels);
            compare("vgpu border vs vgpu border-exact", our_border, our_exact);
            compare("warp border-exact vs warp texels", warp_exact, warp_texels);
            compare("vgpu border vs exact math", our_border, ideal_orange);
            compare("warp border vs exact math", warp_border, ideal_orange);
            compare("vgpu texels vs exact math", our_texels, ideal_exact);
            compare("warp texels vs exact math", warp_texels, ideal_exact);
            // The card's example pixel, (16, 32).
            const size_t at = (32 * EXTENT + 16) * 4;
            const picture *const all[] = {&our_border, &our_texels, &warp_border,
                &warp_texels, &ideal_orange};
            const char *const names[] = {"vgpu-border", "vgpu-texels", "warp-border",
                "warp-texels", "exact-math"};
            for (UINT i = 0; i < 5; ++i)
                printf("pixel(16,32) %s linear*255=%.4f,%.4f,%.4f,%.4f\n", names[i],
                    (*all[i])[at] * 255, (*all[i])[at + 1] * 255, (*all[i])[at + 2] * 255,
                    (*all[i])[at + 3] * 255);
        }
    check(probe_d3d11_drain(ours.device, ours.context, 5000), "vGPU drain");
    check(probe_d3d11_drain(warp.device, warp.context, 5000), "WARP drain");
    puts("DONE");
    probe_result(stdout, "measurements", true);
    return probe_finish(stdout, 0);
}
