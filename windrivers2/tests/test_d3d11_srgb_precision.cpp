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
// Usage: test_d3d11_srgb_precision
// Records only. Exit 0: every picture was made. 2: setup failure.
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
#include "../src/um/osvgpu_test_adapter.hpp"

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
    std::exit(2);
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

static gpu open_gpu(IDXGIAdapter *adapter, bool warp)
{
    gpu g;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0;
    D3D_FEATURE_LEVEL selected;
    check(D3D11CreateDevice(adapter, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_UNKNOWN,
        nullptr, 0, &level, 1, D3D11_SDK_VERSION, &g.device, &selected, &g.context),
        "D3D11CreateDevice");
    if (!warp && !osvgpu_test_adapter_identity(g.device, adapter)) std::exit(2);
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
    if (FAILED(made) && !warp && target_format == DXGI_FORMAT_R32G32B32A32_FLOAT) {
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

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    IDXGIFactory *factory = nullptr;
    check(CreateDXGIFactory(__uuidof(IDXGIFactory), reinterpret_cast<void **>(&factory)),
        "CreateDXGIFactory");
    IDXGIAdapter *adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters(i, &adapter) == S_OK; ++i) {
        DXGI_ADAPTER_DESC info = {};
        adapter->GetDesc(&info);
        if (info.VendorId == 0x10de && wcsstr(info.Description, L"Open Source vGPU")) break;
        adapter->Release();
        adapter = nullptr;
    }
    if (!adapter) { puts("Open Source vGPU adapter not found"); return 2; }
    gpu ours = open_gpu(adapter, false);
    gpu warp = open_gpu(nullptr, true);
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
    puts("DONE");
    return 0;
}
