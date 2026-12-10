/* SPDX-License-Identifier: MIT */
/* Run from the pinned Sunshine DirectX shader directory. The software D3D11
 * runtime executes the original HLSL. test_compiler_sunshine checks the SM89
 * translation separately against the same source revision. */
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static void check(HRESULT hr, const char *what)
{
    if (FAILED(hr)) {
        std::fprintf(stderr, "%s: 0x%08lx\n", what, static_cast<unsigned long>(hr));
        std::exit(1);
    }
}

template<class T> struct Com {
    T *p = nullptr;
    ~Com() { if (p) p->Release(); }
    T **out() { return &p; }
    T *operator->() const { return p; }
};

static void compile(const wchar_t *path, bool vs, Com<ID3DBlob> &code)
{
    Com<ID3DBlob> errors;
    const HRESULT hr = D3DCompileFromFile(path, nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        vs ? "main_vs" : "main_ps", vs ? "vs_5_0" : "ps_5_0",
        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.out(), errors.out());
    if (FAILED(hr) && errors.p)
        std::fputs(static_cast<const char *>(errors->GetBufferPointer()), stderr);
    check(hr, "D3DCompileFromFile");
}

enum class Shape { y, uv, scaled_uv, ayuv, y410, planar, cursor };
enum class Transfer { direct, srgb, pq };
enum class Blend { none, alpha, invert };

struct Case {
    const char *name;
    const wchar_t *vs, *ps;
    Shape shape;
    Transfer transfer;
    DXGI_FORMAT format;
    Blend blend = Blend::none;
    float white = 1.f;
};

#define Y L"convert_yuv420_planar_y_vs.hlsl"
#define UV L"convert_yuv420_packed_uv_type0_vs.hlsl"
#define SCALE L"convert_yuv420_packed_uv_type0s_vs.hlsl"
#define PACKED L"convert_yuv444_packed_vs.hlsl"
#define PLANAR L"convert_yuv444_planar_vs.hlsl"
#define CURSOR L"cursor_vs.hlsl"
#define CASE(name, vs, ps, shape, transfer, format) \
    {name, vs, L##ps, Shape::shape, Transfer::transfer, DXGI_FORMAT_##format}
static constexpr Case cases[] = {
    CASE("nv12-y", Y, "convert_yuv420_planar_y_ps.hlsl", y, direct, R8_UNORM),
    CASE("nv12-y-linear", Y, "convert_yuv420_planar_y_ps_linear.hlsl", y, srgb, R8_UNORM),
    CASE("p010-y", Y, "convert_yuv420_planar_y_ps.hlsl", y, direct, R16_UNORM),
    CASE("p010-y-linear", Y, "convert_yuv420_planar_y_ps_linear.hlsl", y, srgb, R16_UNORM),
    CASE("p010-y-hdr", Y, "convert_yuv420_planar_y_ps_perceptual_quantizer.hlsl", y, pq, R16_UNORM),
    CASE("nv12-uv", UV, "convert_yuv420_packed_uv_type0_ps.hlsl", uv, direct, R8G8_UNORM),
    CASE("nv12-uv-linear", UV, "convert_yuv420_packed_uv_type0_ps_linear.hlsl", uv, srgb, R8G8_UNORM),
    CASE("p010-uv", UV, "convert_yuv420_packed_uv_type0_ps.hlsl", uv, direct, R16G16_UNORM),
    CASE("p010-uv-linear", UV, "convert_yuv420_packed_uv_type0_ps_linear.hlsl", uv, srgb, R16G16_UNORM),
    CASE("p010-uv-hdr", UV, "convert_yuv420_packed_uv_type0_ps_perceptual_quantizer.hlsl", uv, pq, R16G16_UNORM),
    CASE("nv12-uv-scale", SCALE, "convert_yuv420_packed_uv_type0s_ps.hlsl", scaled_uv, direct, R8G8_UNORM),
    CASE("nv12-uv-scale-linear", SCALE, "convert_yuv420_packed_uv_type0s_ps_linear.hlsl", scaled_uv, srgb, R8G8_UNORM),
    CASE("p010-uv-scale", SCALE, "convert_yuv420_packed_uv_type0s_ps.hlsl", scaled_uv, direct, R16G16_UNORM),
    CASE("p010-uv-scale-linear", SCALE, "convert_yuv420_packed_uv_type0s_ps_linear.hlsl", scaled_uv, srgb, R16G16_UNORM),
    CASE("p010-uv-scale-hdr", SCALE, "convert_yuv420_packed_uv_type0s_ps_perceptual_quantizer.hlsl", scaled_uv, pq, R16G16_UNORM),
    CASE("ayuv", PACKED, "convert_yuv444_packed_ayuv_ps.hlsl", ayuv, direct, R8G8B8A8_UINT),
    CASE("ayuv-linear", PACKED, "convert_yuv444_packed_ayuv_ps_linear.hlsl", ayuv, srgb, R8G8B8A8_UINT),
    CASE("y410", PACKED, "convert_yuv444_packed_y410_ps.hlsl", y410, direct, R10G10B10A2_UINT),
    CASE("y410-linear", PACKED, "convert_yuv444_packed_y410_ps_linear.hlsl", y410, srgb, R10G10B10A2_UINT),
    CASE("y410-hdr", PACKED, "convert_yuv444_packed_y410_ps_perceptual_quantizer.hlsl", y410, pq, R10G10B10A2_UINT),
    CASE("444-planar", PLANAR, "convert_yuv444_planar_ps.hlsl", planar, direct, R16_UINT),
    CASE("444-planar-linear", PLANAR, "convert_yuv444_planar_ps_linear.hlsl", planar, srgb, R16_UINT),
    CASE("444-planar-hdr", PLANAR, "convert_yuv444_planar_ps_perceptual_quantizer.hlsl", planar, pq, R16_UINT),
    {"cursor-alpha", CURSOR, L"cursor_ps.hlsl", Shape::cursor, Transfer::direct,
        DXGI_FORMAT_R8G8B8A8_UNORM, Blend::alpha},
    {"cursor-invert", CURSOR, L"cursor_ps.hlsl", Shape::cursor, Transfer::direct,
        DXGI_FORMAT_R8G8B8A8_UNORM, Blend::invert},
    {"cursor-white-alpha", CURSOR, L"cursor_ps_normalize_white.hlsl", Shape::cursor,
        Transfer::direct, DXGI_FORMAT_R16G16B16A16_FLOAT, Blend::alpha, 300.f / 80.f},
    {"cursor-white-invert", CURSOR, L"cursor_ps_normalize_white.hlsl", Shape::cursor,
        Transfer::direct, DXGI_FORMAT_R16G16B16A16_FLOAT, Blend::invert, 300.f / 80.f},
};
#undef CASE
#undef Y
#undef UV
#undef SCALE
#undef PACKED
#undef PLANAR
#undef CURSOR

using Color = std::array<double, 4>;
constexpr unsigned extent = 8;
constexpr float background[] = {0.25f, 0.5f, 0.75f, 1.f};
using Image = std::array<Color, extent * extent>;

static bool semi_planar(const Case &c)
{
    return c.shape == Shape::y || c.shape == Shape::uv || c.shape == Shape::scaled_uv;
}

static bool p010(const Case &c)
{
    return c.format == DXGI_FORMAT_R16_UNORM || c.format == DXGI_FORMAT_R16G16_UNORM;
}

static std::array<double, 2> coefficients(const Case &c)
{
    return c.transfer == Transfer::pq || p010(c)
        ? std::array<double, 2>{0.2627, 0.0593}
        : std::array<double, 2>{0.2126, 0.0722};
}

struct Matrix {
    float row[3][4], range_y[2], range_uv[2];
};
static_assert(sizeof(Matrix) == 64, "Sunshine constant buffer");

static Matrix constants_for(const Case &c)
{
    const auto [kr, kb] = coefficients(c);
    const double kg = 1 - kr - kb;
    const bool normalized = semi_planar(c);
    const double step = c.shape == Shape::ayuv ? 1 : 4;
    const double ys = normalized ? 1 : 219 * step;
    const double cs = normalized ? 1 : 224 * step;
    return {
        {{float(kr * ys), float(kg * ys), float(kb * ys), normalized ? 0.f : float(16 * step + .5)},
         {float(-kr * cs / (2 * (1 - kb))), float(-kg * cs / (2 * (1 - kb))),
             float(.5 * cs), normalized ? .5f : float(128 * step + .5)},
         {float(.5 * cs), float(-kg * cs / (2 * (1 - kr))), float(-kb * cs / (2 * (1 - kr))),
             normalized ? .5f : float(128 * step + .5)}},
        {219.f / 255, 16.f / 255}, {224.f / 255, 16.f / 255}
    };
}

static void bind_constant(ID3D11Device *device, ID3D11DeviceContext *ctx,
    bool vs, unsigned slot, const void *data, unsigned bytes)
{
    D3D11_BUFFER_DESC desc = {};
    desc.ByteWidth = bytes;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    const D3D11_SUBRESOURCE_DATA init = {data, 0, 0};
    Com<ID3D11Buffer> buffer;
    check(device->CreateBuffer(&desc, &init, buffer.out()), "CreateBuffer");
    if (vs) ctx->VSSetConstantBuffers(slot, 1, &buffer.p);
    else ctx->PSSetConstantBuffers(slot, 1, &buffer.p);
}

static uint16_t half_input(double v)
{
    // All nonzero fixture inputs are exact normal binary fractions.
    if (!v) return 0;
    int exponent;
    const double f = std::frexp(v, &exponent);
    return uint16_t((exponent + 14) * 1024 + (2 * f - 1) * 1024);
}

static double half_output(uint16_t bits)
{
    const int exponent = (bits >> 10) & 31;
    if (exponent == 31) {
        std::fputs("non-finite FP16 output\n", stderr);
        std::exit(1);
    }
    const double fraction = (bits & 1023) / 1024.0;
    return (bits & 0x8000 ? -1 : 1) *
        (exponent ? std::ldexp(1 + fraction, exponent - 15) : std::ldexp(fraction, -14));
}

static Image make_image(ID3D11Device *device, const Case &c, Com<ID3D11ShaderResourceView> &srv)
{
    const bool fp16 = c.transfer != Transfer::direct;
    Image image{};
    std::array<uint8_t, extent * extent * 4> bgra{};
    std::array<uint16_t, extent * extent * 4> rgba16{};
    for (unsigned y = 0; y < extent; ++y) {
        for (unsigned x = 0; x < extent; ++x) {
            const unsigned i = y * extent + x;
            const unsigned rgb[] = {16 * x + 8 * y, 16 * y + 8 * x, 12 * (x ^ y),
                32 * ((x + y) % 8) + 15};
            for (unsigned k = 0; k < 4; ++k) {
                double value = double(rgb[k]) / (fp16 ? 128 : 255);
                if (fp16 && k == 3) value = 1;
                if (c.transfer == Transfer::pq && k < 3) value *= 4;
                image[i][k] = value;
                if (fp16) rgba16[4 * i + k] = half_input(value);
                else bgra[4 * i + (k < 3 ? 2 - k : k)] = uint8_t(rgb[k]);
            }
        }
    }
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = desc.Height = extent; desc.MipLevels = desc.ArraySize = 1;
    desc.Format = fp16 ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    const D3D11_SUBRESOURCE_DATA data = {
        fp16 ? static_cast<const void *>(rgba16.data()) : bgra.data(),
        extent * (fp16 ? 8u : 4u), 0
    };
    Com<ID3D11Texture2D> texture;
    check(device->CreateTexture2D(&desc, &data, texture.out()), "CreateTexture2D source");
    check(device->CreateShaderResourceView(texture.p, nullptr, srv.out()), "CreateShaderResourceView");
    return image;
}

static Color sample(const Image &image, double u, double v)
{
    const double x = std::clamp(extent * u - .5, 0., extent - 1.);
    const double y = std::clamp(extent * v - .5, 0., extent - 1.);
    const unsigned i = unsigned(x), j = unsigned(y);
    const unsigned r = std::min(i + 1, extent - 1), b = std::min(j + 1, extent - 1);
    const double fx = x - i, fy = y - j;
    Color out{};
    for (unsigned k = 0; k < 4; ++k)
        out[k] = (1 - fy) * ((1 - fx) * image[j * extent + i][k] + fx * image[j * extent + r][k]) +
                 fy * ((1 - fx) * image[b * extent + i][k] + fx * image[b * extent + r][k]);
    return out;
}

static Color chroma_source(const Case &c, const Image &image, double u, double v, double step)
{
    if (c.shape == Shape::uv) {
        Color out = sample(image, u, v);
        const Color left = sample(image, u - step, v);
        for (unsigned k = 0; k < 3; ++k) out[k] = (out[k] + left[k]) / 2;
        return out;
    }
    if (c.shape != Shape::scaled_uv) return sample(image, u, v);
    Color out{};
    for (double dy : {-.5, .5}) {
        for (double dx : {-1.5, -.5, .5}) {
            const Color tap = sample(image, u + step * dx, v + step * dy);
            for (unsigned k = 0; k < 3; ++k) out[k] += tap[k] * (dx == -.5 ? .25 : .125);
        }
    }
    return out;
}

static Color transfer(Color rgb, Transfer curve)
{
    if (curve != Transfer::pq) {
        for (unsigned k = 0; k < 3; ++k) {
            const double x = std::clamp(rgb[k], 0., 1.);
            rgb[k] = curve == Transfer::direct ? x : x < .0031308 ? 12.92 * x :
                1.13005 * std::sqrt(x - .00228) - .13448 * x + .005719;
        }
        return rgb;
    }
    constexpr double gamut[3][3] = {
        {.627402, .329292, .043306},
        {.069095, .919544, .011360},
        {.016394, .088028, .895578}
    };
    Color out{};
    for (unsigned k = 0; k < 3; ++k) {
        const double nits = 80 * (gamut[k][0] * rgb[0] + gamut[k][1] * rgb[1] + gamut[k][2] * rgb[2]);
        const double l = std::pow(std::clamp(nits / 10000, 0., 1.), 2610. / 16384);
        out[k] = std::pow((3424. / 4096 + 2413. / 128 * l) / (1 + 2392. / 128 * l), 2523. / 32);
    }
    return out;
}

static Color reference(const Case &c, const Image &image, unsigned x, unsigned y, unsigned size)
{
    const unsigned plane = y / size;
    const double u = (x + .5) / size, v = (y % size + .5) / size;
    Color rgb = chroma_source(c, image, u, v, 1. / (2 * size));
    if (c.shape == Shape::cursor) {
        const double a = rgb[3];
        for (unsigned k = 0; k < 3; ++k) {
            const double source = rgb[k] * c.white;
            const double dest = background[k];
            rgb[k] = c.blend == Blend::alpha ? source * a + dest * (1 - a) :
                source * (1 - dest) + dest * (1 - source);
            if (c.format == DXGI_FORMAT_R8G8B8A8_UNORM) rgb[k] = std::round(rgb[k] * 255);
        }
        rgb[3] = 0;
        return rgb;
    }
    rgb = transfer(rgb, c.transfer);
    const auto [kr, kb] = coefficients(c);
    const double luma = kr * rgb[0] + (1 - kr - kb) * rgb[1] + kb * rgb[2];
    const Color codes = {16 + 219 * luma,
        128 + 112 * (rgb[2] - luma) / (1 - kb),
        128 + 112 * (rgb[0] - luma) / (1 - kr), 0};
    Color quantized{};
    for (unsigned k = 0; k < 3; ++k) {
        if (p010(c)) quantized[k] = unsigned(std::lround(65535 * codes[k] / 255)) >> 6;
        else quantized[k] = std::round(codes[k] * (semi_planar(c) || c.shape == Shape::ayuv ? 1 : 4));
    }
    switch (c.shape) {
    case Shape::uv: case Shape::scaled_uv: return {quantized[1], quantized[2]};
    case Shape::ayuv: return {quantized[2], quantized[1], quantized[0], 0};
    case Shape::y410: return {quantized[1], quantized[0], quantized[2], 0};
    case Shape::planar: return {quantized[plane]};
    default: return {quantized[0]};
    }
}

static Color unpack(DXGI_FORMAT format, const uint8_t *row, unsigned x)
{
    switch (format) {
    case DXGI_FORMAT_R8_UNORM: return {double(row[x])};
    case DXGI_FORMAT_R8G8_UNORM: return {double(row[2 * x]), double(row[2 * x + 1])};
    case DXGI_FORMAT_R8G8B8A8_UINT: case DXGI_FORMAT_R8G8B8A8_UNORM:
        return {double(row[4 * x]), double(row[4 * x + 1]), double(row[4 * x + 2]), double(row[4 * x + 3])};
    default: break;
    }
    const auto *words = reinterpret_cast<const uint16_t *>(row);
    switch (format) {
    case DXGI_FORMAT_R16_UNORM: case DXGI_FORMAT_R16_UINT: return {double(words[x] >> 6)};
    case DXGI_FORMAT_R16G16_UNORM: return {double(words[2 * x] >> 6), double(words[2 * x + 1] >> 6)};
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
        return {half_output(words[4 * x]), half_output(words[4 * x + 1]),
            half_output(words[4 * x + 2]), half_output(words[4 * x + 3])};
    case DXGI_FORMAT_R10G10B10A2_UINT: {
        const uint32_t bits = words[2 * x] | uint32_t(words[2 * x + 1]) << 16;
        return {double(bits & 1023), double((bits >> 10) & 1023), double((bits >> 20) & 1023),
            double(bits >> 30)};
    }
    default: std::abort();
    }
}

static bool render(ID3D11Device *device, ID3D11DeviceContext *ctx, const Case &c, bool control)
{
    Com<ID3DBlob> vs_code, ps_code;
    compile(c.vs, true, vs_code);
    compile(c.ps, false, ps_code);
    Com<ID3D11VertexShader> vs;
    Com<ID3D11PixelShader> ps;
    check(device->CreateVertexShader(vs_code->GetBufferPointer(), vs_code->GetBufferSize(),
        nullptr, vs.out()), "CreateVertexShader");
    check(device->CreatePixelShader(ps_code->GetBufferPointer(), ps_code->GetBufferSize(),
        nullptr, ps.out()), "CreatePixelShader");

    const bool planar = c.shape == Shape::planar;
    const bool uv = c.shape == Shape::uv || c.shape == Shape::scaled_uv;
    const unsigned size = c.shape == Shape::scaled_uv ? extent / 4 : uv ? extent / 2 : extent;
    const unsigned planes = planar ? 3 : 1;
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = size; desc.Height = size * planes; desc.MipLevels = desc.ArraySize = 1;
    desc.Format = c.format;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    Com<ID3D11Texture2D> dst, staging;
    Com<ID3D11RenderTargetView> rtv;
    check(device->CreateTexture2D(&desc, nullptr, dst.out()), "CreateTexture2D target");
    check(device->CreateRenderTargetView(dst.p, nullptr, rtv.out()), "CreateRenderTargetView");
    desc.BindFlags = 0; desc.Usage = D3D11_USAGE_STAGING; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(device->CreateTexture2D(&desc, nullptr, staging.out()), "CreateTexture2D staging");
    Com<ID3D11ShaderResourceView> srv;
    const Image image = make_image(device, c, srv);
    const uint32_t zero[4] = {};
    const float offset[4] = {1.f / (size * (uv ? 2 : 1)), 1.f / (size * (uv ? 2 : 1)), 0, 0};
    const float white[4] = {c.white, 0, 0, 0};
    const Matrix matrix = (control && !planar) ? Matrix{} : constants_for(c);
    bind_constant(device, ctx, true, 0, offset, sizeof(offset));
    bind_constant(device, ctx, true, 1, zero, sizeof(zero));
    bind_constant(device, ctx, true, 2, zero, sizeof(zero));
    bind_constant(device, ctx, true, 3, &matrix, sizeof(matrix));
    bind_constant(device, ctx, false, 0, &matrix, sizeof(matrix));
    bind_constant(device, ctx, false, 1, white, sizeof(white));
    ctx->PSSetShaderResources(0, 1, &srv.p);
    ctx->VSSetShader(vs.p, nullptr, 0);
    ctx->PSSetShader(ps.p, nullptr, 0);
    ctx->OMSetRenderTargets(1, &rtv.p, nullptr);
    const float clear[4] = {};
    ctx->ClearRenderTargetView(rtv.p, c.shape == Shape::cursor ? background : clear);
    Com<ID3D11BlendState> blend;
    if (!control && c.blend != Blend::none) {
        D3D11_BLEND_DESC blend_desc = {};
        auto &target = blend_desc.RenderTarget[0];
        target.BlendEnable = TRUE;
        target.SrcBlend = c.blend == Blend::alpha ? D3D11_BLEND_SRC_ALPHA : D3D11_BLEND_INV_DEST_COLOR;
        target.DestBlend = c.blend == Blend::alpha ? D3D11_BLEND_INV_SRC_ALPHA : D3D11_BLEND_INV_SRC_COLOR;
        target.BlendOp = target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        target.SrcBlendAlpha = target.DestBlendAlpha = D3D11_BLEND_ZERO;
        target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        check(device->CreateBlendState(&blend_desc, blend.out()), "CreateBlendState");
    }
    ctx->OMSetBlendState(blend.p, nullptr, UINT_MAX);
    D3D11_VIEWPORT viewports[3] = {};
    for (unsigned i = 0; i < planes; ++i)
        viewports[i] = {0, float(i * size), float(size), float(size), 0, 1};
    ctx->RSSetViewports(control && planar ? 1 : planes, viewports);
    ctx->Draw(control && planar ? 3 : 3 * planes, 0);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    ctx->CopyResource(staging.p, dst.p);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    check(ctx->Map(staging.p, 0, D3D11_MAP_READ, 0, &mapped), "Map output");
    double worst = 0;
    unsigned mismatches = 0;
    const unsigned channels = uv ? 2 : c.shape == Shape::y || planar ? 1 : 4;
    const double tolerance = c.format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 1. / 255 : 1;
    for (unsigned y = 0; y < size * planes; ++y) {
        const auto *row = static_cast<const uint8_t *>(mapped.pData) + y * mapped.RowPitch;
        for (unsigned x = 0; x < size; ++x) {
            const Color expected = reference(c, image, x, y, size);
            const Color actual = unpack(c.format, row, x);
            for (unsigned k = 0; k < channels; ++k) {
                const double error = std::abs(actual[k] - expected[k]);
                worst = std::max(worst, error);
                if (error <= tolerance) continue;
                if (!control && !mismatches)
                    std::fprintf(stderr, "%s (%u,%u) component %u got %.8g expected %.8g\n",
                        c.name, x, y, k, actual[k], expected[k]);
                ++mismatches;
            }
        }
    }
    ctx->Unmap(staging.p, 0);
    const bool ok = control ? mismatches != 0 : mismatches == 0;
    std::printf("%s\t%ls\t%ls\t%s\t%u\t%.8g\t%u\n", c.name, c.vs, c.ps,
        ok ? (control ? "REJECTED" : "PASS") : "FAIL",
        size * size * planes * channels, worst, mismatches);
    std::fflush(stdout);
    return ok;
}

int main(int argc, char **argv)
{
    const bool control = argc == 2 && !std::strcmp(argv[1], "--negative-control");
    if (argc != 1 && !control) return 2;
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> ctx;
    const D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        &fl, 1, D3D11_SDK_VERSION, device.out(), nullptr, ctx.out()), "D3D11CreateDevice");
    D3D11_RASTERIZER_DESC raster = {};
    raster.FillMode = D3D11_FILL_SOLID; raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    Com<ID3D11RasterizerState> raster_state;
    check(device->CreateRasterizerState(&raster, raster_state.out()), "CreateRasterizerState");
    ctx->RSSetState(raster_state.p);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    D3D11_SAMPLER_DESC samp = {};
    samp.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    samp.AddressU = samp.AddressV = samp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.ComparisonFunc = D3D11_COMPARISON_NEVER;
    samp.MaxLOD = D3D11_FLOAT32_MAX;
    Com<ID3D11SamplerState> sampler;
    check(device->CreateSamplerState(&samp, sampler.out()), "CreateSamplerState");
    ctx->PSSetSamplers(0, 1, &sampler.p);
    unsigned passed = 0;
    for (const Case &c : cases) passed += render(device.p, ctx.p, c, control);
    std::printf("%u/%zu %s\n", passed, std::size(cases),
        control ? "negative controls rejected" : "pixel cases passed");
    return passed != std::size(cases);
}
