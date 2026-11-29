// SPDX-License-Identifier: MIT
// Fragment textures and samplers on the graphics path: linear sampled images,
// combined and separate descriptors, immutable samplers, filters, address
// modes, uploads and push descriptors. Every check compares all pixels of a
// 64x48 RGBA8 target with a reference computed here from the texels, following
// the Vulkan sampling rules (level of detail, magnification or minification,
// nearest or linear filtering, address modes, border colors, format swizzles).
//
// The target holds a 4x2 grid of 12x20 rectangles, six vertices each. Each
// vertex carries its position and a texture coordinate; a tile's coordinate
// range is chosen so that no pixel centre falls on a texel boundary and that
// linear filter weights are multiples of 1/8. Nearest results must be exact;
// linear results may differ by one step.
//
//   test_vulkan_sampled_native.exe <vulkan-1.dll> [<icd.dll>]
//       [--require-graphics] [--only=<group>] [--control-wrong-expectation]
//     goes through a Khronos loader (direct driver loading with an ICD path).
//     Reads sampled-uv-vertex.spv, sampled-combined.spv, sampled-separate.spv,
//     sampled-tint.spv, sampled-sixteen.spv, sampled-texel.spv,
//     sampled-texel-mixed.spv and sampled-texel-{float,uint,sint}.spv
//     (assembled from tests/spirv/) from the current directory.
//   test_vulkan_sampled_native_fixture.exe [--only=<group>]
//     (-DOSVGPU_SAMPLED_FIXTURE) links the ICD with a fake WDDM backend and the
//     real shader compiler. The fake GPU samples the textures the draw packet
//     binds with the same reference rules, so the offline run checks which
//     memory, pitch, format, coordinates and sampler state each draw binds, not
//     the texture hardware or the header encoding.
//
// --control-wrong-expectation changes one expected pixel by more than any
// tolerance, so the run must fail at its first image.
//
// The limits group runs first. It checks through the public queries that every
// limit, format feature and extension the other groups use is reported, that
// pipeline layouts at the sampler and sampled image limits are accepted, and
// that one draw can use all sixteen of each per stage. The fixture build also
// checks that the ICD refuses one more than a limit.
//
// The texel groups read uniform texel buffers through buffer views: each pixel
// fetches its own texel, and every pixel is compared with the texel decoded
// here from the buffer's bytes. texel-families covers all 38 formats Vulkan 1.0
// requires; results must be exact except where the shown value does not fall on
// an 8-bit step (signed normalized, small and large floats, 10-bit normalized),
// which may differ by one.
//
// Groups: limits, gating, nearest, linear, address, filters, separate, immutable,
// update, upload, tint, push, push-immutable, texel-formats, texel-families,
// texel-views, texel-update, texel-transfer, texel-mixed, texel-lifetime.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#ifdef OSVGPU_SAMPLED_FIXTURE
#include <osvgpu/mip_layout.h>
#define WIN32_NO_STATUS
#include <windows.h>
#include <dxgi1_2.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
#include "../src/um/osvgpu_vulkan_wddm.hpp"
#include "../include/osvgpu/compiler.h"
#else
#include <windows.h>
#endif
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <string>
#include <vector>

#define CHECK(expression) do { \
    if (!(expression)) { \
        std::printf("FAIL line %d: %s\n", __LINE__, #expression); \
        std::fflush(stdout); \
        std::exit(1); \
    } \
} while (0)
#define OK(call) do { \
    const VkResult check_result = (call); \
    if (check_result != VK_SUCCESS) { \
        std::printf("FAIL line %d: %s returned %d\n", __LINE__, #call, int(check_result)); \
        std::fflush(stdout); \
        std::exit(1); \
    } \
} while (0)

// ---------------------------------------------------------------------------
// The reference sampler.

enum Wrap { WRAP_REPEAT, WRAP_MIRROR, WRAP_EDGE, WRAP_BORDER };
enum Border { BORDER_TRANSPARENT_BLACK, BORDER_OPAQUE_BLACK, BORDER_OPAQUE_WHITE };
enum Format {
    RGBA8 = VK_FORMAT_R8G8B8A8_UNORM, BGRA8 = VK_FORMAT_B8G8R8A8_UNORM, R8 = VK_FORMAT_R8_UNORM,
    BGRA4444 = VK_FORMAT_B4G4R4A4_UNORM_PACK16, RGB565 = VK_FORMAT_R5G6B5_UNORM_PACK16,
    ARGB1555 = VK_FORMAT_A1R5G5B5_UNORM_PACK16, R8S = VK_FORMAT_R8_SNORM,
    RG8 = VK_FORMAT_R8G8_UNORM, RG8S = VK_FORMAT_R8G8_SNORM, RGBA8S = VK_FORMAT_R8G8B8A8_SNORM,
    RGBA8SRGB = VK_FORMAT_R8G8B8A8_SRGB, BGRA8SRGB = VK_FORMAT_B8G8R8A8_SRGB,
    ABGR8 = VK_FORMAT_A8B8G8R8_UNORM_PACK32, ABGR8S = VK_FORMAT_A8B8G8R8_SNORM_PACK32,
    ABGR8SRGB = VK_FORMAT_A8B8G8R8_SRGB_PACK32, RGB10A2 = VK_FORMAT_A2B10G10R10_UNORM_PACK32,
    R8_UINT = VK_FORMAT_R8_UINT,
    R8_SINT = VK_FORMAT_R8_SINT,
    R8G8_UINT = VK_FORMAT_R8G8_UINT,
    R8G8_SINT = VK_FORMAT_R8G8_SINT,
    R8G8B8A8_UINT = VK_FORMAT_R8G8B8A8_UINT,
    R8G8B8A8_SINT = VK_FORMAT_R8G8B8A8_SINT,
    A8B8G8R8_UINT_PACK32 = VK_FORMAT_A8B8G8R8_UINT_PACK32,
    A8B8G8R8_SINT_PACK32 = VK_FORMAT_A8B8G8R8_SINT_PACK32,
    A2B10G10R10_UINT_PACK32 = VK_FORMAT_A2B10G10R10_UINT_PACK32,
    R16_UINT = VK_FORMAT_R16_UINT,
    R16_SINT = VK_FORMAT_R16_SINT,
    R16G16_UINT = VK_FORMAT_R16G16_UINT,
    R16G16_SINT = VK_FORMAT_R16G16_SINT,
    R16G16B16A16_UINT = VK_FORMAT_R16G16B16A16_UINT,
    R16G16B16A16_SINT = VK_FORMAT_R16G16B16A16_SINT,
    R32_UINT = VK_FORMAT_R32_UINT,
    R32_SINT = VK_FORMAT_R32_SINT,
    R32G32_UINT = VK_FORMAT_R32G32_UINT,
    R32G32_SINT = VK_FORMAT_R32G32_SINT,
    R32G32B32A32_UINT = VK_FORMAT_R32G32B32A32_UINT,
    R32G32B32A32_SINT = VK_FORMAT_R32G32B32A32_SINT,
    RGB11F = VK_FORMAT_B10G11R11_UFLOAT_PACK32,
    RGB9E5 = VK_FORMAT_E5B9G9R9_UFLOAT_PACK32,
    R16F = VK_FORMAT_R16_SFLOAT,
    R16G16F = VK_FORMAT_R16G16_SFLOAT,
    R16G16B16A16F = VK_FORMAT_R16G16B16A16_SFLOAT,
    R32F = VK_FORMAT_R32_SFLOAT,
    R32G32F = VK_FORMAT_R32G32_SFLOAT,
    R32G32B32A32F = VK_FORMAT_R32G32B32A32_SFLOAT,
};
struct TexelModel {
    unsigned bits[4], shift[4], bytes;
    bool snorm, srgb;
    unsigned float_components = 0;
    bool integer = false, signed_integer = false;
};
static TexelModel texel_model(Format format)
{
    switch (format) {
    case R8_UINT: return {{8,0,0,0}, {0,0,0,0}, 1, false, false, 0, true, false};
    case R8_SINT: return {{8,0,0,0}, {0,0,0,0}, 1, false, false, 0, true, true};
    case R8G8_UINT: return {{8,8,0,0}, {0,8,0,0}, 2, false, false, 0, true, false};
    case R8G8_SINT: return {{8,8,0,0}, {0,8,0,0}, 2, false, false, 0, true, true};
    case R8G8B8A8_UINT: return {{8,8,8,8}, {0,8,16,24}, 4, false, false, 0, true, false};
    case R8G8B8A8_SINT: return {{8,8,8,8}, {0,8,16,24}, 4, false, false, 0, true, true};
    case A8B8G8R8_UINT_PACK32: return {{8,8,8,8}, {0,8,16,24}, 4, false, false, 0, true, false};
    case A8B8G8R8_SINT_PACK32: return {{8,8,8,8}, {0,8,16,24}, 4, false, false, 0, true, true};
    case A2B10G10R10_UINT_PACK32: return {{10,10,10,2}, {0,10,20,30}, 4, false, false, 0, true, false};
    case R16_UINT: return {{16,0,0,0}, {0,0,0,0}, 2, false, false, 0, true, false};
    case R16_SINT: return {{16,0,0,0}, {0,0,0,0}, 2, false, false, 0, true, true};
    case R16G16_UINT: return {{16,16,0,0}, {0,16,0,0}, 4, false, false, 0, true, false};
    case R16G16_SINT: return {{16,16,0,0}, {0,16,0,0}, 4, false, false, 0, true, true};
    case R16G16B16A16_UINT: return {{16,16,16,16}, {0,16,32,48}, 8, false, false, 0, true, false};
    case R16G16B16A16_SINT: return {{16,16,16,16}, {0,16,32,48}, 8, false, false, 0, true, true};
    case R32_UINT: return {{32,0,0,0}, {0,0,0,0}, 4, false, false, 0, true, false};
    case R32_SINT: return {{32,0,0,0}, {0,0,0,0}, 4, false, false, 0, true, true};
    case R32G32_UINT: return {{32,32,0,0}, {0,32,0,0}, 8, false, false, 0, true, false};
    case R32G32_SINT: return {{32,32,0,0}, {0,32,0,0}, 8, false, false, 0, true, true};
    case R32G32B32A32_UINT: return {{32,32,32,32}, {0,32,64,96}, 16, false, false, 0, true, false};
    case R32G32B32A32_SINT: return {{32,32,32,32}, {0,32,64,96}, 16, false, false, 0, true, true};
    case RGB11F: return {{11,11,10,0}, {0,11,22,0}, 4, false, false};
    case RGB9E5: return {{9,9,9,0}, {0,9,18,0}, 4, false, false};
    case R16F: return {{}, {}, 2, false, false, 1};
    case R16G16F: return {{}, {}, 4, false, false, 2};
    case R16G16B16A16F: return {{}, {}, 8, false, false, 4};
    case R32F: return {{}, {}, 4, false, false, 1};
    case R32G32F: return {{}, {}, 8, false, false, 2};
    case R32G32B32A32F: return {{}, {}, 16, false, false, 4};
    case BGRA4444: return {{4,4,4,4}, {4,8,12,0}, 2, false, false};
    case RGB565: return {{5,6,5,0}, {11,5,0,0}, 2, false, false};
    case ARGB1555: return {{5,5,5,1}, {10,5,0,15}, 2, false, false};
    case RGB10A2: return {{10,10,10,2}, {0,10,20,30}, 4, false, false};
    case R8: case R8S: return {{8,0,0,0}, {0,0,0,0}, 1, format == R8S, false};
    case RG8: case RG8S: return {{8,8,0,0}, {0,8,0,0}, 2, format == RG8S, false};
    case BGRA8: case BGRA8SRGB: return {{8,8,8,8}, {16,8,0,24}, 4, false, format == BGRA8SRGB};
    default: return {{8,8,8,8}, {0,8,16,24}, 4, format == RGBA8S || format == ABGR8S,
        format == RGBA8SRGB || format == ABGR8SRGB};
    }
}
static uint32_t texel_bytes(Format format) { return texel_model(format).bytes; }

struct SamplerModel {
    bool min_linear, mag_linear;
    Wrap u, v;
    Border border;
    float min_lod, max_lod, bias;
};

struct TexelSource {
    const uint8_t *bytes;
    size_t pitch;
    uint32_t width, height;
    Format format;
};

static void texel(const TexelSource &source, const SamplerModel &sampler, long x, long y,
    float (&out)[4], bool replicate_rgb565 = false)
{
    const long size[2] = {static_cast<long>(source.width), static_cast<long>(source.height)};
    long at[2] = {x, y};
    const Wrap wrap[2] = {sampler.u, sampler.v};
    for (int axis = 0; axis < 2; ++axis) {
        const long n = size[axis];
        long &i = at[axis];
        switch (wrap[axis]) {
        case WRAP_REPEAT: i = ((i % n) + n) % n; break;
        case WRAP_MIRROR: {
            long m = ((i % (2 * n)) + 2 * n) % (2 * n);
            m -= n;
            i = (n - 1) - (m >= 0 ? m : -(1 + m));
            break;
        }
        case WRAP_EDGE: i = i < 0 ? 0 : i >= n ? n - 1 : i; break;
        case WRAP_BORDER:
            if (i < 0 || i >= n) {
                const float c = sampler.border == BORDER_OPAQUE_WHITE ? 1.0f : 0.0f;
                out[0] = out[1] = out[2] = c;
                out[3] = sampler.border == BORDER_TRANSPARENT_BLACK ? 0.0f : 1.0f;
                return;
            }
            break;
        }
    }
    const auto model = texel_model(source.format);
    const uint8_t *p = source.bytes + static_cast<size_t>(at[1]) * source.pitch +
        static_cast<size_t>(at[0]) * model.bytes;
    if (model.integer) {
        for (unsigned ch = 0; ch < 4; ++ch) {
            const unsigned bits = model.bits[ch];
            uint32_t value = ch == 3 ? 1u : 0u;
            if (bits) {
                const unsigned shift = model.shift[ch] % 8;
                const unsigned bytes = (shift + bits + 7) / 8;
                value = 0;
                std::memcpy(&value, p + model.shift[ch] / 8, bytes);
                const uint32_t mask = UINT32_MAX >> (32 - bits);
                value = (value >> shift) & mask;
                if (model.signed_integer && (value >> (bits - 1)))
                    value |= ~mask;
            }
            value ^= value >> 16;
            value ^= value >> 8;
            out[ch] = (value & 255) / 255.0f;
        }
        return;
    }
    if (model.float_components) {
        const unsigned component_bytes = model.bytes / model.float_components;
        for (unsigned ch = 0; ch < 4; ++ch) {
            if (ch >= model.float_components) {
                out[ch] = ch == 3 ? 1.0f : 0.0f;
            } else if (component_bytes == 2) {
                uint16_t word;
                std::memcpy(&word, p + 2 * ch, sizeof(word));
                // The generated inputs are positive normal binary16 values.
                out[ch] = std::ldexp(1.0f + (word & 1023) / 1024.0f,
                    static_cast<int>(word >> 10) - 15);
            } else {
                std::memcpy(&out[ch], p + 4 * ch, sizeof(float));
            }
        }
        return;
    }
    uint32_t word = 0;
    std::memcpy(&word, p, model.bytes);
    for (unsigned ch = 0; ch < 4; ++ch) {
        if (!model.bits[ch]) {
            out[ch] = ch == 3 ? 1.0f : 0.0f;
            continue;
        }
        const unsigned mask = (1u << model.bits[ch]) - 1;
        const unsigned value = (word >> model.shift[ch]) & mask;
        float decoded = static_cast<float>(value) / mask;
        if (source.format == RGB9E5) {
            decoded = std::ldexp(static_cast<float>(value), static_cast<int>(word >> 27) - 24);
        } else if (source.format == RGB11F) {
            const unsigned fraction_bits = model.bits[ch] - 5;
            const unsigned leading = 1u << fraction_bits;
            const unsigned fraction = value & (leading - 1);
            const int exponent = value >> fraction_bits;
            if (exponent == 31)
                decoded = fraction ? std::numeric_limits<float>::quiet_NaN() :
                    std::numeric_limits<float>::infinity();
            else
                decoded = std::ldexp(static_cast<float>(fraction + (exponent ? leading : 0)),
                    (exponent ? exponent - 15 : -14) - static_cast<int>(fraction_bits));
        }
        if (replicate_rgb565 && source.format == RGB565) {
            const unsigned bits = model.bits[ch];
            decoded = static_cast<float>((value << (8 - bits)) | (value >> (2 * bits - 8))) /
                255.0f;
        }
        if (model.snorm) {
            const int signed_value = value > 127 ? int(value) - 256 : int(value);
            decoded = std::max(-1.0f, signed_value / 127.0f);
        }
        if (model.srgb && ch < 3)
            decoded = decoded <= 0.04045f ? decoded / 12.92f :
                std::pow((decoded + 0.055f) / 1.055f, 2.4f);
        out[ch] = decoded;
    }
}

// One sample at normalized (s, t). rho is the texel step per pixel.
static void sample(const TexelSource &source, const SamplerModel &sampler, float s, float t,
    float rho, float (&out)[4])
{
    float lod = std::log2(rho) + sampler.bias;
    lod = std::fmin(std::fmax(lod, sampler.min_lod), sampler.max_lod);
    const bool linear = lod <= 0.0f ? sampler.mag_linear : sampler.min_linear;
    const float u = s * static_cast<float>(source.width);
    const float v = t * static_cast<float>(source.height);
    if (!linear) {
        texel(source, sampler, static_cast<long>(std::floor(u)),
            static_cast<long>(std::floor(v)), out, true);
        return;
    }
    const float a = u - 0.5f, b = v - 0.5f;
    const long x = static_cast<long>(std::floor(a)), y = static_cast<long>(std::floor(b));
    const float fx = a - static_cast<float>(x), fy = b - static_cast<float>(y);
    float c[4][4];
    texel(source, sampler, x, y, c[0]);
    texel(source, sampler, x + 1, y, c[1]);
    texel(source, sampler, x, y + 1, c[2]);
    texel(source, sampler, x + 1, y + 1, c[3]);
    for (int i = 0; i < 4; ++i)
        out[i] = (c[0][i] * (1 - fx) + c[1][i] * fx) * (1 - fy) +
            (c[2][i] * (1 - fx) + c[3][i] * fx) * fy;
}

static uint8_t unorm8(float value)
{
    return static_cast<uint8_t>(std::fmin(std::fmax(value, 0.0f), 1.0f) * 255.0f + 0.5f);
}

// The uniform texel buffer formats Vulkan 1.0 requires. Channels are packed
// from the lowest bit in the order listed; BGRA8 stores blue first.
enum TexelKind { UNORM, SNORM, UINTEGER, SINTEGER, SFLOAT, UFLOAT };
struct TexelFormat {
    VkFormat format;
    const char *name;
    TexelKind kind;
    uint8_t channels, bits[4];
};
#define F(name, kind, n, r, g, b, a) {VK_FORMAT_##name, #name, kind, n, {r, g, b, a}}
static const TexelFormat texel_formats[] = {
    F(R8_UNORM, UNORM, 1, 8, 0, 0, 0), F(R8_SNORM, SNORM, 1, 8, 0, 0, 0),
    F(R8_UINT, UINTEGER, 1, 8, 0, 0, 0), F(R8_SINT, SINTEGER, 1, 8, 0, 0, 0),
    F(R8G8_UNORM, UNORM, 2, 8, 8, 0, 0), F(R8G8_SNORM, SNORM, 2, 8, 8, 0, 0),
    F(R8G8_UINT, UINTEGER, 2, 8, 8, 0, 0), F(R8G8_SINT, SINTEGER, 2, 8, 8, 0, 0),
    F(R8G8B8A8_UNORM, UNORM, 4, 8, 8, 8, 8), F(R8G8B8A8_SNORM, SNORM, 4, 8, 8, 8, 8),
    F(R8G8B8A8_UINT, UINTEGER, 4, 8, 8, 8, 8), F(R8G8B8A8_SINT, SINTEGER, 4, 8, 8, 8, 8),
    F(B8G8R8A8_UNORM, UNORM, 4, 8, 8, 8, 8),
    F(A8B8G8R8_UNORM_PACK32, UNORM, 4, 8, 8, 8, 8),
    F(A8B8G8R8_SNORM_PACK32, SNORM, 4, 8, 8, 8, 8),
    F(A8B8G8R8_UINT_PACK32, UINTEGER, 4, 8, 8, 8, 8),
    F(A8B8G8R8_SINT_PACK32, SINTEGER, 4, 8, 8, 8, 8),
    F(A2B10G10R10_UNORM_PACK32, UNORM, 4, 10, 10, 10, 2),
    F(A2B10G10R10_UINT_PACK32, UINTEGER, 4, 10, 10, 10, 2),
    F(R16_UINT, UINTEGER, 1, 16, 0, 0, 0), F(R16_SINT, SINTEGER, 1, 16, 0, 0, 0),
    F(R16_SFLOAT, SFLOAT, 1, 16, 0, 0, 0),
    F(R16G16_UINT, UINTEGER, 2, 16, 16, 0, 0), F(R16G16_SINT, SINTEGER, 2, 16, 16, 0, 0),
    F(R16G16_SFLOAT, SFLOAT, 2, 16, 16, 0, 0),
    F(R16G16B16A16_UINT, UINTEGER, 4, 16, 16, 16, 16),
    F(R16G16B16A16_SINT, SINTEGER, 4, 16, 16, 16, 16),
    F(R16G16B16A16_SFLOAT, SFLOAT, 4, 16, 16, 16, 16),
    F(R32_UINT, UINTEGER, 1, 32, 0, 0, 0), F(R32_SINT, SINTEGER, 1, 32, 0, 0, 0),
    F(R32_SFLOAT, SFLOAT, 1, 32, 0, 0, 0),
    F(R32G32_UINT, UINTEGER, 2, 32, 32, 0, 0), F(R32G32_SINT, SINTEGER, 2, 32, 32, 0, 0),
    F(R32G32_SFLOAT, SFLOAT, 2, 32, 32, 0, 0),
    F(R32G32B32A32_UINT, UINTEGER, 4, 32, 32, 32, 32),
    F(R32G32B32A32_SINT, SINTEGER, 4, 32, 32, 32, 32),
    F(R32G32B32A32_SFLOAT, SFLOAT, 4, 32, 32, 32, 32),
    F(B10G11R11_UFLOAT_PACK32, UFLOAT, 3, 11, 11, 10, 0)};
#undef F
static_assert(sizeof(texel_formats) / sizeof(texel_formats[0]) == 38, "required formats");

static const TexelFormat &texel_format_of(VkFormat format)
{
    for (const TexelFormat &entry : texel_formats)
        if (entry.format == format) return entry;
    std::printf("FAIL no texel format %d\n", static_cast<int>(format));
    std::exit(1);
}

static uint32_t element_bytes(VkFormat format)
{
    const TexelFormat &f = texel_format_of(format);
    return (f.bits[0] + f.bits[1] + f.bits[2] + f.bits[3]) / 8u;
}

// The bit position of channel c (red 0) within an element.
static uint32_t channel_offset(const TexelFormat &f, int c)
{
    if (f.format == VK_FORMAT_B8G8R8A8_UNORM && c != 1 && c != 3) c = 2 - c;
    uint32_t at = 0;
    for (int i = 0; i < c; ++i) at += f.bits[i];
    return at;
}

static uint32_t read_bits(const uint8_t *p, uint32_t at, uint32_t bits)
{
    uint32_t out = 0;
    for (uint32_t i = 0; i < bits; ++i)
        out |= static_cast<uint32_t>(p[(at + i) / 8] >> ((at + i) % 8) & 1u) << i;
    return out;
}

static void write_bits(uint8_t *p, uint32_t at, uint32_t bits, uint32_t value)
{
    for (uint32_t i = 0; i < bits; ++i) {
        const uint8_t mask = static_cast<uint8_t>(1u << ((at + i) % 8));
        p[(at + i) / 8] = static_cast<uint8_t>(value >> i & 1u ?
            p[(at + i) / 8] | mask : p[(at + i) / 8] & ~mask);
    }
}

// Small floats with a five-bit exponent: sign optional, `mantissa` bits.
static float small_float(uint32_t raw, uint32_t mantissa, bool has_sign)
{
    const bool negative = has_sign && raw >> (mantissa + 5) & 1u;
    const uint32_t exponent = raw >> mantissa & 31u, fraction = raw & ((1u << mantissa) - 1);
    const float scaled = static_cast<float>(fraction) / static_cast<float>(1u << mantissa);
    const float value = exponent ? std::ldexp(1.0f + scaled, static_cast<int>(exponent) - 15)
        : std::ldexp(scaled, -14);
    return negative ? -value : value;
}

// One texel of a uniform texel buffer as the shader reads it: integers already
// converted to float, absent channels (0, 0, 0, 1).
static void buffer_texel(VkFormat format, const uint8_t *p, float (&out)[4])
{
    const TexelFormat &f = texel_format_of(format);
    out[0] = out[1] = out[2] = 0.0f;
    out[3] = 1.0f;
    for (int c = 0; c < f.channels; ++c) {
        const uint32_t bits = f.bits[c], raw = read_bits(p, channel_offset(f, c), bits);
        const int64_t wide = bits < 32 && raw >> (bits - 1) & 1u ?
            int64_t{raw} - (int64_t{1} << bits) :
            bits == 32 ? int64_t{static_cast<int32_t>(raw)} : int64_t{raw};
        switch (f.kind) {
        case UNORM:
            out[c] = static_cast<float>(raw) / static_cast<float>((1u << bits) - 1);
            break;
        case SNORM:
            out[c] = std::fmax(static_cast<float>(wide) /
                static_cast<float>((1u << (bits - 1)) - 1), -1.0f);
            break;
        case UINTEGER: out[c] = static_cast<float>(raw); break;
        case SINTEGER: out[c] = static_cast<float>(wide); break;
        case SFLOAT:
            if (bits == 32) std::memcpy(&out[c], &raw, 4);
            else out[c] = small_float(raw, 10, true);
            break;
        case UFLOAT: out[c] = small_float(raw, bits - 5, false); break;
        }
    }
}

static bool optimal_profile;
static bool expanded_profile;
static bool float_profile;
static bool float_off_profile;
static bool integer_profile, integer_off_profile;
static bool packed_float_profile, packed_float_off_profile;

#ifdef OSVGPU_SAMPLED_FIXTURE
extern "C" PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance, const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(VkInstance,
    const osvgpu_vulkan_discovery_backend *);

namespace fixture {
static const LUID luid{0x1234, 0};
static unsigned char command_buffer[4096];
// The miniport gives every context 64 entries.
static D3DDDI_ALLOCATIONLIST allocation_list[64];
struct Allocation { unsigned char *backing; UINT bytes, width, height, pitch, format, flags; };
static std::map<D3DKMT_HANDLE, Allocation> allocations;
static D3DKMT_HANDLE next_allocation = 100;
// How the bound fragment shader combines its textures: 1 one sample, 2 red and
// blue of one image with green and alpha of another through one sampler, 3 one
// sample times a uniform color, 4 the sum of sixteen, 5 a texel buffer fetch at
// base + x + 12 y, 6 red and green of the fetch at x + 12 y with blue and alpha
// of a sample; 7, 8, 9 a fetch of float, unsigned or signed texels shown as
// (value + bias) * scale.
static int shader_mode = 1;

static NTSTATUS APIENTRY open_adapter(const D3DKMT_OPENADAPTERFROMLUID *args)
{
    const_cast<D3DKMT_OPENADAPTERFROMLUID *>(args)->hAdapter = 11;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY query_adapter(const D3DKMT_QUERYADAPTERINFO *args)
{
    auto *info = static_cast<osvgpu_umd_adapter_info *>(args->pPrivateDriverData);
    *info = {};
    info->magic = OSVGPU_UMD_ADAPTER_INFO_MAGIC;
    info->version = OSVGPU_UMD_ADAPTER_INFO_VERSION;
    info->size = sizeof(*info);
    info->device_id = 0x26b1;
    info->features = OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY |
        OSVGPU_UMD_FEATURE_SPIRV_SUBMIT | OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS;
    info->reserved = OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128 |
        OSVGPU_UMD_FEATURE2_SPIRV_INDEXED | OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED |
        OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK |
        OSVGPU_UMD_FEATURE2_SPIRV_GRAPHICS_UNIFORM |
        OSVGPU_UMD_FEATURE2_SPIRV_RASTER_STATE |
        OSVGPU_UMD_FEATURE2_SPIRV_OUTPUT_STATE | OSVGPU_UMD_FEATURE2_SPIRV_SAMPLED;
    if (optimal_profile)
        info->reserved |= OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_COPY |
            OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_FORMATS |
            OSVGPU_UMD_FEATURE2_SPIRV_OPTIMAL_SAMPLED;
    if (expanded_profile) {
        info->features3 |= OSVGPU_UMD_FEATURE3_EXPANDED_SAMPLED;
        info->reserved |= OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_BLIT;
    }
    if (float_profile || integer_profile || integer_off_profile || packed_float_profile || packed_float_off_profile)
        info->features3 |= OSVGPU_UMD_FEATURE3_FLOAT_SAMPLED;
    if (integer_profile || packed_float_profile || packed_float_off_profile)
        info->features3 |= OSVGPU_UMD_FEATURE3_INTEGER_SAMPLED;
    if (packed_float_profile)
        info->features3 |= OSVGPU_UMD_FEATURE3_PACKED_FLOAT_SAMPLED;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY create_device(D3DKMT_CREATEDEVICE *args)
{
    args->hDevice = 22;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY create_context(D3DKMT_CREATECONTEXT *args)
{
    args->hContext = 33;
    args->pCommandBuffer = command_buffer;
    args->CommandBufferSize = sizeof(command_buffer);
    args->pAllocationList = allocation_list;
    args->AllocationListSize = 64;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY create_allocation(D3DKMT_CREATEALLOCATION *args)
{
    auto &info = args->pAllocationInfo[0];
    auto *desc = static_cast<osvgpu_umd_resource_desc *>(
        const_cast<void *>(info.pPrivateDriverData));
    info.hAllocation = next_allocation++;
    desc->gpu_virtual_address = 0x100000000ull + (uint64_t{info.hAllocation} << 24);
    allocations[info.hAllocation] = {static_cast<unsigned char *>(
        const_cast<void *>(info.pSystemMem)), desc->allocation_bytes,
        desc->width, desc->height, desc->pitch, desc->format, desc->flags};
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY destroy_allocation(const D3DKMT_DESTROYALLOCATION2 *args)
{
    allocations.erase(args->phAllocationList[0]);
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY destroy_context(const D3DKMT_DESTROYCONTEXT *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY destroy_device(const D3DKMT_DESTROYDEVICE *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY close_adapter(const D3DKMT_CLOSEADAPTER *) { return STATUS_SUCCESS; }

static float as_float(uint32_t bits)
{
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

struct TexelBuffer {
    const uint8_t *bytes;
    VkFormat format;
    uint32_t elements;
};

struct Textured {
    TexelBuffer texels;
    int32_t texel_base;
    float bias[4], scale[4];
    TexelSource texture[16];
    SamplerModel sampler;
    float tint[4];
};

// Triangle lists over four-float vertices: position x, y and coordinates in z, w.
static bool attachment_work(const osvgpu_wddm_spirv_indexed_pass &work, UINT refs,
    const Textured *textured)
{
    const auto &state = work.pass.draw.state;
    const auto found = allocations.find(allocation_list[0].hAllocation);
    if (found == allocations.end()) return false;
    const Allocation &target = found->second;
    const int left = std::max(state.scissor[0], 0), top = std::max(state.scissor[1], 0);
    const int right = std::min<int>(state.scissor[2], target.width);
    const int bottom = std::min<int>(state.scissor[3], target.height);
    if (!state.vertex_count) {
        if (refs != 1) return false;
        for (int y = top; y < bottom; ++y)
            for (int x = left; x < right; ++x)
                for (int c = 0; c < 4; ++c)
                    target.backing[y * target.pitch + x * 4 + c] =
                        unorm8(as_float(work.pass.rgba[c]));
        return true;
    }
    if (!textured || refs != 4 || state.vertex_count % 3 || work.index.element_bytes)
        return false;
    const Allocation &vertices = allocations.at(allocation_list[3].hAllocation);
    const float sx = as_float(state.scale[0]), sy = as_float(state.scale[1]);
    const float ox = as_float(state.offset[0]), oy = as_float(state.offset[1]);
    for (uint32_t triangle = 0; triangle < state.vertex_count / 3; ++triangle) {
        float position[3][4], px[3], py[3];
        for (int corner = 0; corner < 3; ++corner) {
            const uint64_t vertex = uint64_t{state.first_vertex} + triangle * 3 + corner;
            if ((vertex + 1) * 16 > vertices.bytes) return false;
            std::memcpy(position[corner], vertices.backing + vertex * 16, 16);
            px[corner] = ox + position[corner][0] * sx;
            py[corner] = oy + position[corner][1] * sy;
        }
        const float area = (px[1] - px[0]) * (py[2] - py[0]) - (px[2] - px[0]) * (py[1] - py[0]);
        if (area == 0) continue;
        // Affine coordinate gradients per pixel, for the level of detail.
        const auto gradient = [&](int channel, bool along_x) {
            const float d1 = position[1][channel] - position[0][channel];
            const float d2 = position[2][channel] - position[0][channel];
            return along_x ? (d1 * (py[2] - py[0]) - d2 * (py[1] - py[0])) / area
                : (d2 * (px[1] - px[0]) - d1 * (px[2] - px[0])) / area;
        };
        for (int y = top; y < bottom; ++y) {
            for (int x = left; x < right; ++x) {
                const float cx = x + 0.5f, cy = y + 0.5f;
                float weight[3];
                bool inside = true;
                for (int i = 0; i < 3; ++i) {
                    const int a = (i + 1) % 3, b = (i + 2) % 3;
                    weight[i] = ((px[a] - cx) * (py[b] - cy) - (px[b] - cx) * (py[a] - cy)) / area;
                    inside = inside && weight[i] >= 0;
                }
                if (!inside) continue;
                float st[2]{};
                for (int i = 0; i < 3; ++i) {
                    st[0] += weight[i] * position[i][2];
                    st[1] += weight[i] * position[i][3];
                }
                float color[4]{};
                float fetched[4]{};
                if (shader_mode >= 5) {
                    const int64_t index = (shader_mode != 6 ? textured->texel_base : 0) +
                        static_cast<int64_t>(st[0]) + 12 * static_cast<int64_t>(st[1]);
                    // An index outside the view is invalid without robustness.
                    if (index < 0 || index >= textured->texels.elements) return false;
                    buffer_texel(textured->texels.format, textured->texels.bytes +
                        index * element_bytes(textured->texels.format), fetched);
                }
                const int images = shader_mode == 2 ? 2 : shader_mode == 4 ? 16 :
                    shader_mode == 6 || shader_mode < 5 ? 1 : 0;
                if (shader_mode == 5)
                    for (int c = 0; c < 4; ++c) color[c] = fetched[c];
                if (shader_mode >= 7)
                    for (int c = 0; c < 4; ++c)
                        color[c] = (fetched[c] + textured->bias[c]) * textured->scale[c];
                for (int image = 0; image < images; ++image) {
                    const TexelSource &source = textured->texture[image];
                    // The mixed shader samples at the coordinates scaled to 0..1.
                    const float scale[2] = {shader_mode == 6 ? 1.0f / 12 : 1.0f,
                        shader_mode == 6 ? 1.0f / 20 : 1.0f};
                    const float rho = std::max(
                        std::fabs(gradient(2, true)) * source.width,
                        std::fabs(gradient(3, false)) * source.height);
                    float value[4];
                    sample(source, textured->sampler, st[0] * scale[0], st[1] * scale[1],
                        shader_mode == 6 ? 0.25f : rho, value);
                    if (shader_mode == 6)
                        for (int c = 0; c < 2; ++c) value[c] = fetched[c];
                    for (int c = 0; c < 4; ++c)
                        if (shader_mode == 4) color[c] += value[c];
                        else if (images == 1 || c % 2 == image) color[c] = value[c];
                }
                for (int c = 0; c < 4; ++c)
                    target.backing[y * target.pitch + x * 4 + c] = unorm8(
                        shader_mode == 3 ? color[c] * textured->tint[c] : color[c]);
            }
        }
    }
    return true;
}

// The fake GPU's own reading of the packet's DXGI numbers.
static VkFormat packet_texel_format(uint32_t format)
{
    static const struct { uint32_t packet; VkFormat format; } known[] = {
        {2, VK_FORMAT_R32G32B32A32_SFLOAT}, {3, VK_FORMAT_R32G32B32A32_UINT},
        {4, VK_FORMAT_R32G32B32A32_SINT}, {10, VK_FORMAT_R16G16B16A16_SFLOAT},
        {12, VK_FORMAT_R16G16B16A16_UINT}, {14, VK_FORMAT_R16G16B16A16_SINT},
        {16, VK_FORMAT_R32G32_SFLOAT}, {17, VK_FORMAT_R32G32_UINT},
        {18, VK_FORMAT_R32G32_SINT}, {24, VK_FORMAT_A2B10G10R10_UNORM_PACK32},
        {25, VK_FORMAT_A2B10G10R10_UINT_PACK32}, {26, VK_FORMAT_B10G11R11_UFLOAT_PACK32},
        {28, VK_FORMAT_R8G8B8A8_UNORM}, {30, VK_FORMAT_R8G8B8A8_UINT},
        {31, VK_FORMAT_R8G8B8A8_SNORM}, {32, VK_FORMAT_R8G8B8A8_SINT},
        {34, VK_FORMAT_R16G16_SFLOAT}, {36, VK_FORMAT_R16G16_UINT},
        {38, VK_FORMAT_R16G16_SINT}, {41, VK_FORMAT_R32_SFLOAT},
        {42, VK_FORMAT_R32_UINT}, {43, VK_FORMAT_R32_SINT},
        {49, VK_FORMAT_R8G8_UNORM}, {50, VK_FORMAT_R8G8_UINT},
        {51, VK_FORMAT_R8G8_SNORM}, {52, VK_FORMAT_R8G8_SINT},
        {54, VK_FORMAT_R16_SFLOAT}, {57, VK_FORMAT_R16_UINT},
        {59, VK_FORMAT_R16_SINT}, {61, VK_FORMAT_R8_UNORM}, {62, VK_FORMAT_R8_UINT},
        {63, VK_FORMAT_R8_SNORM}, {64, VK_FORMAT_R8_SINT},
        {87, VK_FORMAT_B8G8R8A8_UNORM}};
    for (const auto &entry : known)
        if (entry.packet == format) return entry.format;
    return VK_FORMAT_UNDEFINED;
}

static bool sampled_draw(const osvgpu_wddm_spirv_sampled_draw &packet, UINT refs)
{
    const auto &uniform = packet.draw.draw.draw;
    Textured textured{};
    // The sum shader reads sixteen 1x1 textures, for which every sampler gives
    // the texel; the others read one or two images through one sampler.
    // Texel buffer shaders: one buffer without a sampler (5, 7, 8, 9), or a
    // buffer and a sampled image through one sampler (6).
    const bool fetch_only = shader_mode == 5 || shader_mode >= 7;
    const uint32_t textures = packet.sampled.texture_count;
    if (shader_mode == 4 ? textures != 16 || packet.sampled.sampler_count != 16 :
            fetch_only ? textures != 1 || packet.sampled.sampler_count :
            shader_mode == 6 ? textures != 2 || packet.sampled.sampler_count != 1 :
            textures < 1 || textures > 2 || packet.sampled.sampler_count != 1)
        return false;
    uint32_t images = 0;
    std::vector<uint8_t> unpacked[2];
    for (uint32_t i = 0; i < packet.sampled.texture_count; ++i) {
        const auto &binding = packet.sampled.textures[i];
        if (binding.source == OSVGPU_SPIRV_TEXTURE_BUFFER) {
            if (shader_mode < 5 || binding.allocation >= refs ||
                textured.texels.bytes || binding.height ||
                binding.pitch % OSVGPU_SPIRV_TEXEL_BUFFER_ALIGNMENT)
                return false;
            const Allocation &memory =
                allocations.at(allocation_list[binding.allocation].hAllocation);
            const VkFormat format = packet_texel_format(binding.format);
            // As the miniport does: inside the buffer, not just its pages.
            if (format == VK_FORMAT_UNDEFINED || uint64_t{binding.pitch} +
                    uint64_t{binding.width} * element_bytes(format) > memory.width)
                return false;
            // The shader's sampled type has to be the format's.
            const TexelKind kind = texel_format_of(format).kind;
            if (shader_mode >= 7 && (shader_mode == 8) != (kind == UINTEGER)) return false;
            if (shader_mode >= 7 && (shader_mode == 9) != (kind == SINTEGER)) return false;
            textured.texels = {memory.backing + binding.pitch, format, binding.width};
            continue;
        }
        if (binding.allocation >= refs) return false;
        const Allocation &memory =
            allocations.at(allocation_list[binding.allocation].hAllocation);
        const auto format = binding.format >= OSVGPU_SPIRV_TYPED_SAMPLE_BASE ?
            static_cast<Format>(binding.format - OSVGPU_SPIRV_TYPED_SAMPLE_BASE) :
            binding.format == OSVGPU_SPIRV_FORMAT_R8_UNORM ? R8 :
            binding.format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM ? BGRA8 : RGBA8;
        if (binding.source == OSVGPU_SPIRV_TEXTURE_LINEAR) {
            if (binding.pitch % OSVGPU_SPIRV_TEXTURE_PITCH_ALIGNMENT ||
                uint64_t{binding.pitch} * binding.height > memory.bytes) return false;
            textured.texture[images++] = {memory.backing, binding.pitch, binding.width, binding.height, format};
        } else if (optimal_profile && binding.source == OSVGPU_SPIRV_TEXTURE_ALLOCATION) {
            osvgpu_mip_layout layout{};
            if (binding.pitch || binding.width != memory.width || binding.height != memory.height ||
                (binding.format < OSVGPU_SPIRV_TYPED_SAMPLE_BASE && binding.format != memory.format) ||
                osvgpu_mip_layout_from_resource(memory.format, memory.width, memory.height,
                    memory.pitch, memory.bytes, memory.flags, &layout) || layout.count != 1)
                return false;
            const size_t pitch = size_t{memory.width} * texel_bytes(format);
            unpacked[images].resize(pitch * memory.height);
            for (uint32_t y = 0; y < memory.height; ++y)
                for (uint32_t x = 0; x < memory.width; ++x) {
                    uint32_t offset = 0;
                    if (osvgpu_mip_texel_offset(&layout, 0, x, y, &offset)) return false;
                    std::memcpy(unpacked[images].data() + y * pitch + x * texel_bytes(format),
                        memory.backing + offset, texel_bytes(format));
                }
            textured.texture[images] = {unpacked[images].data(), pitch, memory.width, memory.height, format};
            ++images;
        } else return false;
    }
    if (shader_mode >= 5) {
        if (!textured.texels.bytes || images != (shader_mode == 6 ? 1u : 0u)) return false;
    }
    if (fetch_only) {
        const auto &binding = uniform.uniform[1];
        if (binding.range < (shader_mode == 5 ? 4u : 48u) || binding.allocation >= refs)
            return false;
        const Allocation &memory =
            allocations.at(allocation_list[binding.allocation].hAllocation);
        float base;
        std::memcpy(&base, memory.backing + binding.offset, 4);
        textured.texel_base = static_cast<int32_t>(base);
        if (shader_mode >= 7) {
            std::memcpy(textured.bias, memory.backing + binding.offset + 16, 16);
            std::memcpy(textured.scale, memory.backing + binding.offset + 32, 16);
        }
        return attachment_work(uniform.work, uniform.draw_refs, &textured);
    }
    if (images == 1) textured.texture[1] = textured.texture[0];
    const auto &state = packet.sampled.samplers[0];
    const auto wrap = [](uint32_t address) {
        return address == OSVGPU_SPIRV_ADDRESS_WRAP ? WRAP_REPEAT :
            address == OSVGPU_SPIRV_ADDRESS_MIRROR ? WRAP_MIRROR :
            address == OSVGPU_SPIRV_ADDRESS_BORDER ? WRAP_BORDER : WRAP_EDGE;
    };
    textured.sampler = {state.min_linear != 0, state.mag_linear != 0, wrap(state.address_u),
        wrap(state.address_v), static_cast<Border>(state.border_color),
        state.min_lod / 256.0f, state.max_lod / 256.0f, state.lod_bias / 256.0f};
    if (shader_mode == 3) {
        const auto &binding = uniform.uniform[1];
        if (binding.range < 16 || binding.allocation >= refs) return false;
        const Allocation &memory =
            allocations.at(allocation_list[binding.allocation].hAllocation);
        std::memcpy(textured.tint, memory.backing + binding.offset, 16);
    }
    return attachment_work(uniform.work, uniform.draw_refs, &textured);
}

static NTSTATUS APIENTRY render(D3DKMT_RENDER *args)
{
    uint32_t header[4];
    std::memcpy(header, command_buffer, sizeof(header));
    if (header[3] == OSVGPU_WDDM_COMMAND_COPY_BUFFER ||
        (optimal_profile && header[3] == OSVGPU_WDDM_COMMAND_COPY_OPTIMAL_COLOR)) {
        osvgpu_wddm_buffer_copy copy;
        std::memcpy(&copy, command_buffer, sizeof(copy));
        const Allocation &from = allocations.at(allocation_list[0].hAllocation);
        const Allocation &to = allocations.at(allocation_list[1].hAllocation);
        if (uint64_t{copy.source_offset} + copy.bytes > from.bytes ||
            uint64_t{copy.destination_offset} + copy.bytes > to.bytes)
            return STATUS_INVALID_PARAMETER;
        std::memmove(to.backing + copy.destination_offset, from.backing + copy.source_offset,
            copy.bytes);
    } else if (header[3] == OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK) {
        osvgpu_wddm_spirv_indexed_pass work;
        std::memcpy(&work, command_buffer, sizeof(work));
        if (args->CommandLength != sizeof(work) ||
            !attachment_work(work, args->AllocationCount, nullptr))
            return STATUS_INVALID_PARAMETER;
    } else if (header[3] == OSVGPU_WDDM_COMMAND_SPIRV_SAMPLED_DRAW) {
        osvgpu_wddm_spirv_sampled_draw packet;
        std::memcpy(&packet, command_buffer, sizeof(packet));
        if (args->CommandLength != sizeof(packet) ||
            !sampled_draw(packet, args->AllocationCount))
            return STATUS_INVALID_PARAMETER;
    } else {
        std::printf("fake GPU: unexpected operation %u\n", header[3]);
        return STATUS_INVALID_PARAMETER;
    }
    args->pNewCommandBuffer = command_buffer;
    args->NewCommandBufferSize = sizeof(command_buffer);
    args->pNewAllocationList = allocation_list;
    args->NewAllocationListSize = 64;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY signal(const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args)
{
    return SetEvent(args->CpuEventHandle) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
static NTSTATUS APIENTRY lock(D3DKMT_LOCK *args)
{
    args->pData = allocations.at(args->hAllocation).backing;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY unlock(const D3DKMT_UNLOCK *) { return STATUS_SUCCESS; }

static bool adapter_at(void *, uint32_t index, LUID *out, bool *candidate, bool *)
{
    if (index) return false;
    *out = luid;
    *candidate = true;
    return true;
}
static NTSTATUS probe(void *, LUID) { return STATUS_SUCCESS; }
} // namespace fixture

extern const osvgpu_wddm_calls fixture_wddm_calls{fixture::open_adapter,
    fixture::query_adapter, fixture::create_device, fixture::create_context,
    fixture::create_allocation, fixture::destroy_allocation, fixture::destroy_context,
    fixture::destroy_device, fixture::close_adapter, fixture::render, fixture::signal,
    fixture::lock, fixture::unlock};
bool fixture_wddm_candidate(LUID candidate)
{
    return candidate.LowPart == fixture::luid.LowPart &&
        candidate.HighPart == fixture::luid.HighPart;
}
bool fixture_wddm_pin_module() { return true; }
static void shader_semantics(int mode) { fixture::shader_mode = mode; }
#else
static void shader_semantics(int) {}
#endif

#define INSTANCE_FUNCTIONS(X) \
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkEnumerateDeviceExtensionProperties) X(vkGetPhysicalDeviceFormatProperties) \
    X(vkGetPhysicalDeviceImageFormatProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr) \
    X(vkGetPhysicalDeviceProperties2KHR)

#define DEVICE_FUNCTIONS(X) \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkDeviceWaitIdle) \
    X(vkAllocateMemory) X(vkFreeMemory) X(vkMapMemory) X(vkUnmapMemory) \
    X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) \
    X(vkBindBufferMemory) X(vkCreateImage) X(vkDestroyImage) \
    X(vkGetImageMemoryRequirements) X(vkBindImageMemory) X(vkGetImageSubresourceLayout) \
    X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateSampler) X(vkDestroySampler) \
    X(vkCreateRenderPass) X(vkDestroyRenderPass) \
    X(vkCreateFramebuffer) X(vkDestroyFramebuffer) \
    X(vkCreateShaderModule) X(vkDestroyShaderModule) \
    X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) \
    X(vkCreateGraphicsPipelines) X(vkDestroyPipeline) \
    X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) \
    X(vkCreateFence) X(vkDestroyFence) X(vkWaitForFences) X(vkQueueSubmit) \
    X(vkCmdPipelineBarrier) X(vkCmdCopyImageToBuffer) X(vkCmdCopyBufferToImage) X(vkCmdBlitImage) \
    X(vkCreateBufferView) X(vkDestroyBufferView) X(vkCmdCopyBuffer) \
    X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdBindPipeline) \
    X(vkCmdBindVertexBuffers) X(vkCmdDraw) \
    X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) \
    X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) \
    X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCmdBindDescriptorSets) \
    X(vkCmdPushDescriptorSetKHR) X(vkCmdPushDescriptorSetWithTemplateKHR) \
    X(vkCreateDescriptorUpdateTemplateKHR) X(vkDestroyDescriptorUpdateTemplateKHR) \
    X(vkUpdateDescriptorSetWithTemplateKHR)

#define DECLARE(name) static PFN_##name name = nullptr;
INSTANCE_FUNCTIONS(DECLARE)
DEVICE_FUNCTIONS(DECLARE)
#undef DECLARE

static PFN_vkGetInstanceProcAddr gipa;
#ifndef OSVGPU_SAMPLED_FIXTURE
static HMODULE tested_icd;
#endif
static VkInstance instance;
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static unsigned submissions, images_checked;
static bool wrong_expectation;

enum { WIDTH = 64, HEIGHT = 48, PIXELS = WIDTH * HEIGHT, PIXEL_BYTES = PIXELS * 4 };
enum { TILES = 8, VERTICES = TILES * 6, TILE_WIDTH = 12, TILE_HEIGHT = 20 };

static void tile_origin(int tile, int &x, int &y)
{
    x = tile % 4 * 16 + 2;
    y = tile / 4 * 24 + 2;
}

// ---------------------------------------------------------------------------
// Resources.

static VkDeviceMemory allocate_memory(const VkMemoryRequirements &requirements)
{
    VkPhysicalDeviceMemoryProperties properties{};
    vkGetPhysicalDeviceMemoryProperties(physical, &properties);
    const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < properties.memoryTypeCount; ++i) {
        if (!(requirements.memoryTypeBits & (1u << i)) ||
            (properties.memoryTypes[i].propertyFlags & wanted) != wanted) continue;
        VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        info.allocationSize = requirements.size;
        info.memoryTypeIndex = i;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        OK(vkAllocateMemory(device, &info, nullptr, &memory));
        return memory;
    }
    CHECK(!"no host-visible coherent memory type");
    return VK_NULL_HANDLE;
}

struct HostBuffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint8_t *mapped = nullptr;
};

static HostBuffer create_buffer(VkDeviceSize size, VkBufferUsageFlags usage)
{
    HostBuffer out;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size;
    info.usage = usage;
    OK(vkCreateBuffer(device, &info, nullptr, &out.buffer));
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device, out.buffer, &requirements);
    out.memory = allocate_memory(requirements);
    OK(vkBindBufferMemory(device, out.buffer, out.memory, 0));
    void *mapped = nullptr;
    OK(vkMapMemory(device, out.memory, 0, VK_WHOLE_SIZE, 0, &mapped));
    out.mapped = static_cast<uint8_t *>(mapped);
    std::memset(out.mapped, 0, size);
    return out;
}

static void destroy_buffer(HostBuffer &b)
{
    vkUnmapMemory(device, b.memory);
    vkDestroyBuffer(device, b.buffer, nullptr);
    vkFreeMemory(device, b.memory, nullptr);
}

static std::vector<uint32_t> read_words(const char *path)
{
    FILE *file = std::fopen(path, "rb");
    CHECK(file);
    std::vector<uint32_t> words(4096);
    const size_t bytes = std::fread(words.data(), 1, words.size() * 4, file);
    CHECK(bytes && !(bytes % 4) && std::feof(file) && !std::ferror(file));
    std::fclose(file);
    words.resize(bytes / 4);
    return words;
}

static VkShaderModule create_module(const char *path)
{
    const std::vector<uint32_t> words = read_words(path);
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = words.size() * 4;
    info.pCode = words.data();
    VkShaderModule module = VK_NULL_HANDLE;
    OK(vkCreateShaderModule(device, &info, nullptr, &module));
    return module;
}

struct Scene {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory image_memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkRenderPass pass = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    HostBuffer readback, vertices;
};

static VkImageView create_view(VkImage image, VkFormat format)
{
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = format;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView out = VK_NULL_HANDLE;
    OK(vkCreateImageView(device, &view, nullptr, &out));
    return out;
}

static void create_scene(Scene &scene)
{
    VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = VK_FORMAT_R8G8B8A8_UNORM;
    image.extent = {WIDTH, HEIGHT, 1};
    image.mipLevels = image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.tiling = VK_IMAGE_TILING_LINEAR;
    image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    OK(vkCreateImage(device, &image, nullptr, &scene.image));
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device, scene.image, &requirements);
    scene.image_memory = allocate_memory(requirements);
    OK(vkBindImageMemory(device, scene.image, scene.image_memory, 0));
    scene.view = create_view(scene.image, VK_FORMAT_R8G8B8A8_UNORM);
    VkAttachmentDescription attachment{};
    attachment.format = VK_FORMAT_R8G8B8A8_UNORM;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    const VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color;
    // Incoming: the previous readback; outgoing: the color writes before the
    // copy of the attachment.
    const VkSubpassDependency dependencies[2] = {
        {VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_TRANSFER_READ_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0},
        {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT, 0}};
    VkRenderPassCreateInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pass.attachmentCount = 1;
    pass.pAttachments = &attachment;
    pass.subpassCount = 1;
    pass.pSubpasses = &subpass;
    pass.dependencyCount = 2;
    pass.pDependencies = dependencies;
    OK(vkCreateRenderPass(device, &pass, nullptr, &scene.pass));
    VkFramebufferCreateInfo framebuffer{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer.renderPass = scene.pass;
    framebuffer.attachmentCount = 1;
    framebuffer.pAttachments = &scene.view;
    framebuffer.width = WIDTH;
    framebuffer.height = HEIGHT;
    framebuffer.layers = 1;
    OK(vkCreateFramebuffer(device, &framebuffer, nullptr, &scene.framebuffer));
    scene.readback = create_buffer(PIXEL_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    scene.vertices = create_buffer(VERTICES * 16, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    OK(vkCreateCommandPool(device, &pool, nullptr, &scene.pool));
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = scene.pool;
    allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate.commandBufferCount = 1;
    OK(vkAllocateCommandBuffers(device, &allocate, &scene.cmd));
}

static void destroy_scene(Scene &scene)
{
    destroy_buffer(scene.readback);
    destroy_buffer(scene.vertices);
    vkDestroyCommandPool(device, scene.pool, nullptr);
    vkDestroyFramebuffer(device, scene.framebuffer, nullptr);
    vkDestroyRenderPass(device, scene.pass, nullptr);
    vkDestroyImageView(device, scene.view, nullptr);
    vkDestroyImage(device, scene.image, nullptr);
    vkFreeMemory(device, scene.image_memory, nullptr);
}

// ---------------------------------------------------------------------------
// Textures.

static VkFormat vk_format(Format format)
{
    return static_cast<VkFormat>(format);
}

// A texel's channel values (as RGBA, before any format swizzle). `scale`
// separates the contents of different images.
static void texel_value(uint32_t x, uint32_t y, int scale, uint8_t (&rgba)[4])
{
    rgba[0] = static_cast<uint8_t>((37 * x + 11 * y + 23 * scale) % 200 + 20);
    rgba[1] = static_cast<uint8_t>((53 * y + 7 * x + 41 * scale) % 180 + 30);
    rgba[2] = static_cast<uint8_t>((29 * (x + 2 * y) + 61 * scale) % 220 + 10);
    rgba[3] = static_cast<uint8_t>(255 - (13 * x + 5 * y + 17 * scale) % 120);
}

// The texel bytes in the format's memory order, tightly packed.
static std::vector<uint8_t> texel_rows(Format format, uint32_t width, uint32_t height,
    int scale)
{
    std::vector<uint8_t> out(size_t{width} * height * texel_bytes(format));
    for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x) {
            uint8_t rgba[4];
            texel_value(x, y, scale, rgba);
            uint8_t *p = &out[(size_t{y} * width + x) * texel_bytes(format)];
            const auto model = texel_model(format);
            if (model.integer) {
                for (unsigned ch = 0; ch < 4 && model.bits[ch]; ++ch) {
                    const uint32_t value = (0x9e3779b9u * (1 + rgba[ch] + 17 * ch)) ^
                        (x * 191u + y * 661u);
                    for (unsigned bit = 0; bit < model.bits[ch]; ++bit) {
                        const unsigned index = model.shift[ch] + bit;
                        p[index / 8] |= ((value >> bit) & 1u) << (index % 8);
                    }
                }
                continue;
            }
            if (model.float_components) {
                const unsigned component_bytes = model.bytes / model.float_components;
                for (unsigned ch = 0; ch < model.float_components; ++ch) {
                    const float value = (32 + rgba[ch] % 192) / 256.0f;
                    if (component_bytes == 2) {
                        int exp;
                        const float fraction = std::frexp(value, &exp);
                        const uint16_t half = ((exp + 14) << 10) |
                            static_cast<unsigned>((2.0f * fraction - 1.0f) * 1024.0f);
                        std::memcpy(p + 2 * ch, &half, sizeof(half));
                    } else {
                        std::memcpy(p + 4 * ch, &value, sizeof(value));
                    }
                }
                continue;
            }
            uint32_t word = 0;
            if (format == RGB9E5)
                word = (12u + (x + 3 * y + scale) % 4) << 27;
            for (unsigned ch = 0; ch < 4; ++ch) {
                if (!model.bits[ch]) continue;
                const unsigned mask = (1u << model.bits[ch]) - 1;
                uint32_t value = model.snorm ? uint32_t(int(rgba[ch]) - 85) & mask :
                    (rgba[ch] * mask + 127u) / 255u;
                if (format == RGB9E5)
                    value = (283u * rgba[ch] + 13u * ch) & mask;
                else if (format == RGB11F) {
                    const unsigned fraction_bits = model.bits[ch] - 5;
                    const unsigned exponent = 11u + (x + 3 * y + ch + scale) % 4;
                    value = (exponent << fraction_bits) |
                        (rgba[ch] & ((1u << fraction_bits) - 1));
                }
                word |= value << model.shift[ch];
            }
            std::memcpy(p, &word, model.bytes);
        }
    return out;
}

struct Texture {
    Format format;
    uint32_t width, height;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    uint8_t *mapped = nullptr;
    VkDeviceSize pitch = 0;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    std::vector<uint8_t> texels; // tight rows, what the image holds
    TexelSource source() const
    {
        return {texels.data(), size_t{width} * texel_bytes(format), width, height, format};
    }
};

static void write_texels(Texture &texture, int scale)
{
    texture.texels = texel_rows(texture.format, texture.width, texture.height, scale);
    const size_t row = size_t{texture.width} * texel_bytes(texture.format);
    for (uint32_t y = 0; y < texture.height; ++y)
        std::memcpy(texture.mapped + y * texture.pitch, &texture.texels[y * row], row);
}

static void one_shot(Scene &scene);

// A linear sampled image. With `host_content` the host writes it while
// preinitialized and it moves to `layout`; otherwise it is left undefined.
static Texture create_texture(Scene &scene, Format format, uint32_t width, uint32_t height,
    int scale, VkImageLayout layout, bool host_content = true,
    VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT,
    VkImageTiling tiling = VK_IMAGE_TILING_LINEAR)
{
    Texture out{format, width, height};
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = vk_format(format);
    info.extent = {width, height, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = tiling;
    info.usage = usage;
    info.initialLayout = host_content ? VK_IMAGE_LAYOUT_PREINITIALIZED :
        VK_IMAGE_LAYOUT_UNDEFINED;
    OK(vkCreateImage(device, &info, nullptr, &out.image));
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device, out.image, &requirements);
    out.memory = allocate_memory(requirements);
    OK(vkBindImageMemory(device, out.image, out.memory, 0));
    if (tiling == VK_IMAGE_TILING_OPTIMAL) {
        CHECK(!host_content);
        out.view = create_view(out.image, vk_format(format));
        return out;
    }
    const VkImageSubresource subresource{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
    VkSubresourceLayout placed{};
    vkGetImageSubresourceLayout(device, out.image, &subresource, &placed);
    CHECK(placed.rowPitch >= size_t{width} * texel_bytes(format) && !placed.offset);
    out.pitch = placed.rowPitch;
    void *mapped = nullptr;
    OK(vkMapMemory(device, out.memory, 0, VK_WHOLE_SIZE, 0, &mapped));
    out.mapped = static_cast<uint8_t *>(mapped);
    std::memset(out.mapped, 0xcc, static_cast<size_t>(requirements.size));
    out.view = create_view(out.image, vk_format(format));
    if (host_content) {
        write_texels(out, scale);
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
        barrier.newLayout = layout;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = out.image;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        OK(vkBeginCommandBuffer(scene.cmd, &begin));
        vkCmdPipelineBarrier(scene.cmd, VK_PIPELINE_STAGE_HOST_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        OK(vkEndCommandBuffer(scene.cmd));
        one_shot(scene);
        out.layout = layout;
    }
    return out;
}

static void destroy_texture(Texture &texture)
{
    vkDestroyImageView(device, texture.view, nullptr);
    if (texture.mapped) vkUnmapMemory(device, texture.memory);
    vkDestroyImage(device, texture.image, nullptr);
    vkFreeMemory(device, texture.memory, nullptr);
}

static VkSampler create_sampler(const SamplerModel &model,
    VkSamplerMipmapMode mip_mode = VK_SAMPLER_MIPMAP_MODE_NEAREST)
{
    VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    info.magFilter = model.mag_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.minFilter = model.min_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.mipmapMode = mip_mode;
    const auto mode = [](Wrap wrap) {
        return wrap == WRAP_REPEAT ? VK_SAMPLER_ADDRESS_MODE_REPEAT :
            wrap == WRAP_MIRROR ? VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT :
            wrap == WRAP_EDGE ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE :
            VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    };
    info.addressModeU = mode(model.u);
    info.addressModeV = mode(model.v);
    info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.borderColor = model.border == BORDER_OPAQUE_WHITE ?
        VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : model.border == BORDER_OPAQUE_BLACK ?
        VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    info.mipLodBias = model.bias;
    info.minLod = model.min_lod;
    info.maxLod = model.max_lod;
    VkSampler out = VK_NULL_HANDLE;
    OK(vkCreateSampler(device, &info, nullptr, &out));
    return out;
}

static const SamplerModel nearest_edge{false, false, WRAP_EDGE, WRAP_EDGE,
    BORDER_TRANSPARENT_BLACK, 0.0f, 0.25f, 0.0f};
static const SamplerModel linear_edge{true, true, WRAP_EDGE, WRAP_EDGE,
    BORDER_TRANSPARENT_BLACK, 0.0f, 0.25f, 0.0f};

// ---------------------------------------------------------------------------
// Expected images.

struct Uv { float s0, t0, s1, t1; };

struct Tile {
    bool lit = false;
    Uv uv{};
    // What the tile's draw reads: one sample, alternate channels of two, or one
    // times a tint.
    int mode = 1;
    const Texture *first = nullptr, *second = nullptr;
    const Texture *all[16]{};
    // A texel fetch reads element base + x + 12 y of this view.
    VkFormat texel_format = VK_FORMAT_UNDEFINED;
    const uint8_t *texel_bytes_at = nullptr;
    int32_t texel_base = 0;
    // Mode 7 shows (value + bias) * scale.
    float bias[4]{}, scale[4]{};
    int tolerance = -1; // the image's, unless the tile says otherwise
    SamplerModel sampler{};
    float tint[4]{1, 1, 1, 1};
};

static Tile tiles[TILES];

static void expect_clear()
{
    for (Tile &tile : tiles) tile = Tile{};
}

static void expect(int index, const Texture &texture, const SamplerModel &sampler, Uv uv)
{
    Tile &tile = tiles[index];
    tile = Tile{};
    tile.lit = true;
    tile.uv = uv;
    tile.first = &texture;
    tile.sampler = sampler;
}

// Writes every tile's vertices for the coordinate ranges in `ranges`.
static void write_vertices(Scene &scene, const Uv (&ranges)[TILES])
{
    float *out = reinterpret_cast<float *>(scene.vertices.mapped);
    for (int tile = 0; tile < TILES; ++tile) {
        int x, y;
        tile_origin(tile, x, y);
        const float x0 = static_cast<float>(x) / (WIDTH / 2) - 1;
        const float x1 = static_cast<float>(x + TILE_WIDTH) / (WIDTH / 2) - 1;
        const float y0 = static_cast<float>(y) / (HEIGHT / 2) - 1;
        const float y1 = static_cast<float>(y + TILE_HEIGHT) / (HEIGHT / 2) - 1;
        const Uv &uv = ranges[tile];
        const float corners[6][4] = {{x0, y0, uv.s0, uv.t0}, {x1, y0, uv.s1, uv.t0},
            {x1, y1, uv.s1, uv.t1}, {x0, y0, uv.s0, uv.t0}, {x1, y1, uv.s1, uv.t1},
            {x0, y1, uv.s0, uv.t1}};
        std::memcpy(out, corners, sizeof(corners));
        out += 24;
    }
}

static void check_image(Scene &scene, int tolerance, const char *label, int line)
{
    std::vector<uint8_t> expected(PIXEL_BYTES);
    std::vector<uint8_t> allowed(PIXELS, 0);
    for (int i = 0; i < PIXELS; ++i) {
        expected[i * 4] = expected[i * 4 + 2] = expected[i * 4 + 3] = 255;
        expected[i * 4 + 1] = 0;
    }
    for (int index = 0; index < TILES; ++index) {
        const Tile &tile = tiles[index];
        if (!tile.lit) continue;
        int x0, y0;
        tile_origin(index, x0, y0);
        for (int j = 0; j < TILE_HEIGHT; ++j)
            for (int i = 0; i < TILE_WIDTH; ++i) {
                const float s = tile.uv.s0 + (tile.uv.s1 - tile.uv.s0) * (i + 0.5f) / TILE_WIDTH;
                const float t = tile.uv.t0 + (tile.uv.t1 - tile.uv.t0) * (j + 0.5f) / TILE_HEIGHT;
                float color[4]{};
                if (tile.mode >= 5) {
                    const int64_t index = (tile.mode != 6 ? tile.texel_base : 0) +
                        static_cast<int64_t>(s) + 12 * static_cast<int64_t>(t);
                    buffer_texel(tile.texel_format, tile.texel_bytes_at +
                        index * element_bytes(tile.texel_format), color);
                    if (tile.mode == 6) {
                        // Blue and alpha from the image at the scaled coordinates.
                        float value[4];
                        sample(tile.first->source(), tile.sampler, s / 12, t / 20, 0.25f,
                            value);
                        color[2] = value[2];
                        color[3] = value[3];
                    }
                    if (tile.mode == 7)
                        for (int c = 0; c < 4; ++c)
                            color[c] = (color[c] + tile.bias[c]) * tile.scale[c];
                    const int at = (y0 + j) * WIDTH + x0 + i;
                    for (int c = 0; c < 4; ++c) expected[at * 4 + c] = unorm8(color[c]);
                    allowed[at] = static_cast<uint8_t>(
                        tile.tolerance >= 0 ? tile.tolerance : tolerance);
                    continue;
                }
                const Texture *images[2] = {tile.first, tile.second};
                for (int n = 0; n < (tile.mode == 2 ? 2 : tile.mode == 4 ? 16 : 1); ++n) {
                    const TexelSource source = (tile.mode == 4 ? tile.all[n] :
                        images[n])->source();
                    const float rho = std::max(
                        std::fabs(tile.uv.s1 - tile.uv.s0) / TILE_WIDTH * source.width,
                        std::fabs(tile.uv.t1 - tile.uv.t0) / TILE_HEIGHT * source.height);
                    float value[4];
                    sample(source, tile.sampler, s, t, rho, value);
                    for (int c = 0; c < 4; ++c)
                        if (tile.mode == 4) color[c] += value[c];
                        else if (tile.mode != 2 || c % 2 == n) color[c] = value[c];
                }
                const int at = (y0 + j) * WIDTH + x0 + i;
                for (int c = 0; c < 4; ++c)
                    expected[at * 4 + c] = unorm8(tile.mode == 3 ? color[c] * tile.tint[c]
                        : color[c]);
                allowed[at] = static_cast<uint8_t>(tolerance);
            }
    }
    if (wrong_expectation) {
        int x, y;
        tile_origin(0, x, y);
        expected[(y * WIDTH + x) * 4] ^= 0x80;
    }
    int wrong = 0, first = -1, worst = 0;
    for (int i = 0; i < PIXELS; ++i) {
        bool same = true;
        for (int c = 0; c < 4; ++c) {
            const int difference = std::abs(int(scene.readback.mapped[i * 4 + c]) -
                int(expected[i * 4 + c]));
            worst = std::max(worst, difference);
            same = same && difference <= allowed[i];
        }
        if (!same && !wrong++) first = i;
    }
    if (wrong) {
        const uint8_t *a = scene.readback.mapped + first * 4, *e = &expected[first * 4];
        std::printf("FAIL line %d (%s): %d pixels differ; first (%d,%d): got %u %u %u %u, "
            "expected %u %u %u %u\n", line, label, wrong, first % WIDTH, first / WIDTH,
            a[0], a[1], a[2], a[3], e[0], e[1], e[2], e[3]);
        for (int index = 0; index < TILES; ++index) {
            int x, y;
            tile_origin(index, x, y);
            const int at = ((y + 1) * WIDTH + x + 1) * 4;
            std::printf("  tile %d pixel(1,1): got %u %u %u %u, expected %u %u %u %u\n", index,
                scene.readback.mapped[at], scene.readback.mapped[at + 1],
                scene.readback.mapped[at + 2], scene.readback.mapped[at + 3], expected[at],
                expected[at + 1], expected[at + 2], expected[at + 3]);
        }
        std::fflush(stdout);
        std::exit(1);
    }
    ++images_checked;
    std::printf("  image ok: %s (largest difference %d)\n", label, worst);
}
#define IMAGE(tolerance, label) check_image(scene, (tolerance), (label), __LINE__)

// ---------------------------------------------------------------------------
// Pipelines and descriptors.

struct Program {
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
};

static VkDescriptorSetLayout create_set_layout(VkDescriptorSetLayoutCreateFlags flags,
    const std::vector<VkDescriptorSetLayoutBinding> &bindings)
{
    VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    info.flags = flags;
    info.bindingCount = static_cast<uint32_t>(bindings.size());
    info.pBindings = bindings.data();
    VkDescriptorSetLayout out = VK_NULL_HANDLE;
    OK(vkCreateDescriptorSetLayout(device, &info, nullptr, &out));
    return out;
}

static Program create_program(const Scene &scene, const char *fragment_path,
    VkDescriptorSetLayoutCreateFlags flags,
    const std::vector<VkDescriptorSetLayoutBinding> &bindings)
{
    Program out;
    out.set_layout = create_set_layout(flags, bindings);
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &out.set_layout;
    OK(vkCreatePipelineLayout(device, &layout, nullptr, &out.layout));
    const VkShaderModule vertex = create_module("sampled-uv-vertex.spv");
    const VkShaderModule fragment = create_module(fragment_path);
    VkPipelineShaderStageCreateInfo stages[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertex;
    stages[0].pName = "uvPosition";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragment;
    stages[1].pName = "shade";
    const VkVertexInputBindingDescription binding{0, 16, VK_VERTEX_INPUT_RATE_VERTEX};
    const VkVertexInputAttributeDescription attribute{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0};
    VkPipelineVertexInputStateCreateInfo input{
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    input.vertexBindingDescriptionCount = 1;
    input.pVertexBindingDescriptions = &binding;
    input.vertexAttributeDescriptionCount = 1;
    input.pVertexAttributeDescriptions = &attribute;
    VkPipelineInputAssemblyStateCreateInfo assembly{
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    const VkViewport viewport{0, 0, WIDTH, HEIGHT, 0, 1};
    const VkRect2D scissor{{0, 0}, {WIDTH, HEIGHT}};
    VkPipelineViewportStateCreateInfo view{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    view.viewportCount = 1;
    view.pViewports = &viewport;
    view.scissorCount = 1;
    view.pScissors = &scissor;
    VkPipelineRasterizationStateCreateInfo rasterization{
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rasterization.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample{
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blend_attachment{};
    blend_attachment.colorWriteMask = 15;
    VkPipelineColorBlendStateCreateInfo blend{
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &blend_attachment;
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &view;
    info.pRasterizationState = &rasterization;
    info.pMultisampleState = &multisample;
    info.pColorBlendState = &blend;
    info.layout = out.layout;
    info.renderPass = scene.pass;
    info.basePipelineIndex = -1;
    OK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &out.pipeline));
    CHECK(out.pipeline);
    vkDestroyShaderModule(device, fragment, nullptr);
    vkDestroyShaderModule(device, vertex, nullptr);
    return out;
}

static void destroy_program(Program &program)
{
    vkDestroyPipeline(device, program.pipeline, nullptr);
    vkDestroyPipelineLayout(device, program.layout, nullptr);
    vkDestroyDescriptorSetLayout(device, program.set_layout, nullptr);
}

static const VkDescriptorSetLayoutBinding combined_binding{0,
    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};

struct Sets {
    VkDescriptorPool pool = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> sets;
};

static Sets allocate_sets(VkDescriptorSetLayout layout, uint32_t count,
    uint32_t combined_per_set = 2)
{
    Sets out;
    const VkDescriptorPoolSize sizes[5] = {
        {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 2 * count},
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, combined_per_set * count},
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2 * count},
        {VK_DESCRIPTOR_TYPE_SAMPLER, 2 * count},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2 * count}};
    VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool.maxSets = count;
    pool.poolSizeCount = 5;
    pool.pPoolSizes = sizes;
    OK(vkCreateDescriptorPool(device, &pool, nullptr, &out.pool));
    std::vector<VkDescriptorSetLayout> layouts(count, layout);
    VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocate.descriptorPool = out.pool;
    allocate.descriptorSetCount = count;
    allocate.pSetLayouts = layouts.data();
    out.sets.resize(count);
    OK(vkAllocateDescriptorSets(device, &allocate, out.sets.data()));
    return out;
}

static VkDescriptorImageInfo image_info(const Texture &texture, VkSampler sampler)
{
    return {sampler, texture.view, texture.layout};
}

static void write_image(VkDescriptorSet set, uint32_t binding, VkDescriptorType type,
    VkDescriptorImageInfo info)
{
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set;
    write.dstBinding = binding;
    write.descriptorCount = 1;
    write.descriptorType = type;
    write.pImageInfo = &info;
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
}

static void write_uniform(VkDescriptorSet set, uint32_t binding, VkDescriptorBufferInfo info)
{
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set;
    write.dstBinding = binding;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    write.pBufferInfo = &info;
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
}

// ---------------------------------------------------------------------------
// Recording and submission.

static void begin_commands(Scene &scene)
{
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    OK(vkBeginCommandBuffer(scene.cmd, &begin));
}

static void begin_pass(Scene &scene)
{
    VkClearValue value{};
    value.color.float32[0] = value.color.float32[2] = value.color.float32[3] = 1.0f;
    VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    pass.renderPass = scene.pass;
    pass.framebuffer = scene.framebuffer;
    pass.renderArea = {{0, 0}, {WIDTH, HEIGHT}};
    pass.clearValueCount = 1;
    pass.pClearValues = &value;
    vkCmdBeginRenderPass(scene.cmd, &pass, VK_SUBPASS_CONTENTS_INLINE);
}

static void bind_program(Scene &scene, const Program &program)
{
    vkCmdBindPipeline(scene.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, program.pipeline);
    const VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(scene.cmd, 0, 1, &scene.vertices.buffer, &offset);
}

static void bind_set(Scene &scene, const Program &program, VkDescriptorSet set)
{
    vkCmdBindDescriptorSets(scene.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, program.layout, 0, 1,
        &set, 0, nullptr);
}

static void draw_tile(Scene &scene, int tile)
{
    vkCmdDraw(scene.cmd, 6, 1, 6 * tile, 0);
}

static void end_pass_and_commands(Scene &scene)
{
    vkCmdEndRenderPass(scene.cmd);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {WIDTH, HEIGHT, 1};
    vkCmdCopyImageToBuffer(scene.cmd, scene.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        scene.readback.buffer, 1, &region);
    VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    memory.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    memory.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(scene.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &memory, 0, nullptr, 0, nullptr);
    OK(vkEndCommandBuffer(scene.cmd));
}

static void one_shot(Scene &scene)
{
    VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    OK(vkCreateFence(device, &info, nullptr, &fence));
    VkSubmitInfo work{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    work.commandBufferCount = 1;
    work.pCommandBuffers = &scene.cmd;
    OK(vkQueueSubmit(queue, 1, &work, fence));
    OK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_C(10000000000)));
    vkDestroyFence(device, fence, nullptr);
    ++submissions;
}

static void submit(Scene &scene)
{
    // A stale readback cannot satisfy a check.
    std::memset(scene.readback.mapped, 0xa5, PIXEL_BYTES);
    one_shot(scene);
}

// Draws `count` tiles, tile i with sets[i], and checks them.
static void draw_sets(Scene &scene, const Program &program,
    const std::vector<VkDescriptorSet> &sets, int count)
{
    begin_commands(scene);
    begin_pass(scene);
    bind_program(scene, program);
    for (int i = 0; i < count; ++i) {
        bind_set(scene, program, sets[i]);
        draw_tile(scene, i);
    }
    end_pass_and_commands(scene);
    submit(scene);
}

// ---------------------------------------------------------------------------
// Groups.

// Ranges under which a 4x5 texture is magnified (12x20 pixels), reaching half a
// texel outside on the left.
static const Uv full_uv{0.0f, 0.0f, 1.0f, 1.0f};
static const Uv edge_uv{-0.5f, 0.0f, 1.0f, 1.0f};
// Ranges reaching well outside both axes.
static const Uv outside_uv{-0.75f, -0.5f, 1.5f, 1.5f};

static void same_uv(Scene &scene, const Uv &uv)
{
    Uv ranges[TILES];
    for (Uv &item : ranges) item = uv;
    write_vertices(scene, ranges);
}

// A pipeline layout over one set layout with these bindings.
static VkResult try_pipeline_layout(const std::vector<VkDescriptorSetLayoutBinding> &bindings)
{
    const VkDescriptorSetLayout set = create_set_layout(0, bindings);
    VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    info.setLayoutCount = 1;
    info.pSetLayouts = &set;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    const VkResult result = vkCreatePipelineLayout(device, &info, nullptr, &layout);
    if (layout) vkDestroyPipelineLayout(device, layout, nullptr);
    vkDestroyDescriptorSetLayout(device, set, nullptr);
    return result;
}

// Everything the other groups rely on, as the driver reports it.
static void check_reported_limits(Scene &scene)
{
    (void)scene;
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical, &properties);
    const VkPhysicalDeviceLimits &l = properties.limits;
    std::printf("  per stage: samplers %u, sampled images %u, uniform buffers %u, resources %u;"
        " per set: samplers %u, sampled images %u, uniform buffers %u\n",
        l.maxPerStageDescriptorSamplers, l.maxPerStageDescriptorSampledImages,
        l.maxPerStageDescriptorUniformBuffers, l.maxPerStageResources,
        l.maxDescriptorSetSamplers, l.maxDescriptorSetSampledImages,
        l.maxDescriptorSetUniformBuffers);
    // The required minimums for sampling.
    CHECK(l.maxPerStageDescriptorSamplers >= 16 && l.maxPerStageDescriptorSampledImages >= 16);
    CHECK(l.maxDescriptorSetSamplers >= 96 && l.maxDescriptorSetSampledImages >= 96);
    CHECK(l.sampledImageColorSampleCounts & VK_SAMPLE_COUNT_1_BIT);
    CHECK(l.maxPerStageResources >= std::min(128u, l.maxPerStageDescriptorSampledImages +
        l.maxPerStageDescriptorUniformBuffers + l.maxPerStageDescriptorStorageBuffers +
        l.maxColorAttachments));
    // What the draws here use: set 0, one uniform buffer, one vec4 vertex
    // attribute, a vec2 varying, one 64x48 color attachment, images up to 16x16.
    CHECK(l.maxBoundDescriptorSets >= 1);
    CHECK(l.maxPerStageDescriptorUniformBuffers >= 1 && l.maxDescriptorSetUniformBuffers >= 1);
    CHECK(l.maxUniformBufferRange >= 16);
    CHECK(l.minUniformBufferOffsetAlignment && 256 % l.minUniformBufferOffsetAlignment == 0);
    CHECK(l.maxVertexInputAttributes >= 1 && l.maxVertexInputBindings >= 1 &&
        l.maxVertexInputBindingStride >= 16);
    CHECK(l.maxVertexOutputComponents >= 6 && l.maxFragmentInputComponents >= 2);
    CHECK(l.maxFragmentOutputAttachments >= 1 && l.maxColorAttachments >= 1);
    CHECK(l.maxViewports >= 1 && l.maxViewportDimensions[0] >= WIDTH &&
        l.maxViewportDimensions[1] >= HEIGHT);
    CHECK(l.maxFramebufferWidth >= WIDTH && l.maxFramebufferHeight >= HEIGHT);
    CHECK(l.framebufferColorSampleCounts & VK_SAMPLE_COUNT_1_BIT);
    CHECK(l.maxImageDimension2D >= WIDTH);
    CHECK(l.maxSamplerAllocationCount >= 16 + 8);
    CHECK(l.maxSamplerLodBias >= 2.0f);
    CHECK(l.maxMemoryAllocationCount >= 64);
    VkPhysicalDevicePushDescriptorPropertiesKHR push{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PUSH_DESCRIPTOR_PROPERTIES_KHR};
    VkPhysicalDeviceProperties2KHR chain{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2_KHR,
        &push, {}};
    vkGetPhysicalDeviceProperties2KHR(physical, &chain);
    CHECK(push.maxPushDescriptors >= 3);
    // Format features: vertices, the attachment and its readback, uploads.
    VkFormatProperties vertex{}, color{};
    vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R32G32B32A32_SFLOAT, &vertex);
    CHECK(vertex.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT);
    vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM, &color);
    const VkFormatFeatureFlags used = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
        VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    CHECK((color.linearTilingFeatures & used) == used);
    VkImageFormatProperties image{};
    OK(vkGetPhysicalDeviceImageFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM,
        VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0, &image));
    // Every image here has one mip level and one array layer.
    CHECK(image.maxExtent.width >= WIDTH && image.maxExtent.height >= HEIGHT &&
        image.maxMipLevels >= 1 && image.maxArrayLayers >= 1 &&
        (image.sampleCounts & VK_SAMPLE_COUNT_1_BIT));
    const struct { VkFormat format; VkImageUsageFlags usage; } textures_used[] = {
        {VK_FORMAT_R8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT},
        {VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT},
        {VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT},
        {VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT |
            VK_IMAGE_USAGE_TRANSFER_DST_BIT}};
    for (const auto &used_image : textures_used) {
        OK(vkGetPhysicalDeviceImageFormatProperties(physical, used_image.format,
            VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, used_image.usage, 0, &image));
        CHECK(image.maxExtent.width >= 16 && image.maxExtent.height >= 16 &&
            image.maxMipLevels >= 1 && image.maxArrayLayers >= 1 &&
            (image.sampleCounts & VK_SAMPLE_COUNT_1_BIT));
    }
    uint32_t count = 0;
    OK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr));
    std::vector<VkExtensionProperties> extensions(count);
    OK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, extensions.data()));
    for (const char *name : {VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME,
             VK_KHR_DESCRIPTOR_UPDATE_TEMPLATE_EXTENSION_NAME,
             VK_KHR_MAINTENANCE1_EXTENSION_NAME}) {
        bool listed = false;
        for (uint32_t i = 0; i < count; ++i)
            listed = listed || !std::strcmp(extensions[i].extensionName, name);
        CHECK(listed);
    }
}

static void test_limits(Scene &scene)
{
    check_reported_limits(scene);
    const VkDescriptorType combined = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    const VkShaderStageFlags fragment = VK_SHADER_STAGE_FRAGMENT_BIT;
    const auto many = [fragment](VkDescriptorType type, uint32_t count) {
        return std::vector<VkDescriptorSetLayoutBinding>{{0, type, count, fragment, nullptr}};
    };
    // A pipeline layout above a reported limit is invalid usage. Only the
    // fixture build, which calls the ICD directly, checks that the ICD refuses
    // one; the loader run makes valid calls only.
    // Per stage: exactly the limit.
    for (VkDescriptorType type : {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
             VK_DESCRIPTOR_TYPE_SAMPLER, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE}) {
        OK(try_pipeline_layout(many(type, 16)));
#ifdef OSVGPU_WDDM_FIXTURE
        CHECK(try_pipeline_layout(many(type, 17)) != VK_SUCCESS);
#endif
    }
    // Per set: 16 combined image samplers in each of the six stages.
    const VkShaderStageFlagBits stages[6] = {VK_SHADER_STAGE_VERTEX_BIT,
        VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
        VK_SHADER_STAGE_GEOMETRY_BIT, VK_SHADER_STAGE_FRAGMENT_BIT,
        VK_SHADER_STAGE_COMPUTE_BIT};
    std::vector<VkDescriptorSetLayoutBinding> full;
    for (uint32_t i = 0; i < 6; ++i)
        full.push_back({i, combined, 16, VkShaderStageFlags(stages[i]), nullptr});
    OK(try_pipeline_layout(full));
#ifdef OSVGPU_WDDM_FIXTURE
    // One more sampler (and one more image) that no stage sees.
    for (VkDescriptorType type : {VK_DESCRIPTOR_TYPE_SAMPLER,
             VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE}) {
        std::vector<VkDescriptorSetLayoutBinding> over = full;
        over.push_back({6, type, 1, 0, nullptr});
        CHECK(try_pipeline_layout(over) != VK_SUCCESS);
    }
#endif
    // A set of 96 is allocated and every descriptor written.
    Texture one = create_texture(scene, RGBA8, 1, 1, 0, VK_IMAGE_LAYOUT_GENERAL);
    const VkSampler any = create_sampler(nearest_edge);
    const VkDescriptorSetLayout big = create_set_layout(0, full);
    {
        const VkDescriptorPoolSize size{combined, 96};
        VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pool_info.maxSets = 1;
        pool_info.poolSizeCount = 1;
        pool_info.pPoolSizes = &size;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        OK(vkCreateDescriptorPool(device, &pool_info, nullptr, &pool));
        VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        allocate.descriptorPool = pool;
        allocate.descriptorSetCount = 1;
        allocate.pSetLayouts = &big;
        VkDescriptorSet set = VK_NULL_HANDLE;
        OK(vkAllocateDescriptorSets(device, &allocate, &set));
        std::vector<VkDescriptorImageInfo> infos(16, image_info(one, any));
        VkWriteDescriptorSet writes[6]{};
        for (uint32_t i = 0; i < 6; ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = set;
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 16;
            writes[i].descriptorType = combined;
            writes[i].pImageInfo = infos.data();
        }
        vkUpdateDescriptorSets(device, 6, writes, 0, nullptr);
        vkDestroyDescriptorPool(device, pool, nullptr);
    }
    vkDestroyDescriptorSetLayout(device, big, nullptr);
    vkDestroySampler(device, any, nullptr);
    destroy_texture(one);

    // One draw through all sixteen fragment bindings: sixteen 1x1 textures
    // whose red (first eight) and green (last eight) carry distinct bits, each
    // through its own sampler. The sum is (255, 255, 0, 255) only if every
    // binding reads its own texture.
    std::vector<Texture> textures;
    std::vector<VkSampler> samplers;
    std::vector<VkDescriptorSetLayoutBinding> bindings;
    textures.reserve(16);
    for (uint32_t i = 0; i < 16; ++i) {
        textures.push_back(create_texture(scene, RGBA8, 1, 1, 0, VK_IMAGE_LAYOUT_GENERAL));
        const uint8_t bit = static_cast<uint8_t>(1u << (i % 8));
        const uint8_t texel_bytes_of_i[4] = {uint8_t(i < 8 ? bit : 0),
            uint8_t(i < 8 ? 0 : bit), 0, uint8_t(i < 8 ? bit : 0)};
        textures[i].texels.assign(texel_bytes_of_i, texel_bytes_of_i + 4);
        std::memcpy(textures[i].mapped, texel_bytes_of_i, 4);
        SamplerModel model = nearest_edge;
        model.mag_linear = (i & 1) != 0;
        samplers.push_back(create_sampler(model));
        bindings.push_back({i, combined, 1, fragment, nullptr});
    }
    Program program = create_program(scene, "sampled-sixteen.spv", 0, bindings);
    Sets sets = allocate_sets(program.set_layout, 1, 16);
    for (uint32_t i = 0; i < 16; ++i)
        write_image(sets.sets[0], i, combined, image_info(textures[i], samplers[i]));
    expect_clear();
    same_uv(scene, full_uv);
    expect(0, textures[0], nearest_edge, full_uv);
    tiles[0].mode = 4;
    for (uint32_t i = 0; i < 16; ++i) tiles[0].all[i] = &textures[i];
    shader_semantics(4);
    draw_sets(scene, program, sets.sets, 1);
    IMAGE(0, "sixteen textures through sixteen samplers in one draw");
    vkDestroyDescriptorPool(device, sets.pool, nullptr);
    destroy_program(program);
    for (VkSampler sampler : samplers) vkDestroySampler(device, sampler, nullptr);
    for (Texture &texture : textures) destroy_texture(texture);
    std::printf("PASS limits\n");
}

static void test_gating(Scene &scene)
{
    for (VkFormat format : {VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8B8A8_UNORM,
             VK_FORMAT_B8G8R8A8_UNORM}) {
        VkFormatProperties properties{};
        vkGetPhysicalDeviceFormatProperties(physical, format, &properties);
        std::printf("  format %d linear features 0x%08x\n", int(format),
            properties.linearTilingFeatures);
        CHECK((properties.linearTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) &&
            (properties.linearTilingFeatures &
                VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT));
        VkImageFormatProperties limits{};
        OK(vkGetPhysicalDeviceImageFormatProperties(physical, format, VK_IMAGE_TYPE_2D,
            VK_IMAGE_TILING_LINEAR, VK_IMAGE_USAGE_SAMPLED_BIT, 0, &limits));
        CHECK(limits.maxExtent.width == 4096 && limits.maxExtent.height == 4096 &&
            limits.maxMipLevels >= 1 && limits.maxArrayLayers >= 1);
    }
    // A sampled image pads its rows to 32 bytes; a transfer image stays tight.
    for (const bool sampled : {true, false}) {
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = VK_FORMAT_R8G8B8A8_UNORM;
        info.extent = {5, 3, 1};
        info.mipLevels = info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_LINEAR;
        info.usage = sampled ? VK_IMAGE_USAGE_SAMPLED_BIT :
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        VkImage image = VK_NULL_HANDLE;
        const VkResult result = vkCreateImage(device, &info, nullptr, &image);
        if (!sampled && result != VK_SUCCESS) {
            std::printf("  a transfer-only linear image needs maintenance1 (VkResult %d)\n",
                int(result));
            continue;
        }
        OK(result);
        const VkImageSubresource subresource{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
        VkSubresourceLayout placed{};
        vkGetImageSubresourceLayout(device, image, &subresource, &placed);
        std::printf("  5x3 RGBA8 %s image rowPitch %llu\n",
            sampled ? "sampled" : "transfer",
            static_cast<unsigned long long>(placed.rowPitch));
        CHECK(placed.rowPitch == (sampled ? 32u : 20u));
        vkDestroyImage(device, image, nullptr);
    }
    (void)scene;
    std::printf("PASS gating\n");
}

static void formats_with(Scene &scene, const SamplerModel &model, const Uv &uv,
    int tolerance, const char *label)
{
    Texture textures[3] = {
        create_texture(scene, RGBA8, 4, 5, 1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
        create_texture(scene, BGRA8, 4, 5, 2, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL),
        create_texture(scene, R8, 4, 5, 3, VK_IMAGE_LAYOUT_GENERAL)};
    Program program = create_program(scene, "sampled-combined.spv", 0, {combined_binding});
    const VkSampler sampler = create_sampler(model);
    Sets sets = allocate_sets(program.set_layout, 3);
    expect_clear();
    same_uv(scene, uv);
    for (int i = 0; i < 3; ++i) {
        write_image(sets.sets[i], 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            image_info(textures[i], sampler));
        expect(i, textures[i], model, uv);
    }
    shader_semantics(1);
    draw_sets(scene, program, sets.sets, 3);
    IMAGE(tolerance, label);
    vkDestroyDescriptorPool(device, sets.pool, nullptr);
    vkDestroySampler(device, sampler, nullptr);
    destroy_program(program);
    for (Texture &texture : textures) destroy_texture(texture);
}

static void test_nearest(Scene &scene)
{
    formats_with(scene, nearest_edge, full_uv, 0,
        "RGBA8, BGRA8 and R8 4x5 textures, nearest");
    std::printf("PASS nearest\n");
}

static void test_linear(Scene &scene)
{
    formats_with(scene, linear_edge, edge_uv, 1,
        "RGBA8, BGRA8 and R8 4x5 textures, linear, clamped at the left edge");
    std::printf("PASS linear\n");
}

static void test_address(Scene &scene)
{
    Texture texture = create_texture(scene, RGBA8, 4, 5, 4,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    Program program = create_program(scene, "sampled-combined.spv", 0, {combined_binding});
    for (const bool linear : {false, true}) {
        const struct { Wrap u, v; Border border; } cases[TILES] = {
            {WRAP_REPEAT, WRAP_REPEAT, BORDER_TRANSPARENT_BLACK},
            {WRAP_MIRROR, WRAP_MIRROR, BORDER_TRANSPARENT_BLACK},
            {WRAP_EDGE, WRAP_EDGE, BORDER_TRANSPARENT_BLACK},
            {WRAP_BORDER, WRAP_BORDER, BORDER_TRANSPARENT_BLACK},
            {WRAP_BORDER, WRAP_BORDER, BORDER_OPAQUE_BLACK},
            {WRAP_BORDER, WRAP_BORDER, BORDER_OPAQUE_WHITE},
            {WRAP_REPEAT, WRAP_BORDER, BORDER_OPAQUE_WHITE},
            {WRAP_MIRROR, WRAP_EDGE, BORDER_TRANSPARENT_BLACK}};
        Sets sets = allocate_sets(program.set_layout, TILES);
        std::vector<VkSampler> samplers;
        expect_clear();
        same_uv(scene, outside_uv);
        for (int i = 0; i < TILES; ++i) {
            const SamplerModel model{linear, linear, cases[i].u, cases[i].v, cases[i].border,
                0.0f, 0.25f, 0.0f};
            samplers.push_back(create_sampler(model));
            write_image(sets.sets[i], 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                image_info(texture, samplers.back()));
            expect(i, texture, model, outside_uv);
        }
        shader_semantics(1);
        draw_sets(scene, program, sets.sets, TILES);
        IMAGE(linear ? 1 : 0, linear ? "eight address mode pairs, linear"
            : "eight address mode pairs, nearest");
        vkDestroyDescriptorPool(device, sets.pool, nullptr);
        for (VkSampler sampler : samplers) vkDestroySampler(device, sampler, nullptr);
    }
    destroy_program(program);
    destroy_texture(texture);
    std::printf("PASS address\n");
}

// A 16x16 texture minified four times (level of detail 2): which filter each
// draw uses follows from the clamped level of detail.
static void test_filters(Scene &scene)
{
    Texture texture = create_texture(scene, RGBA8, 16, 16, 5,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    Program program = create_program(scene, "sampled-combined.spv", 0, {combined_binding});
    // Each range keeps nearest samples off texel boundaries and gives linear
    // samples weights in eighths that differ from the nearest result.
    // Four texels per pixel across, one down (level of detail 2).
    const Uv minified{1.0f / 64, 1.0f / 64, 3.0f + 1.0f / 64, 5.0f / 4 + 1.0f / 64};
    // Two texels per pixel across, one down (level of detail 1).
    const Uv half{1.0f / 64, 1.0f / 64, 1.5f + 1.0f / 64, 5.0f / 4 + 1.0f / 64};
    // Three quarters of a texel per pixel both ways (below level 0).
    const Uv magnified{0.0f, 0.0f, 0.5625f, 0.9375f};
    const struct { bool min_linear, mag_linear; float max_lod, bias; const Uv *uv; } cases[] = {
        {false, true, 1000.0f, 0.0f, &minified},  // minified: nearest (min)
        {true, false, 1000.0f, 0.0f, &minified},  // minified: linear (min)
        {true, false, 0.0f, 0.0f, &minified},     // LOD clamped to 0: nearest (mag)
        {true, false, 1000.0f, -2.0f, &half},     // biased to -1: nearest (mag)
        {false, true, 1000.0f, 0.0f, &magnified}, // magnified: linear (mag)
        {true, false, 1000.0f, 0.0f, &magnified}, // magnified: nearest (mag)
    };
    Sets sets = allocate_sets(program.set_layout, 6);
    std::vector<VkSampler> samplers;
    Uv ranges[TILES]{};
    expect_clear();
    for (int i = 0; i < 6; ++i) {
        const SamplerModel model{cases[i].min_linear, cases[i].mag_linear, WRAP_REPEAT,
            WRAP_REPEAT, BORDER_TRANSPARENT_BLACK, 0.0f, cases[i].max_lod, cases[i].bias};
        samplers.push_back(create_sampler(model));
        write_image(sets.sets[i], 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            image_info(texture, samplers.back()));
        ranges[i] = *cases[i].uv;
        expect(i, texture, model, ranges[i]);
    }
    write_vertices(scene, ranges);
    shader_semantics(1);
    draw_sets(scene, program, sets.sets, 6);
    IMAGE(1, "min and mag filters selected by the level of detail");
    vkDestroyDescriptorPool(device, sets.pool, nullptr);
    for (VkSampler sampler : samplers) vkDestroySampler(device, sampler, nullptr);
    destroy_program(program);
    destroy_texture(texture);
    std::printf("PASS filters\n");
}

static const std::vector<VkDescriptorSetLayoutBinding> separate_bindings(
    const VkSampler *immutable)
{
    return {{1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {3, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, immutable}};
}

static void expect_mix(int index, const Texture &first, const Texture &second,
    const SamplerModel &model, const Uv &uv)
{
    expect(index, first, model, uv);
    tiles[index].mode = 2;
    tiles[index].second = &second;
}

static void test_separate(Scene &scene)
{
    Texture a = create_texture(scene, RGBA8, 4, 5, 6, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    Texture b = create_texture(scene, BGRA8, 8, 3, 7, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    Program program = create_program(scene, "sampled-separate.spv", 0,
        separate_bindings(nullptr));
    const VkSampler nearest = create_sampler(nearest_edge);
    const VkSampler linear = create_sampler(linear_edge);
    Sets sets = allocate_sets(program.set_layout, 4);
    const Texture *pairs[4][2] = {{&a, &b}, {&b, &a}, {&a, &a}, {&a, &a}};
    expect_clear();
    Uv ranges[TILES];
    for (Uv &item : ranges) item = full_uv;
    ranges[3] = edge_uv; // exact linear weights on the 4x5 image
    write_vertices(scene, ranges);
    for (int i = 0; i < 4; ++i) {
        write_image(sets.sets[i], 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
            image_info(*pairs[i][0], VK_NULL_HANDLE));
        write_image(sets.sets[i], 2, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
            image_info(*pairs[i][1], VK_NULL_HANDLE));
        write_image(sets.sets[i], 3, VK_DESCRIPTOR_TYPE_SAMPLER,
            {i == 3 ? linear : nearest, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED});
        expect_mix(i, *pairs[i][0], *pairs[i][1], i == 3 ? linear_edge : nearest_edge,
            ranges[i]);
    }
    shader_semantics(2);
    draw_sets(scene, program, sets.sets, 4);
    IMAGE(1, "two sampled images and one sampler, including one image twice");
    vkDestroyDescriptorPool(device, sets.pool, nullptr);
    vkDestroySampler(device, linear, nullptr);
    vkDestroySampler(device, nearest, nullptr);
    destroy_program(program);
    destroy_texture(a);
    destroy_texture(b);
    std::printf("PASS separate\n");
}

static void test_immutable(Scene &scene)
{
    Texture texture = create_texture(scene, RGBA8, 4, 5, 8,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    const VkSampler linear = create_sampler(linear_edge);
    const VkSampler nearest = create_sampler(nearest_edge);
    // Combined: the descriptor write names another sampler, which is ignored.
    VkDescriptorSetLayoutBinding binding = combined_binding;
    binding.pImmutableSamplers = &linear;
    Program combined = create_program(scene, "sampled-combined.spv", 0, {binding});
    Sets combined_sets = allocate_sets(combined.set_layout, 1);
    write_image(combined_sets.sets[0], 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        image_info(texture, nearest));
    expect_clear();
    same_uv(scene, edge_uv);
    expect(0, texture, linear_edge, edge_uv);
    shader_semantics(1);
    draw_sets(scene, combined, combined_sets.sets, 1);
    IMAGE(1, "immutable combined sampler, the written sampler ignored");
    // Separate: the sampler binding is never written.
    Program separate = create_program(scene, "sampled-separate.spv", 0,
        separate_bindings(&linear));
    Sets separate_sets = allocate_sets(separate.set_layout, 1);
    write_image(separate_sets.sets[0], 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
        image_info(texture, VK_NULL_HANDLE));
    write_image(separate_sets.sets[0], 2, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
        image_info(texture, VK_NULL_HANDLE));
    expect_clear();
    expect_mix(0, texture, texture, linear_edge, edge_uv);
    shader_semantics(2);
    draw_sets(scene, separate, separate_sets.sets, 1);
    IMAGE(1, "immutable separate sampler, never written");
    vkDestroyDescriptorPool(device, separate_sets.pool, nullptr);
    vkDestroyDescriptorPool(device, combined_sets.pool, nullptr);
    destroy_program(separate);
    destroy_program(combined);
    vkDestroySampler(device, nearest, nullptr);
    vkDestroySampler(device, linear, nullptr);
    destroy_texture(texture);
    std::printf("PASS immutable\n");
}

// Descriptor updates between submissions, and texels the host rewrites.
static void test_update(Scene &scene)
{
    Texture a = create_texture(scene, RGBA8, 4, 5, 9, VK_IMAGE_LAYOUT_GENERAL);
    Texture b = create_texture(scene, RGBA8, 4, 5, 10, VK_IMAGE_LAYOUT_GENERAL);
    Program program = create_program(scene, "sampled-combined.spv", 0, {combined_binding});
    const VkSampler sampler = create_sampler(nearest_edge);
    Sets sets = allocate_sets(program.set_layout, 2);
    write_image(sets.sets[0], 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        image_info(a, sampler));
    expect_clear();
    same_uv(scene, full_uv);
    expect(0, a, nearest_edge, full_uv);
    shader_semantics(1);
    draw_sets(scene, program, sets.sets, 1);
    IMAGE(0, "image written by vkUpdateDescriptorSets");
    // The host rewrites the texels: the next submission reads them.
    write_texels(a, 11);
    draw_sets(scene, program, sets.sets, 1);
    IMAGE(0, "texels rewritten by the host between submissions");
    // An update template points the set at another image.
    VkDescriptorUpdateTemplateEntry entry{0, 0, 1,
        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8, 0};
    VkDescriptorUpdateTemplateCreateInfo info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO};
    info.descriptorUpdateEntryCount = 1;
    info.pDescriptorUpdateEntries = &entry;
    info.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET;
    info.descriptorSetLayout = program.set_layout;
    VkDescriptorUpdateTemplate update = VK_NULL_HANDLE;
    OK(vkCreateDescriptorUpdateTemplateKHR(device, &info, nullptr, &update));
    struct { uint64_t head; VkDescriptorImageInfo image; } data{0, image_info(b, sampler)};
    vkUpdateDescriptorSetWithTemplateKHR(device, sets.sets[0], update, &data);
    expect(0, b, nearest_edge, full_uv);
    draw_sets(scene, program, sets.sets, 1);
    IMAGE(0, "image replaced through an update template");
    // A descriptor copy carries the image to the second set.
    VkCopyDescriptorSet copy{VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET};
    copy.srcSet = sets.sets[0];
    copy.dstSet = sets.sets[1];
    copy.descriptorCount = 1;
    vkUpdateDescriptorSets(device, 0, nullptr, 1, &copy);
    expect_clear();
    expect(0, b, nearest_edge, full_uv);
    expect(1, b, nearest_edge, full_uv);
    draw_sets(scene, program, sets.sets, 2);
    IMAGE(0, "image copied between sets");
    vkDestroyDescriptorUpdateTemplateKHR(device, update, nullptr);
    vkDestroyDescriptorPool(device, sets.pool, nullptr);
    vkDestroySampler(device, sampler, nullptr);
    destroy_program(program);
    destroy_texture(a);
    destroy_texture(b);
    std::printf("PASS update\n");
}

static void image_transition(Scene &scene, const Texture &texture, VkImageLayout from,
    VkImageLayout to, VkPipelineStageFlags source_stage, VkAccessFlags written,
    VkPipelineStageFlags destination_stage, VkAccessFlags read)
{
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcAccessMask = written;
    barrier.dstAccessMask = read;
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = texture.image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(scene.cmd, source_stage, destination_stage, 0, 0, nullptr, 0,
        nullptr, 1, &barrier);
}

// Texels uploaded by vkCmdCopyBufferToImage in the command buffer that samples
// them, then replaced by a second upload and sampled again.
static void test_upload(Scene &scene)
{
    Texture texture = create_texture(scene, RGBA8, 5, 5, 0, VK_IMAGE_LAYOUT_UNDEFINED, false,
        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    texture.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    Program program = create_program(scene, "sampled-combined.spv", 0, {combined_binding});
    const VkSampler sampler = create_sampler(nearest_edge);
    Sets sets = allocate_sets(program.set_layout, 1);
    write_image(sets.sets[0], 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        image_info(texture, sampler));
    HostBuffer staging = create_buffer(5 * 5 * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    same_uv(scene, full_uv);
    shader_semantics(1);
    for (int round = 0; round < 2; ++round) {
        texture.texels = texel_rows(RGBA8, 5, 5, 12 + round);
        std::memcpy(staging.mapped, texture.texels.data(), texture.texels.size());
        begin_commands(scene);
        image_transition(scene, texture, round ?
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {5, 5, 1};
        vkCmdCopyBufferToImage(scene.cmd, staging.buffer, texture.image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        image_transition(scene, texture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_ACCESS_SHADER_READ_BIT);
        expect_clear();
        expect(0, texture, nearest_edge, full_uv);
        begin_pass(scene);
        bind_program(scene, program);
        bind_set(scene, program, sets.sets[0]);
        draw_tile(scene, 0);
        end_pass_and_commands(scene);
        submit(scene);
        IMAGE(0, round ? "a second upload replaces the sampled texels"
            : "uploaded texels sampled in the same command buffer");
    }
    destroy_buffer(staging);
    vkDestroyDescriptorPool(device, sets.pool, nullptr);
    vkDestroySampler(device, sampler, nullptr);
    destroy_program(program);
    destroy_texture(texture);
    std::printf("PASS upload\n");
}

static void check_expanded_blit(Scene &scene, const Program &program, VkDescriptorSet set,
    VkSampler sampler, Texture &source)
{
    const auto blit = reinterpret_cast<PFN_vkCmdBlitImage>(vkGetDeviceProcAddr(device, "vkCmdBlitImage"));
    CHECK(blit);
    constexpr VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    const uint32_t width = source.width * 2, height = source.height * 2;
    VkFormatProperties properties{};
    vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM, &properties);
    CHECK(properties.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT);
    VkImageFormatProperties limits{};
    OK(vkGetPhysicalDeviceImageFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM,
        VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, usage, 0, &limits));
    CHECK(limits.maxExtent.width >= width && limits.maxExtent.height >= height &&
        limits.maxExtent.depth >= 1 && limits.maxMipLevels >= 1 &&
        limits.maxArrayLayers >= 1 && (limits.sampleCounts & VK_SAMPLE_COUNT_1_BIT));
    Texture result = create_texture(scene, RGBA8, width, height, 0,
        VK_IMAGE_LAYOUT_UNDEFINED, false, usage, VK_IMAGE_TILING_OPTIMAL);
    result.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    result.texels.resize(size_t{width} * height * 4);
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            float channels[4]{};
            sample(source.source(), linear_edge, (x + 0.5f) / width, (y + 0.5f) / height, 0.5f, channels);
            for (unsigned c = 0; c < 4; ++c)
                result.texels[(size_t{y} * width + x) * 4 + c] = unorm8(channels[c]);
        }
    }
    same_uv(scene, edge_uv);
    write_image(set, 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, image_info(result, sampler));
    begin_commands(scene);
    image_transition(scene, source, source.layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    image_transition(scene, result, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    VkImageBlit region{};
    region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.srcOffsets[1] = {int32_t(source.width), int32_t(source.height), 1};
    region.dstOffsets[1] = {int32_t(width), int32_t(height), 1};
    blit(scene.cmd, source.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        result.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region, VK_FILTER_LINEAR);
    image_transition(scene, result, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, result.layout,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    expect_clear();
    expect(0, result, nearest_edge, edge_uv);
    begin_pass(scene);
    bind_program(scene, program);
    bind_set(scene, program, set);
    draw_tile(scene, 0);
    end_pass_and_commands(scene);
    submit(scene);
    IMAGE(1, "expanded format linear blit");
    std::printf("EXPANDED_BLIT format=%d PASS\n", vk_format(source.format));
    destroy_texture(result);
}

static void test_optimal_upload(Scene &scene)
{
    const uint32_t width = integer_profile ? 11 : 17, height = integer_profile ? 19 : 9;
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
        (expanded_profile ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0);
    shader_semantics(1);
    const std::vector<Format> formats = packed_float_profile ? std::vector<Format>{RGB11F, RGB9E5} :
        integer_profile ?
        std::vector<Format>{R8_UINT, R8_SINT, R8G8_UINT, R8G8_SINT,
            R8G8B8A8_UINT, R8G8B8A8_SINT, A8B8G8R8_UINT_PACK32, A8B8G8R8_SINT_PACK32,
            A2B10G10R10_UINT_PACK32, R16_UINT, R16_SINT, R16G16_UINT,
            R16G16_SINT, R16G16B16A16_UINT, R16G16B16A16_SINT, R32_UINT,
            R32_SINT, R32G32_UINT, R32G32_SINT, R32G32B32A32_UINT,
            R32G32B32A32_SINT} :
        float_profile ?
        std::vector<Format>{R16F, R16G16F, R16G16B16A16F, R32F, R32G32F, R32G32B32A32F} :
        expanded_profile ?
        std::vector<Format>{BGRA4444, RGB565, ARGB1555, R8S, RG8, RG8S, RGBA8S, RGBA8SRGB,
            BGRA8SRGB, ABGR8, ABGR8S, ABGR8SRGB, RGB10A2} : std::vector<Format>{RGBA8, BGRA8, R8};
    for (Format format : formats) {
        const auto model = texel_model(format);
        Program program = create_program(scene, !model.integer ? "sampled-combined.spv" :
            model.signed_integer ? "sampled-sint.spv" : "sampled-uint.spv", 0, {combined_binding});
        Sets sets = allocate_sets(program.set_layout, 1);
        const VkSampler samplers[] = {create_sampler(nearest_edge), create_sampler(linear_edge)};
        VkFormatProperties props{};
        vkGetPhysicalDeviceFormatProperties(physical, vk_format(format), &props);
        constexpr VkFormatFeatureFlags sampled = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
            VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        const bool linear = !model.snorm && !model.integer &&
            (!model.float_components || model.bytes / model.float_components == 2);
        CHECK((props.optimalTilingFeatures & sampled) == sampled);
        CHECK(bool(props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) ==
            linear);
        if (expanded_profile) CHECK(props.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT);
        VkImageFormatProperties limits{};
        OK(vkGetPhysicalDeviceImageFormatProperties(physical, vk_format(format),
            VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, usage, 0, &limits));
        CHECK(limits.maxExtent.width >= width && limits.maxExtent.height >= height &&
            limits.maxExtent.depth >= 1 && limits.maxMipLevels >= 1 &&
            limits.maxArrayLayers >= 1 && (limits.sampleCounts & VK_SAMPLE_COUNT_1_BIT));
        if (integer_profile)
            CHECK(limits.sampleCounts == VK_SAMPLE_COUNT_1_BIT);
        Texture texture = create_texture(scene, format, width, height, 0,
            VK_IMAGE_LAYOUT_UNDEFINED, false, usage, VK_IMAGE_TILING_OPTIMAL);
        texture.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        HostBuffer staging = create_buffer(width * height * texel_bytes(format),
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        for (unsigned round = 0; round < (linear ? 2u : 1u); ++round) {
            const auto &model = round ? linear_edge : nearest_edge;
            const auto &uv = round ? edge_uv : full_uv;
            same_uv(scene, uv);
            write_image(sets.sets[0], 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                image_info(texture, samplers[round]));
            texture.texels = texel_rows(format, width, height, 7 + round);
            std::memcpy(staging.mapped, texture.texels.data(), texture.texels.size());
            begin_commands(scene);
            image_transition(scene, texture, round ? texture.layout : VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                round ? VK_ACCESS_SHADER_READ_BIT : 0, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT);
            VkBufferImageCopy copy{};
            copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.imageExtent = {width, height, 1};
            vkCmdCopyBufferToImage(scene.cmd, staging.buffer, texture.image,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
            image_transition(scene, texture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, texture.layout,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
            expect_clear();
            expect(0, texture, model, uv);
            begin_pass(scene);
            bind_program(scene, program);
            bind_set(scene, program, sets.sets[0]);
            draw_tile(scene, 0);
            end_pass_and_commands(scene);
            submit(scene);
            IMAGE(round || (expanded_profile && !integer_profile && format != RGB565) ? 1 : 0,
                "block-linear upload and fragment sampling");
            std::printf("OPTIMAL_SAMPLE format=%d filter=%s PASS\n", vk_format(format),
                round ? "linear" : "nearest");
        }
        if (expanded_profile && linear)
            check_expanded_blit(scene, program, sets.sets[0], samplers[0], texture);
        destroy_buffer(staging);
        destroy_texture(texture);
        for (VkSampler sampler : samplers) vkDestroySampler(device, sampler, nullptr);
        vkDestroyDescriptorPool(device, sets.pool, nullptr);
        destroy_program(program);
    }
    std::puts("PASS optimal-upload");
}

static void test_subtexel_precision(Scene &scene)
{
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical, &properties);
    VkPhysicalDeviceProperties2KHR query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2_KHR};
    vkGetPhysicalDeviceProperties2KHR(physical, &query);
    CHECK(properties.limits.subTexelPrecisionBits >= 4 &&
        properties.limits.subTexelPrecisionBits == query.properties.limits.subTexelPrecisionBits);

    constexpr VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT |
        VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkFormatProperties format{};
    vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM, &format);
    constexpr VkFormatFeatureFlags required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    CHECK((format.optimalTilingFeatures & required) == required);
    VkImageFormatProperties limits{};
    OK(vkGetPhysicalDeviceImageFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM,
        VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, usage, 0, &limits));
    CHECK(limits.maxExtent.width >= 2 && limits.maxExtent.height >= 2 &&
        limits.maxExtent.depth >= 1 && limits.maxMipLevels >= 1 &&
        limits.maxArrayLayers >= 1 && (limits.sampleCounts & VK_SAMPLE_COUNT_1_BIT));
    Texture texture = create_texture(scene, RGBA8, 2, 2, 0, VK_IMAGE_LAYOUT_UNDEFINED,
        false, usage, VK_IMAGE_TILING_OPTIMAL);
    texture.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    // R measures horizontal phase and G measures vertical phase. B is the
    // checkerboard term, making the comparison sensitive to both weights.
    texture.texels = {0,0,0,255, 255,0,255,255, 0,255,255,255, 255,255,0,255};
    HostBuffer staging = create_buffer(texture.texels.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    std::memcpy(staging.mapped, texture.texels.data(), texture.texels.size());
    Program program = create_program(scene, "sampled-combined.spv", 0, {combined_binding});
    Sets sets = allocate_sets(program.set_layout, 1);
    const VkSampler sampler = create_sampler(linear_edge);
    write_image(sets.sets[0], 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        image_info(texture, sampler));

    // Two tiles cover horizontal phases 0..11 and 4..15. The first sixteen
    // rows in each tile cover all vertical phases at exactly 1/16 spacing.
    Uv ranges[TILES]{};
    constexpr float origin = (0.5f - 0.5f / 16) / 2;
    for (int tile = 0; tile < 2; ++tile) {
        const float horizontal = origin + tile * 4.0f / 32;
        ranges[tile] = {horizontal, origin, horizontal + TILE_WIDTH / 32.0f,
            origin + TILE_HEIGHT / 32.0f};
    }
    write_vertices(scene, ranges);
    expect_clear();
    for (int tile = 0; tile < 2; ++tile) expect(tile, texture, linear_edge, ranges[tile]);
    shader_semantics(1);
    begin_commands(scene);
    image_transition(scene, texture, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {2, 2, 1};
    vkCmdCopyBufferToImage(scene.cmd, staging.buffer, texture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    image_transition(scene, texture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, texture.layout,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    begin_pass(scene);
    bind_program(scene, program);
    bind_set(scene, program, sets.sets[0]);
    for (unsigned tile = 0; tile < 2; ++tile) draw_tile(scene, tile);
    end_pass_and_commands(scene);
    submit(scene);
    IMAGE(1, "all 256 combinations of four-bit bilinear phase");
    vkDestroySampler(device, sampler, nullptr);
    vkDestroyDescriptorPool(device, sets.pool, nullptr);
    destroy_program(program);
    destroy_buffer(staging);
    destroy_texture(texture);
    std::puts("PASS subtexel-precision");
}

static const float tints[3][4] = {{1.0f, 0.5f, 0.25f, 1.0f}, {0.0f, 1.0f, 1.0f, 0.5f},
    {1.0f, 1.0f, 1.0f, 1.0f}};

static HostBuffer create_tints()
{
    HostBuffer out = create_buffer(256 * 3, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    for (int i = 0; i < 3; ++i) std::memcpy(out.mapped + 256 * i, tints[i], 16);
    return out;
}

static void expect_tinted(int index, const Texture &texture, const SamplerModel &model,
    const Uv &uv, int tint)
{
    expect(index, texture, model, uv);
    tiles[index].mode = 3;
    std::memcpy(tiles[index].tint, tints[tint], 16);
}

static const std::vector<VkDescriptorSetLayoutBinding> tint_bindings(const VkSampler *immutable)
{
    VkDescriptorSetLayoutBinding image = combined_binding;
    image.pImmutableSamplers = immutable;
    return {image, {4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
        nullptr}};
}

static void test_tint(Scene &scene)
{
    Texture texture = create_texture(scene, RGBA8, 4, 5, 14,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    HostBuffer colors = create_tints();
    Program program = create_program(scene, "sampled-tint.spv", 0, tint_bindings(nullptr));
    const VkSampler sampler = create_sampler(nearest_edge);
    Sets sets = allocate_sets(program.set_layout, 3);
    expect_clear();
    same_uv(scene, full_uv);
    for (int i = 0; i < 3; ++i) {
        write_image(sets.sets[i], 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            image_info(texture, sampler));
        write_uniform(sets.sets[i], 4, {colors.buffer, 256u * i, 16});
        expect_tinted(i, texture, nearest_edge, full_uv, i);
    }
    shader_semantics(3);
    draw_sets(scene, program, sets.sets, 3);
    IMAGE(1, "a texture times a uniform color from the same set");
    vkDestroyDescriptorPool(device, sets.pool, nullptr);
    vkDestroySampler(device, sampler, nullptr);
    destroy_program(program);
    destroy_buffer(colors);
    destroy_texture(texture);
    std::printf("PASS tint\n");
}

static void push_image(Scene &scene, const Program &program, uint32_t binding,
    VkDescriptorImageInfo info,
    VkDescriptorType type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)
{
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstBinding = binding;
    write.descriptorCount = 1;
    write.descriptorType = type;
    write.pImageInfo = &info;
    vkCmdPushDescriptorSetKHR(scene.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, program.layout, 0,
        1, &write);
    std::memset(&info, 0xee, sizeof(info));
}

static void push_tint(Scene &scene, const Program &program, const HostBuffer &colors, int tint)
{
    const VkDescriptorBufferInfo info{colors.buffer, 256u * tint, 16};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstBinding = 4;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    write.pBufferInfo = &info;
    vkCmdPushDescriptorSetKHR(scene.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, program.layout, 0,
        1, &write);
}

static void test_push(Scene &scene)
{
    Texture a = create_texture(scene, RGBA8, 4, 5, 15, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    Texture b = create_texture(scene, R8, 4, 5, 16, VK_IMAGE_LAYOUT_GENERAL);
    Program program = create_program(scene, "sampled-combined.spv",
        VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT, {combined_binding});
    const VkSampler nearest = create_sampler(nearest_edge);
    const VkSampler linear = create_sampler(linear_edge);
    const VkDescriptorUpdateTemplateEntry entry{0, 0, 1,
        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8, 0};
    VkDescriptorUpdateTemplateCreateInfo info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO};
    info.descriptorUpdateEntryCount = 1;
    info.pDescriptorUpdateEntries = &entry;
    info.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_PUSH_DESCRIPTORS_KHR;
    info.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    info.pipelineLayout = program.layout;
    VkDescriptorUpdateTemplate update = VK_NULL_HANDLE;
    OK(vkCreateDescriptorUpdateTemplateKHR(device, &info, nullptr, &update));
    expect_clear();
    same_uv(scene, edge_uv);
    shader_semantics(1);
    begin_commands(scene);
    begin_pass(scene);
    bind_program(scene, program);
    push_image(scene, program, 0, image_info(a, nearest));
    draw_tile(scene, 0);
    expect(0, a, nearest_edge, edge_uv);
    push_image(scene, program, 0, image_info(b, linear));
    draw_tile(scene, 1);
    expect(1, b, linear_edge, edge_uv);
    struct { uint64_t head; VkDescriptorImageInfo image; } data{0, image_info(a, linear)};
    vkCmdPushDescriptorSetWithTemplateKHR(scene.cmd, update, program.layout, 0, &data);
    std::memset(&data, 0xee, sizeof(data));
    draw_tile(scene, 2);
    expect(2, a, linear_edge, edge_uv);
    push_image(scene, program, 0, image_info(b, nearest));
    draw_tile(scene, 3);
    expect(3, b, nearest_edge, edge_uv);
    end_pass_and_commands(scene);
    submit(scene);
    IMAGE(1, "images and samplers pushed per draw, with and without a template");
    vkDestroyDescriptorUpdateTemplateKHR(device, update, nullptr);
    vkDestroySampler(device, linear, nullptr);
    vkDestroySampler(device, nearest, nullptr);
    destroy_program(program);
    destroy_texture(a);
    destroy_texture(b);
    std::printf("PASS push\n");
}

// Partial pushes on a layout with an immutable sampler: each push of one binding
// keeps what the earlier ones wrote to the other.
static void test_push_immutable(Scene &scene)
{
    Texture a = create_texture(scene, RGBA8, 4, 5, 17, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    Texture b = create_texture(scene, BGRA8, 4, 5, 18, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    HostBuffer colors = create_tints();
    const VkSampler linear = create_sampler(linear_edge);
    const VkSampler nearest = create_sampler(nearest_edge);
    Program program = create_program(scene, "sampled-tint.spv",
        VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT, tint_bindings(&linear));
    expect_clear();
    same_uv(scene, edge_uv);
    shader_semantics(3);
    begin_commands(scene);
    begin_pass(scene);
    bind_program(scene, program);
    // The written sampler is ignored in favour of the immutable one.
    push_image(scene, program, 0, image_info(a, nearest));
    push_tint(scene, program, colors, 0); // keeps the image
    draw_tile(scene, 0);
    expect_tinted(0, a, linear_edge, edge_uv, 0);
    push_tint(scene, program, colors, 1); // keeps the image
    draw_tile(scene, 1);
    expect_tinted(1, a, linear_edge, edge_uv, 1);
    push_image(scene, program, 0, image_info(b, nearest)); // keeps the tint
    draw_tile(scene, 2);
    expect_tinted(2, b, linear_edge, edge_uv, 1);
    push_tint(scene, program, colors, 2);
    draw_tile(scene, 3);
    expect_tinted(3, b, linear_edge, edge_uv, 2);
    end_pass_and_commands(scene);
    submit(scene);
    IMAGE(1, "partial pushes keep the other binding beside an immutable sampler");
    // A separate immutable sampler that no push ever writes, beside two images
    // pushed one at a time.
    Program separate = create_program(scene, "sampled-separate.spv",
        VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT, separate_bindings(&linear));
    expect_clear();
    shader_semantics(2);
    begin_commands(scene);
    begin_pass(scene);
    bind_program(scene, separate);
    const auto push_sampled = [&](uint32_t binding, const Texture &texture) {
        push_image(scene, separate, binding, image_info(texture, VK_NULL_HANDLE),
            VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);
    };
    push_sampled(1, a);
    push_sampled(2, b);
    draw_tile(scene, 0);
    expect_mix(0, a, b, linear_edge, edge_uv);
    push_sampled(1, b); // keeps the second image
    draw_tile(scene, 1);
    expect_mix(1, b, b, linear_edge, edge_uv);
    push_sampled(2, a); // keeps the first image
    draw_tile(scene, 2);
    expect_mix(2, b, a, linear_edge, edge_uv);
    end_pass_and_commands(scene);
    submit(scene);
    IMAGE(1, "an immutable separate sampler never pushed, images pushed one at a time");
    destroy_program(separate);
    destroy_program(program);
    vkDestroySampler(device, nearest, nullptr);
    vkDestroySampler(device, linear, nullptr);
    destroy_buffer(colors);
    destroy_texture(a);
    destroy_texture(b);
    std::printf("PASS push-immutable\n");
}

// ---------------------------------------------------------------------------
// Uniform texel buffers.

// What a texel group relies on, as the driver reports it.
static void check_texel_support(VkFormat format, VkDeviceSize offset, uint64_t elements)
{
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical, &properties);
    const VkPhysicalDeviceLimits &l = properties.limits;
    CHECK(l.maxTexelBufferElements >= 65536 && elements <= l.maxTexelBufferElements);
    CHECK(l.minTexelBufferOffsetAlignment && offset % l.minTexelBufferOffsetAlignment == 0);
    VkFormatProperties features{};
    vkGetPhysicalDeviceFormatProperties(physical, format, &features);
    CHECK(features.bufferFeatures & VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT);
}

// Element i, channel c of a texel buffer holds a value that also depends on
// `scale`, so that contents and neighbours differ. Floats hold value / 255.
static void fill_texels(uint8_t *bytes, VkFormat format, uint64_t elements, int scale)
{
    const uint32_t channels = format == VK_FORMAT_R8_UNORM ||
        format == VK_FORMAT_R32_SFLOAT ? 1 : 4;
    const bool floats = format == VK_FORMAT_R32_SFLOAT ||
        format == VK_FORMAT_R32G32B32A32_SFLOAT;
    for (uint64_t i = 0; i < elements; ++i)
        for (uint32_t c = 0; c < channels; ++c) {
            const uint8_t value = static_cast<uint8_t>((i * 7 + c * 53 + scale * 11) % 251);
            if (floats) {
                const float real = value / 255.0f;
                std::memcpy(bytes + (i * channels + c) * 4, &real, 4);
            } else {
                bytes[i * channels + c] = value;
            }
        }
}

static VkBufferView create_buffer_view(const HostBuffer &buffer, VkFormat format,
    VkDeviceSize offset, VkDeviceSize range,
    const VkAllocationCallbacks *allocator = nullptr)
{
    VkBufferViewCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO};
    info.buffer = buffer.buffer;
    info.format = format;
    info.offset = offset;
    info.range = range;
    VkBufferView out = VK_NULL_HANDLE;
    OK(vkCreateBufferView(device, &info, allocator, &out));
    CHECK(out);
    return out;
}

static void write_texel_view(VkDescriptorSet set, VkBufferView view)
{
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set;
    write.dstBinding = 0;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
    write.pTexelBufferView = &view;
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
}

static const std::vector<VkDescriptorSetLayoutBinding> texel_bindings{
    {0, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
    {4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};

// A uniform buffer of one float per 256-byte slot: each tile's first element.
static HostBuffer create_bases(const std::vector<int32_t> &bases)
{
    HostBuffer out = create_buffer(256 * bases.size(), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    for (size_t i = 0; i < bases.size(); ++i) {
        const float base = static_cast<float>(bases[i]);
        std::memcpy(out.mapped + 256 * i, &base, 4);
    }
    return out;
}

// Over a 12x20 tile these coordinates truncate to x = 0..11 and y = 0..19.
static const Uv texel_uv{0.0f, 0.0f, 12.0f, 20.0f};
enum { TILE_TEXELS = TILE_WIDTH * TILE_HEIGHT };

static void expect_texels(int index, VkFormat format, const uint8_t *view_bytes, int32_t base)
{
    Tile &tile = tiles[index];
    tile = Tile{};
    tile.lit = true;
    tile.uv = texel_uv;
    tile.mode = 5;
    tile.texel_format = format;
    tile.texel_bytes_at = view_bytes;
    tile.texel_base = base;
}

// Every format, 240 consecutive texels per tile.
static void test_texel_formats(Scene &scene)
{
    const VkFormat formats[5] = {VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8B8A8_UNORM,
        VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT};
    HostBuffer buffers[5];
    VkBufferView views[5];
    Program program = create_program(scene, "sampled-texel.spv", 0, texel_bindings);
    Sets sets = allocate_sets(program.set_layout, 5);
    HostBuffer bases = create_bases({0});
    expect_clear();
    same_uv(scene, texel_uv);
    for (int i = 0; i < 5; ++i) {
        check_texel_support(formats[i], 0, TILE_TEXELS);
        const VkDeviceSize size = VkDeviceSize{TILE_TEXELS} * element_bytes(formats[i]);
        buffers[i] = create_buffer(size, VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT);
        fill_texels(buffers[i].mapped, formats[i], TILE_TEXELS, i + 1);
        views[i] = create_buffer_view(buffers[i], formats[i], 0, VK_WHOLE_SIZE);
        write_texel_view(sets.sets[i], views[i]);
        write_uniform(sets.sets[i], 4, {bases.buffer, 0, 4});
        expect_texels(i, formats[i], buffers[i].mapped, 0);
    }
    shader_semantics(5);
    draw_sets(scene, program, sets.sets, 5);
    IMAGE(0, "240 texels each of R8, RGBA8, BGRA8, R32F and RGBA32F");
    vkDestroyDescriptorPool(device, sets.pool, nullptr);
    destroy_program(program);
    for (int i = 0; i < 5; ++i) {
        vkDestroyBufferView(device, views[i], nullptr);
        destroy_buffer(buffers[i]);
    }
    destroy_buffer(bases);
    std::printf("PASS texel-formats\n");
}

// Values that need each format's sign, width and channel order: integers reach
// the top of 16 and 32 bits, signed ones their most negative values.
static void fill_family_texels(uint8_t *bytes, const TexelFormat &f, uint32_t elements,
    uint32_t seed)
{
    const uint32_t size = element_bytes(f.format);
    std::memset(bytes, 0, size_t{size} * elements);
    for (uint32_t i = 0; i < elements; ++i)
        for (int c = 0; c < f.channels; ++c) {
            const uint32_t bits = f.bits[c], k = (i * 7 + c * 53 + seed * 11) % 256;
            uint32_t raw = 0;
            switch (f.kind) {
            case UNORM:
                raw = bits == 8 ? k % 251 : bits == 10 ? (i * 29 + c * 211 + seed) % 1024
                    : i % 4;
                break;
            case SNORM: raw = k; break; // every byte, -128 to 127
            case UINTEGER:
                raw = bits == 8 ? k : bits == 16 ? 0xff00u + k :
                    bits == 32 ? 0x80000000u + 256 * k : bits == 10 ? 768 + k : i % 4;
                break;
            case SINTEGER: // the most negative values of the width
                raw = bits == 8 ? (k + 128) % 256 : bits == 16 ? 0x8000u + k :
                    0x80000000u + 256 * k;
                break;
            case SFLOAT: { // (k - 128) / 128
                const float value = (static_cast<int>(k) - 128) / 128.0f;
                std::memcpy(&raw, &value, 4);
                if (bits == 16) {
                    const uint32_t magnitude = raw & 0x7fffffffu;
                    raw = (raw >> 16 & 0x8000u) | (magnitude ?
                        ((magnitude >> 23) - 112) << 10 | (magnitude >> 13 & 0x3ffu) : 0u);
                }
                break;
            }
            case UFLOAT: { // k / 64 or k / 32, up to one
                const uint32_t mantissa = bits - 5;
                const float value = static_cast<float>(k % ((1u << mantissa) + 1)) /
                    static_cast<float>(1u << mantissa);
                uint32_t word;
                std::memcpy(&word, &value, 4);
                raw = word ? ((word >> 23) - 112) << mantissa |
                    (word >> (23 - mantissa) & ((1u << mantissa) - 1)) : 0u;
                break;
            }
            }
            write_bits(bytes + size_t{i} * size, channel_offset(f, c), bits, raw);
        }
}

// How a family's shader shows those values in an 8-bit target. A channel the
// format lacks reads (0, 0, 0, 1) and is shown a quarter as bright, so that an
// integer one differs from the bits of a float one.
static void family_transform(const TexelFormat &f, float (&bias)[4], float (&scale)[4],
    int &tolerance)
{
    tolerance = f.kind == UINTEGER || f.kind == SINTEGER ||
        (f.kind == UNORM && f.bits[0] == 8) ? 0 : 1;
    for (int c = 0; c < 4; ++c) {
        const uint32_t bits = f.bits[c];
        bias[c] = 0.0f;
        scale[c] = 0.25f;
        if (c >= f.channels) continue;
        scale[c] = 1.0f;
        if (f.kind == SNORM || f.kind == SFLOAT) {
            bias[c] = 1.0f;
            scale[c] = 0.5f;
        } else if (f.kind == UINTEGER) {
            bias[c] = bits == 16 ? -65280.0f : bits == 32 ? -2147483648.0f :
                bits == 10 ? -768.0f : 0.0f;
            scale[c] = bits == 32 ? 1.0f / 65280 : bits == 2 ? 0.2f : 1.0f / 255;
        } else if (f.kind == SINTEGER) {
            bias[c] = bits == 8 ? 128.0f : bits == 16 ? 32768.0f : 2147483648.0f;
            scale[c] = bits == 32 ? 1.0f / 65280 : 1.0f / 255;
        }
    }
}

// Every required uniform texel buffer format, 240 texels each, through the
// shader of its numeric class.
static void test_texel_families(Scene &scene)
{
    unsigned covered = 0;
    for (int family = 0; family < 3; ++family) {
        const char *const shader[3] = {"sampled-texel-float.spv", "sampled-texel-uint.spv",
            "sampled-texel-sint.spv"};
        std::vector<const TexelFormat *> formats;
        for (const TexelFormat &f : texel_formats)
            if ((f.kind == UINTEGER ? 1 : f.kind == SINTEGER ? 2 : 0) == family)
                formats.push_back(&f);
        Program program = create_program(scene, shader[family], 0, texel_bindings);
        shader_semantics(7 + family);
        for (size_t first = 0; first < formats.size(); first += TILES) {
            const int count = static_cast<int>(std::min<size_t>(TILES, formats.size() - first));
            HostBuffer buffers[TILES], parameters = create_buffer(256 * TILES,
                VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
            VkBufferView views[TILES];
            Sets sets = allocate_sets(program.set_layout, count);
            std::string label;
            expect_clear();
            same_uv(scene, texel_uv);
            for (int i = 0; i < count; ++i) {
                const TexelFormat &f = *formats[first + i];
                check_texel_support(f.format, 0, TILE_TEXELS);
                const VkDeviceSize size = VkDeviceSize{TILE_TEXELS} * element_bytes(f.format);
                buffers[i] = create_buffer(size, VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT);
                fill_family_texels(buffers[i].mapped, f, TILE_TEXELS, covered + 60);
                views[i] = create_buffer_view(buffers[i], f.format, 0, VK_WHOLE_SIZE);
                Tile &tile = tiles[i];
                expect_texels(i, f.format, buffers[i].mapped, 0);
                tile.mode = 7;
                family_transform(f, tile.bias, tile.scale, tile.tolerance);
                // The block: the first element, then bias and scale at 16 and 32.
                std::memset(parameters.mapped + 256 * i, 0, 48);
                std::memcpy(parameters.mapped + 256 * i + 16, tile.bias, 16);
                std::memcpy(parameters.mapped + 256 * i + 32, tile.scale, 16);
                write_texel_view(sets.sets[i], views[i]);
                write_uniform(sets.sets[i], 4, {parameters.buffer, 256u * i, 48});
                label += (i ? " " : "") + std::string(f.name);
                ++covered;
            }
            draw_sets(scene, program, sets.sets, count);
            IMAGE(0, label.c_str());
            vkDestroyDescriptorPool(device, sets.pool, nullptr);
            for (int i = 0; i < count; ++i) {
                vkDestroyBufferView(device, views[i], nullptr);
                destroy_buffer(buffers[i]);
            }
            destroy_buffer(parameters);
        }
        destroy_program(program);
    }
    CHECK(covered == 38);
    std::printf("PASS texel-families (%u formats)\n", covered);
}

// View offsets, explicit and whole ranges, and the last element a view of
// maxTexelBufferElements can address.
static void test_texel_views(Scene &scene)
{
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical, &properties);
    const uint32_t most = 65536;
    check_texel_support(VK_FORMAT_R8_UNORM, 16, most);
    check_texel_support(VK_FORMAT_R8G8B8A8_UNORM, 64, TILE_TEXELS);
    check_texel_support(VK_FORMAT_R32G32B32A32_SFLOAT, 32, TILE_TEXELS);
    HostBuffer bytes = create_buffer(16 + most, VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT);
    fill_texels(bytes.mapped, VK_FORMAT_R8_UNORM, 16 + most, 7);
    HostBuffer color = create_buffer(4096, VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT);
    fill_texels(color.mapped, VK_FORMAT_R8G8B8A8_UNORM, 1024, 8);
    // Eight bytes past the last whole 16-byte texel.
    HostBuffer wide = create_buffer(32 + 16 * TILE_TEXELS + 8,
        VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT);
    fill_texels(wide.mapped + 32, VK_FORMAT_R32G32B32A32_SFLOAT, TILE_TEXELS, 9);
    const VkBufferView views[4] = {
        // 65536 texels from byte 16 to the end.
        create_buffer_view(bytes, VK_FORMAT_R8_UNORM, 16, VK_WHOLE_SIZE),
        // The same buffer from its start, an explicit range.
        create_buffer_view(bytes, VK_FORMAT_R8_UNORM, 0, 4096),
        create_buffer_view(color, VK_FORMAT_R8G8B8A8_UNORM, 64, 4 * TILE_TEXELS),
        // VK_WHOLE_SIZE leaves the partial texel out.
        create_buffer_view(wide, VK_FORMAT_R32G32B32A32_SFLOAT, 32, VK_WHOLE_SIZE)};
    HostBuffer bases = create_bases({0, int32_t(most - TILE_TEXELS), 100, 3856});
    Program program = create_program(scene, "sampled-texel.spv", 0, texel_bindings);
    Sets sets = allocate_sets(program.set_layout, 6);
    const struct { int view; uint32_t slot; int32_t base; VkFormat format;
        const uint8_t *at; } cases[6] = {
        {0, 0, 0, VK_FORMAT_R8_UNORM, bytes.mapped + 16},
        // Elements 65296..65535: the last texel the limit allows.
        {0, 1, int32_t(most - TILE_TEXELS), VK_FORMAT_R8_UNORM, bytes.mapped + 16},
        {1, 2, 100, VK_FORMAT_R8_UNORM, bytes.mapped},
        // The last texels of the 4096-byte range.
        {1, 3, 3856, VK_FORMAT_R8_UNORM, bytes.mapped},
        {2, 0, 0, VK_FORMAT_R8G8B8A8_UNORM, color.mapped + 64},
        {3, 0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, wide.mapped + 32}};
    expect_clear();
    same_uv(scene, texel_uv);
    for (int i = 0; i < 6; ++i) {
        write_texel_view(sets.sets[i], views[cases[i].view]);
        write_uniform(sets.sets[i], 4, {bases.buffer, 256u * cases[i].slot, 4});
        expect_texels(i, cases[i].format, cases[i].at, cases[i].base);
    }
    shader_semantics(5);
    draw_sets(scene, program, sets.sets, 6);
    IMAGE(0, "view offsets and ranges, up to element 65535");
    vkDestroyDescriptorPool(device, sets.pool, nullptr);
    destroy_program(program);
    for (VkBufferView view : views) vkDestroyBufferView(device, view, nullptr);
    destroy_buffer(bytes);
    destroy_buffer(color);
    destroy_buffer(wide);
    destroy_buffer(bases);
    std::printf("PASS texel-views\n");
}

// Host rewrites, an update template, a descriptor copy and push descriptors.
static void test_texel_update(Scene &scene)
{
    check_texel_support(VK_FORMAT_R8G8B8A8_UNORM, 0, TILE_TEXELS);
    check_texel_support(VK_FORMAT_R32_SFLOAT, 0, TILE_TEXELS);
    HostBuffer a = create_buffer(4 * TILE_TEXELS, VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT);
    HostBuffer b = create_buffer(4 * TILE_TEXELS, VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT);
    fill_texels(a.mapped, VK_FORMAT_R8G8B8A8_UNORM, TILE_TEXELS, 20);
    fill_texels(b.mapped, VK_FORMAT_R32_SFLOAT, TILE_TEXELS, 21);
    const VkBufferView first = create_buffer_view(a, VK_FORMAT_R8G8B8A8_UNORM, 0,
        VK_WHOLE_SIZE);
    const VkBufferView second = create_buffer_view(b, VK_FORMAT_R32_SFLOAT, 0, VK_WHOLE_SIZE);
    HostBuffer bases = create_bases({0});
    Program program = create_program(scene, "sampled-texel.spv", 0, texel_bindings);
    Sets sets = allocate_sets(program.set_layout, 2);
    write_texel_view(sets.sets[0], first);
    write_uniform(sets.sets[0], 4, {bases.buffer, 0, 4});
    shader_semantics(5);
    same_uv(scene, texel_uv);
    expect_clear();
    expect_texels(0, VK_FORMAT_R8G8B8A8_UNORM, a.mapped, 0);
    draw_sets(scene, program, sets.sets, 1);
    IMAGE(0, "texel buffer written by vkUpdateDescriptorSets");
    // The host rewrites the buffer: the next submission reads the new texels.
    fill_texels(a.mapped, VK_FORMAT_R8G8B8A8_UNORM, TILE_TEXELS, 22);
    draw_sets(scene, program, sets.sets, 1);
    IMAGE(0, "texels rewritten by the host between submissions");
    const VkDescriptorUpdateTemplateEntry entry{0, 0, 1,
        VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 8, 0};
    VkDescriptorUpdateTemplateCreateInfo info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO};
    info.descriptorUpdateEntryCount = 1;
    info.pDescriptorUpdateEntries = &entry;
    info.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET;
    info.descriptorSetLayout = program.set_layout;
    VkDescriptorUpdateTemplate update = VK_NULL_HANDLE;
    OK(vkCreateDescriptorUpdateTemplateKHR(device, &info, nullptr, &update));
    struct { uint64_t head; VkBufferView view; } data{0, second};
    vkUpdateDescriptorSetWithTemplateKHR(device, sets.sets[0], update, &data);
    expect_texels(0, VK_FORMAT_R32_SFLOAT, b.mapped, 0);
    draw_sets(scene, program, sets.sets, 1);
    IMAGE(0, "texel buffer replaced through an update template");
    VkCopyDescriptorSet copies[2] = {{VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET},
        {VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET}};
    for (int i = 0; i < 2; ++i) {
        copies[i].srcSet = sets.sets[0];
        copies[i].dstSet = sets.sets[1];
        copies[i].srcBinding = copies[i].dstBinding = i ? 4 : 0;
        copies[i].descriptorCount = 1;
    }
    vkUpdateDescriptorSets(device, 0, nullptr, 2, copies);
    expect_clear();
    expect_texels(0, VK_FORMAT_R32_SFLOAT, b.mapped, 0);
    expect_texels(1, VK_FORMAT_R32_SFLOAT, b.mapped, 0);
    draw_sets(scene, program, sets.sets, 2);
    IMAGE(0, "texel buffer descriptor copied between sets");
    vkDestroyDescriptorUpdateTemplateKHR(device, update, nullptr);
    vkDestroyDescriptorPool(device, sets.pool, nullptr);
    destroy_program(program);
    // Push descriptors: each push of one binding keeps the other.
    Program push = create_program(scene, "sampled-texel.spv",
        VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT, texel_bindings);
    const VkDescriptorUpdateTemplateEntry pushed_entry{0, 0, 1,
        VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 8, 0};
    VkDescriptorUpdateTemplateCreateInfo push_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO};
    push_info.descriptorUpdateEntryCount = 1;
    push_info.pDescriptorUpdateEntries = &pushed_entry;
    push_info.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_PUSH_DESCRIPTORS_KHR;
    push_info.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    push_info.pipelineLayout = push.layout;
    VkDescriptorUpdateTemplate push_update = VK_NULL_HANDLE;
    OK(vkCreateDescriptorUpdateTemplateKHR(device, &push_info, nullptr, &push_update));
    const auto push_view = [&](VkBufferView view) {
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstBinding = 0;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
        write.pTexelBufferView = &view;
        vkCmdPushDescriptorSetKHR(scene.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, push.layout,
            0, 1, &write);
        view = VK_NULL_HANDLE; // the command has taken what it needs
    };
    expect_clear();
    begin_commands(scene);
    begin_pass(scene);
    bind_program(scene, push);
    push_view(first);
    {
        const VkDescriptorBufferInfo base{bases.buffer, 0, 4};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstBinding = 4;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        write.pBufferInfo = &base;
        vkCmdPushDescriptorSetKHR(scene.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, push.layout,
            0, 1, &write);
    }
    draw_tile(scene, 0);
    expect_texels(0, VK_FORMAT_R8G8B8A8_UNORM, a.mapped, 0);
    push_view(second); // keeps the base
    draw_tile(scene, 1);
    expect_texels(1, VK_FORMAT_R32_SFLOAT, b.mapped, 0);
    data.view = first;
    vkCmdPushDescriptorSetWithTemplateKHR(scene.cmd, push_update, push.layout, 0, &data);
    data.view = VK_NULL_HANDLE;
    draw_tile(scene, 2);
    expect_texels(2, VK_FORMAT_R8G8B8A8_UNORM, a.mapped, 0);
    end_pass_and_commands(scene);
    submit(scene);
    IMAGE(0, "texel buffers pushed per draw, with and without a template");
    vkDestroyDescriptorUpdateTemplateKHR(device, push_update, nullptr);
    destroy_program(push);
    vkDestroyBufferView(device, first, nullptr);
    vkDestroyBufferView(device, second, nullptr);
    destroy_buffer(a);
    destroy_buffer(b);
    destroy_buffer(bases);
    std::printf("PASS texel-update\n");
}

static void buffer_barrier(Scene &scene, const HostBuffer &buffer, VkPipelineStageFlags from,
    VkAccessFlags written, VkPipelineStageFlags to, VkAccessFlags read)
{
    VkBufferMemoryBarrier barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    barrier.srcAccessMask = written;
    barrier.dstAccessMask = read;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer = buffer.buffer;
    barrier.size = VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(scene.cmd, from, to, 0, 0, nullptr, 1, &barrier, 0, nullptr);
}

// Texels copied into the viewed buffer in the command buffer that fetches them,
// then replaced by a second copy.
static void test_texel_transfer(Scene &scene)
{
    check_texel_support(VK_FORMAT_R8G8B8A8_UNORM, 0, TILE_TEXELS);
    HostBuffer texels = create_buffer(4 * TILE_TEXELS,
        VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    HostBuffer staging = create_buffer(4 * TILE_TEXELS, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    const VkBufferView view = create_buffer_view(texels, VK_FORMAT_R8G8B8A8_UNORM, 0,
        VK_WHOLE_SIZE);
    HostBuffer bases = create_bases({0});
    Program program = create_program(scene, "sampled-texel.spv", 0, texel_bindings);
    Sets sets = allocate_sets(program.set_layout, 1);
    write_texel_view(sets.sets[0], view);
    write_uniform(sets.sets[0], 4, {bases.buffer, 0, 4});
    shader_semantics(5);
    same_uv(scene, texel_uv);
    std::vector<uint8_t> expected(4 * TILE_TEXELS);
    for (int round = 0; round < 2; ++round) {
        fill_texels(expected.data(), VK_FORMAT_R8G8B8A8_UNORM, TILE_TEXELS, 30 + round);
        std::memcpy(staging.mapped, expected.data(), expected.size());
        begin_commands(scene);
        // The previous round's fetches finish before the copy writes again.
        buffer_barrier(scene, texels, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        const VkBufferCopy region{0, 0, expected.size()};
        vkCmdCopyBuffer(scene.cmd, staging.buffer, texels.buffer, 1, &region);
        buffer_barrier(scene, texels, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_ACCESS_SHADER_READ_BIT);
        expect_clear();
        expect_texels(0, VK_FORMAT_R8G8B8A8_UNORM, expected.data(), 0);
        begin_pass(scene);
        bind_program(scene, program);
        bind_set(scene, program, sets.sets[0]);
        draw_tile(scene, 0);
        end_pass_and_commands(scene);
        submit(scene);
        IMAGE(0, round ? "a second copy replaces the fetched texels"
            : "copied texels fetched in the same command buffer");
    }
    vkDestroyDescriptorPool(device, sets.pool, nullptr);
    destroy_program(program);
    vkDestroyBufferView(device, view, nullptr);
    destroy_buffer(texels);
    destroy_buffer(staging);
    destroy_buffer(bases);
    std::printf("PASS texel-transfer\n");
}

// A texel buffer without a sampler beside a sampled image.
static void test_texel_mixed(Scene &scene)
{
    check_texel_support(VK_FORMAT_R8G8B8A8_UNORM, 0, TILE_TEXELS);
    HostBuffer texels = create_buffer(4 * TILE_TEXELS,
        VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT);
    fill_texels(texels.mapped, VK_FORMAT_R8G8B8A8_UNORM, TILE_TEXELS, 40);
    const VkBufferView view = create_buffer_view(texels, VK_FORMAT_R8G8B8A8_UNORM, 0,
        VK_WHOLE_SIZE);
    Texture picture = create_texture(scene, RGBA8, 4, 5, 41,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    const VkSampler sampler = create_sampler(nearest_edge);
    Program program = create_program(scene, "sampled-texel-mixed.spv", 0, {
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
            nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
            nullptr}});
    Sets sets = allocate_sets(program.set_layout, 1);
    write_texel_view(sets.sets[0], view);
    write_image(sets.sets[0], 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        image_info(picture, sampler));
    expect_clear();
    same_uv(scene, texel_uv);
    expect_texels(0, VK_FORMAT_R8G8B8A8_UNORM, texels.mapped, 0);
    tiles[0].mode = 6;
    tiles[0].first = &picture;
    tiles[0].sampler = nearest_edge;
    shader_semantics(6);
    draw_sets(scene, program, sets.sets, 1);
    IMAGE(1, "a fetched texel beside a sampled image");
    vkDestroyDescriptorPool(device, sets.pool, nullptr);
    destroy_program(program);
    vkDestroySampler(device, sampler, nullptr);
    destroy_texture(picture);
    vkDestroyBufferView(device, view, nullptr);
    destroy_buffer(texels);
    std::printf("PASS texel-mixed\n");
}

// Host allocations made for buffer views, as the application's callbacks see
// them.
struct ViewAllocator {
    std::map<void *, void *> live; // aligned pointer to allocation
    unsigned allocated = 0, freed = 0;
    VkAllocationCallbacks callbacks{};
};

static void *VKAPI_CALL view_allocate(void *user, size_t size, size_t alignment,
    VkSystemAllocationScope)
{
    auto *allocator = static_cast<ViewAllocator *>(user);
    if (alignment < sizeof(void *)) alignment = sizeof(void *);
    void *raw = std::malloc(size + alignment);
    if (!raw) return nullptr;
    void *out = reinterpret_cast<void *>(
        (reinterpret_cast<uintptr_t>(raw) + alignment - 1) / alignment * alignment);
    allocator->live[out] = raw;
    ++allocator->allocated;
    return out;
}
static void VKAPI_CALL view_free(void *user, void *memory)
{
    auto *allocator = static_cast<ViewAllocator *>(user);
    if (!memory) return;
    const auto found = allocator->live.find(memory);
    CHECK(found != allocator->live.end());
    std::free(found->second);
    allocator->live.erase(found);
    ++allocator->freed;
}
static void *VKAPI_CALL view_reallocate(void *, void *, size_t, size_t,
    VkSystemAllocationScope)
{
    CHECK(!"a buffer view is never reallocated");
    return nullptr;
}

// vkDestroyBufferView frees what vkCreateBufferView allocated, accepts a null
// handle, and a view created after a destroyed one is read, not the old one.
static void test_texel_lifetime(Scene &scene)
{
    check_texel_support(VK_FORMAT_R8_UNORM, 0, TILE_TEXELS);
    HostBuffer a = create_buffer(TILE_TEXELS, VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT);
    HostBuffer b = create_buffer(TILE_TEXELS, VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT);
    fill_texels(a.mapped, VK_FORMAT_R8_UNORM, TILE_TEXELS, 50);
    fill_texels(b.mapped, VK_FORMAT_R8_UNORM, TILE_TEXELS, 51);
    ViewAllocator host;
    host.callbacks = {&host, view_allocate, view_reallocate, view_free, nullptr, nullptr};
    std::vector<VkBufferView> views;
    for (int i = 0; i < 64; ++i)
        views.push_back(create_buffer_view(i % 2 ? a : b, VK_FORMAT_R8_UNORM, 0,
            VK_WHOLE_SIZE, &host.callbacks));
    CHECK(host.allocated >= 64 && host.live.size() == host.allocated - host.freed);
    for (VkBufferView view : views) vkDestroyBufferView(device, view, &host.callbacks);
    CHECK(host.live.empty() && host.allocated == host.freed);
    std::printf("  64 views: %u allocations, %u frees\n", host.allocated, host.freed);
    vkDestroyBufferView(device, VK_NULL_HANDLE, nullptr);
    HostBuffer bases = create_bases({0});
    Program program = create_program(scene, "sampled-texel.spv", 0, texel_bindings);
    Sets sets = allocate_sets(program.set_layout, 1);
    write_uniform(sets.sets[0], 4, {bases.buffer, 0, 4});
    shader_semantics(5);
    same_uv(scene, texel_uv);
    const HostBuffer *order[3] = {&a, &b, &a};
    for (int i = 0; i < 3; ++i) {
        const VkBufferView view = create_buffer_view(*order[i], VK_FORMAT_R8_UNORM, 0,
            VK_WHOLE_SIZE, &host.callbacks);
        write_texel_view(sets.sets[0], view);
        expect_clear();
        expect_texels(0, VK_FORMAT_R8_UNORM, order[i]->mapped, 0);
        draw_sets(scene, program, sets.sets, 1);
        IMAGE(0, i == 0 ? "a view created with allocation callbacks"
            : "a new view after the previous one was destroyed");
        vkDestroyBufferView(device, view, &host.callbacks);
        CHECK(host.live.empty());
    }
    vkDestroyDescriptorPool(device, sets.pool, nullptr);
    destroy_program(program);
    destroy_buffer(a);
    destroy_buffer(b);
    destroy_buffer(bases);
    std::printf("PASS texel-lifetime\n");
}

// ---------------------------------------------------------------------------
// Instance and device.

static void test_spatial(Scene &scene)
{
    constexpr uint32_t edge = 8;
    constexpr uint32_t volume_slices = 4;
    constexpr uint32_t cube_faces = 6;
    const SamplerModel model{false, false, WRAP_EDGE, WRAP_EDGE,
        BORDER_TRANSPARENT_BLACK, 0, 0, 0};
    for (bool cube : {false, true}) {
        const uint32_t planes = cube ? cube_faces : volume_slices;
        Texture image{RGBA8, edge, edge};
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
        info.imageType = cube ? VK_IMAGE_TYPE_2D : VK_IMAGE_TYPE_3D;
        info.format = vk_format(RGBA8);
        info.extent = {edge, edge, cube ? 1u : volume_slices};
        info.mipLevels = 1;
        info.arrayLayers = cube ? cube_faces : 1u;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_LINEAR;
        info.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        info.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
        VkImageFormatProperties limits{};
        OK(vkGetPhysicalDeviceImageFormatProperties(physical, info.format, info.imageType,
            info.tiling, info.usage, info.flags, &limits));
        CHECK(limits.maxExtent.width >= edge && limits.maxExtent.height >= edge &&
            limits.maxExtent.depth >= info.extent.depth && limits.maxArrayLayers >= info.arrayLayers);
        OK(vkCreateImage(device, &info, nullptr, &image.image));
        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(device, image.image, &requirements);
        image.memory = allocate_memory(requirements);
        OK(vkBindImageMemory(device, image.image, image.memory, 0));
        void *data = nullptr;
        OK(vkMapMemory(device, image.memory, 0, VK_WHOLE_SIZE, 0, &data));
        image.mapped = static_cast<uint8_t *>(data);
        std::memset(data, 0x65, static_cast<size_t>(requirements.size));
        Texture colors[cube_faces]{};
        for (uint32_t plane = 0; plane < planes; ++plane) {
            const uint8_t rgba[4] = {uint8_t(20 + plane * 33), uint8_t(40 + plane * 17),
                uint8_t(70 + plane * 23), 255};
            colors[plane].format = RGBA8;
            colors[plane].width = colors[plane].height = 1;
            colors[plane].texels.assign(rgba, rgba + 4);
            VkSubresourceLayout layout{};
            const VkImageSubresource sub{VK_IMAGE_ASPECT_COLOR_BIT, 0, cube ? plane : 0u};
            vkGetImageSubresourceLayout(device, image.image, &sub, &layout);
            const auto offset = layout.offset + (cube ? 0 : plane * layout.depthPitch);
            CHECK(layout.rowPitch >= edge * 4 && offset + edge * layout.rowPitch <= requirements.size);
            for (uint32_t y = 0; y < edge; ++y)
                for (uint32_t x = 0; x < edge; ++x)
                    std::memcpy(image.mapped + offset + y * layout.rowPitch + x * 4, rgba, 4);
        }
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = image.image;
        view.viewType = cube ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_3D;
        view.format = info.format;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, info.arrayLayers};
        OK(vkCreateImageView(device, &view, nullptr, &image.view));
        image.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
        barrier.newLayout = image.layout;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image.image;
        barrier.subresourceRange = view.subresourceRange;
        begin_commands(scene);
        vkCmdPipelineBarrier(scene.cmd, VK_PIPELINE_STAGE_HOST_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        OK(vkEndCommandBuffer(scene.cmd));
        one_shot(scene);

        Program program = create_program(scene, cube ? "sampled-cube.spv" : "sampled-volume.spv",
            0, {combined_binding});
        const VkSampler sampler = create_sampler(model);
        Sets sets = allocate_sets(program.set_layout, planes);
        const Uv cube_uv[cube_faces] = {
            {1,0,1,0}, {-1,0,-1,0}, {0,1,0,1}, {0,-1,0,-1}, {4,4,4,4}, {-4,4,-4,4}};
        Uv uv[TILES]{};
        expect_clear();
        for (uint32_t plane = 0; plane < planes; ++plane) {
            const float z = (plane + 0.5f) / volume_slices;
            uv[plane] = cube ? cube_uv[plane] : Uv{z, 0.5f, z, 0.5f};
            expect(plane, colors[plane], model, uv[plane]);
            write_image(sets.sets[plane], 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                image_info(image, sampler));
        }
        shader_semantics(1);
        write_vertices(scene, uv);
        draw_sets(scene, program, sets.sets, planes);
        IMAGE(0, cube ? "six cube directions" : "four volume slices");
        vkDestroyDescriptorPool(device, sets.pool, nullptr);
        vkDestroySampler(device, sampler, nullptr);
        destroy_program(program);
        destroy_texture(image);
    }
}

static void test_mipmap_precision(Scene &scene)
{
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical, &properties);
    VkPhysicalDeviceProperties2KHR query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2_KHR};
    vkGetPhysicalDeviceProperties2KHR(physical, &query);
    CHECK(properties.limits.mipmapPrecisionBits >= 4 &&
        query.properties.limits.mipmapPrecisionBits == properties.limits.mipmapPrecisionBits);
    Texture image{RGBA8, 2, 2};
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = vk_format(RGBA8);
    info.extent = {2, 2, 1};
    info.mipLevels = 2;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkFormatProperties format{};
    vkGetPhysicalDeviceFormatProperties(physical, info.format, &format);
    constexpr VkFormatFeatureFlags required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    CHECK((format.optimalTilingFeatures & required) == required);
    VkImageFormatProperties limits{};
    OK(vkGetPhysicalDeviceImageFormatProperties(physical, info.format, info.imageType,
        info.tiling, info.usage, 0, &limits));
    CHECK(limits.maxExtent.width >= 2 && limits.maxExtent.height >= 2 &&
        limits.maxExtent.depth >= 1 && limits.maxMipLevels >= 2 &&
        limits.maxArrayLayers >= 1 && (limits.sampleCounts & VK_SAMPLE_COUNT_1_BIT));
    OK(vkCreateImage(device, &info, nullptr, &image.image));
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device, image.image, &requirements);
    CHECK(requirements.size <= limits.maxResourceSize);
    image.memory = allocate_memory(requirements);
    OK(vkBindImageMemory(device, image.image, image.memory, 0));
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = image.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = info.format;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 2, 0, 1};
    OK(vkCreateImageView(device, &view, nullptr, &image.view));
    image.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    HostBuffer upload = create_buffer(20, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    constexpr uint8_t lower[] = {0,255,0,255}, upper[] = {255,0,255,255};
    for (size_t i = 0; i < 4; ++i) std::memcpy(upload.mapped + 4 * i, lower, 4);
    std::memcpy(upload.mapped + 16, upper, 4);
    VkBufferImageCopy copies[2]{};
    copies[0].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copies[0].imageExtent = {2, 2, 1};
    copies[1].bufferOffset = 16;
    copies[1].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 1, 0, 1};
    copies[1].imageExtent = {1, 1, 1};
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image.image;
    barrier.subresourceRange = view.subresourceRange;
    begin_commands(scene);
    vkCmdPipelineBarrier(scene.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, nullptr, 0, nullptr, 1, &barrier);
    vkCmdCopyBufferToImage(scene.cmd, upload.buffer, image.image, barrier.newLayout, 2, copies);
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barrier.oldLayout = barrier.newLayout;
    barrier.newLayout = image.layout;
    vkCmdPipelineBarrier(scene.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
        0, 0, nullptr, 0, nullptr, 1, &barrier);
    OK(vkEndCommandBuffer(scene.cmd));
    one_shot(scene);

    Program program = create_program(scene, "sampled-combined.spv", 0, {combined_binding});
    Sets sets = allocate_sets(program.set_layout, TILES);
    const Uv center{0.5f, 0.5f, 0.5f, 0.5f};
    same_uv(scene, center);
    shader_semantics(1);
    // 16 binary-exact levels, 0/16 through 15/16, between two solid mips.
    for (unsigned base = 0; base < 16; base += TILES) {
        Texture reference[TILES]{};
        VkSampler samplers[TILES]{};
        expect_clear();
        for (unsigned tile = 0; tile < TILES; ++tile) {
            const float fraction = (base + tile) / 16.0f;
            const SamplerModel sampler{false, false, WRAP_EDGE, WRAP_EDGE,
                BORDER_TRANSPARENT_BLACK, fraction, fraction, 0};
            samplers[tile] = create_sampler(sampler, VK_SAMPLER_MIPMAP_MODE_LINEAR);
            write_image(sets.sets[tile], 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                image_info(image, samplers[tile]));
            reference[tile] = Texture{RGBA8, 1, 1};
            reference[tile].texels = {unorm8(fraction), unorm8(1 - fraction),
                unorm8(fraction), 255};
            expect(tile, reference[tile], nearest_edge, center);
        }
        draw_sets(scene, program, sets.sets, TILES);
        IMAGE(1, "exact 1/16 LOD fractions between two distinct mip levels");
        for (VkSampler sampler : samplers) vkDestroySampler(device, sampler, nullptr);
    }
    vkDestroyDescriptorPool(device, sets.pool, nullptr);
    destroy_program(program);
    destroy_buffer(upload);
    destroy_texture(image);
    std::puts("PASS mipmap-precision");
}

static void test_optimal_mips(Scene &scene)
{
    constexpr uint32_t edge = 8, levels = 4;
    Texture image{RGBA8, edge, edge};
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = vk_format(RGBA8);
    info.extent = {edge, edge, 1};
    info.mipLevels = levels;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageFormatProperties limits{};
    OK(vkGetPhysicalDeviceImageFormatProperties(physical, info.format, info.imageType,
        info.tiling, info.usage, info.flags, &limits));
    CHECK(limits.maxMipLevels >= levels);
    OK(vkCreateImage(device, &info, nullptr, &image.image));
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device, image.image, &requirements);
    image.memory = allocate_memory(requirements);
    OK(vkBindImageMemory(device, image.image, image.memory, 0));
    void *mapped = nullptr;
    OK(vkMapMemory(device, image.memory, 0, VK_WHOLE_SIZE, 0, &mapped));
    image.mapped = static_cast<uint8_t *>(mapped);
    HostBuffer upload = create_buffer(levels * edge * edge * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    Texture colors[levels]{};
    VkBufferImageCopy writes[levels]{};
    for (uint32_t mip = 0; mip < levels; ++mip) {
        // The last level must come from the blit of the preceding level.
        const uint32_t pattern = mip == levels - 1 ? mip - 1 : mip;
        const uint8_t rgba[4] = {uint8_t(20 + pattern * 33), uint8_t(40 + pattern * 17),
            uint8_t(70 + pattern * 23), 255};
        colors[mip].format = RGBA8;
        colors[mip].width = colors[mip].height = 1;
        colors[mip].texels.assign(rgba, rgba + 4);
        const uint32_t width = edge >> mip;
        auto &write = writes[mip];
        write.bufferOffset = mip * edge * edge * 4;
        write.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 0, 1};
        write.imageExtent = {width, width, 1};
        for (uint32_t texel = 0; texel < width * width; ++texel) {
            auto *pixel = upload.mapped + write.bufferOffset + texel * 4;
            std::memcpy(pixel, rgba, 4);
            if (mip == levels - 2)
                pixel[0] = uint8_t(rgba[0] + 4 * int(texel) - 6);
        }
        // Nearest sampling at the centre picks the bottom-right source texel.
        // The generated level instead contains the mean of all four texels.
        if (mip == levels - 2)
            colors[mip].texels[0] += 6;
    }
    std::memset(upload.mapped + writes[levels - 1].bufferOffset, 0x65, 4);
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = image.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = info.format;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1};
    OK(vkCreateImageView(device, &view, nullptr, &image.view));
    image.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcAccessMask = 0;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image.image;
    barrier.subresourceRange = view.subresourceRange;
    begin_commands(scene);
    vkCmdPipelineBarrier(scene.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    vkCmdCopyBufferToImage(scene.cmd, upload.buffer, image.image, VK_IMAGE_LAYOUT_GENERAL,
        levels, writes);
    VkMemoryBarrier transfer{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(scene.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 1, &transfer, 0, nullptr, 0, nullptr);
    const VkImageBlit region{{VK_IMAGE_ASPECT_COLOR_BIT, levels - 2, 0, 1},
        {{0, 0, 0}, {2, 2, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, levels - 1, 0, 1},
        {{0, 0, 0}, {1, 1, 1}}};
    vkCmdBlitImage(scene.cmd, image.image, VK_IMAGE_LAYOUT_GENERAL, image.image,
        VK_IMAGE_LAYOUT_GENERAL, 1, &region, VK_FILTER_LINEAR);
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    barrier.newLayout = image.layout;
    vkCmdPipelineBarrier(scene.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    OK(vkEndCommandBuffer(scene.cmd));
    one_shot(scene);
    Program program = create_program(scene, "sampled-combined.spv", 0, {combined_binding});
    Sets sets = allocate_sets(program.set_layout, levels);
    VkSampler samplers[levels]{};
    const Uv fixed{0.5f, 0.5f, 0.5f, 0.5f};
    expect_clear();
    same_uv(scene, fixed);
    for (uint32_t mip = 0; mip < levels; ++mip) {
        const float lod = static_cast<float>(mip);
        const SamplerModel model{false, false, WRAP_EDGE, WRAP_EDGE,
            BORDER_TRANSPARENT_BLACK, lod, lod, 0};
        samplers[mip] = create_sampler(model);
        write_image(sets.sets[mip], 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            image_info(image, samplers[mip]));
        expect(mip, colors[mip], model, fixed);
    }
    shader_semantics(1);
    draw_sets(scene, program, sets.sets, levels);
    IMAGE(0, "four mip levels via sampler LOD");
    vkDestroyDescriptorPool(device, sets.pool, nullptr);
    for (auto sampler : samplers) vkDestroySampler(device, sampler, nullptr);
    destroy_program(program);
    destroy_buffer(upload);
    destroy_texture(image);
}

static void test_optimal_spatial_mips(Scene &scene)
{
    constexpr uint32_t edge = 8, levels = 4;
    const Uv cube_uv[6] = {{1,0,1,0}, {-1,0,-1,0}, {0,1,0,1},
        {0,-1,0,-1}, {4,4,4,4}, {-4,4,-4,4}};
    for (bool cube : {false, true}) {
        Texture image{RGBA8, edge, edge};
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
        info.imageType = cube ? VK_IMAGE_TYPE_2D : VK_IMAGE_TYPE_3D;
        info.format = vk_format(RGBA8);
        info.extent = {edge, edge, cube ? 1u : edge};
        info.mipLevels = levels;
        info.arrayLayers = cube ? 6u : 1u;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        VkImageFormatProperties limits{};
        OK(vkGetPhysicalDeviceImageFormatProperties(physical, info.format, info.imageType,
            info.tiling, info.usage, info.flags, &limits));
        CHECK(limits.maxMipLevels >= levels);
        OK(vkCreateImage(device, &info, nullptr, &image.image));
        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(device, image.image, &requirements);
        image.memory = allocate_memory(requirements);
        OK(vkBindImageMemory(device, image.image, image.memory, 0));

        VkBufferImageCopy copy[levels]{};
        uint32_t size = 0;
        for (uint32_t mip = 0; mip < levels; ++mip) {
            const uint32_t width = edge >> mip;
            copy[mip].bufferOffset = size;
            copy[mip].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 0, info.arrayLayers};
            copy[mip].imageExtent = {width, width, cube ? 1u : width};
            size += width * width * (cube ? 6u : width) * 4;
        }
        HostBuffer upload = create_buffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        HostBuffer download = create_buffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        const auto color = [](uint32_t mip, uint32_t plane) {
            return std::array<uint8_t, 4>{uint8_t(25 + 40 * mip + 7 * plane), 61, 97, 255};
        };
        for (uint32_t mip = 0; mip < levels; ++mip) {
            const uint32_t width = edge >> mip;
            for (uint32_t plane = 0; plane < (cube ? 6u : width); ++plane) {
                const auto rgba = color(mip, plane);
                for (uint32_t texel = 0; texel < width * width; ++texel)
                    std::memcpy(upload.mapped + copy[mip].bufferOffset +
                        (plane * width * width + texel) * 4, rgba.data(), 4);
            }
        }
        // Give the volume's final blit source slices an even red difference.
        if (!cube) {
            auto *red = upload.mapped + copy[levels - 2].bufferOffset + 4 * 4;
            for (uint32_t i = 0; i < 4; ++i) ++red[i * 4];
        }
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = image.image;
        view.viewType = cube ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_3D;
        view.format = info.format;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, info.arrayLayers};
        OK(vkCreateImageView(device, &view, nullptr, &image.view));
        image.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image.image;
        barrier.subresourceRange = view.subresourceRange;
        begin_commands(scene);
        vkCmdPipelineBarrier(scene.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &barrier);
        vkCmdCopyBufferToImage(scene.cmd, upload.buffer, image.image, VK_IMAGE_LAYOUT_GENERAL,
            levels, copy);
        VkMemoryBarrier transfer{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
        vkCmdPipelineBarrier(scene.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 1, &transfer, 0, nullptr, 0, nullptr);
        const VkImageBlit blit{copy[levels - 2].imageSubresource,
            {{0, 0, 0}, {2, 2, cube ? 1 : 2}}, copy[levels - 1].imageSubresource,
            {{0, 0, 0}, {1, 1, 1}}};
        vkCmdBlitImage(scene.cmd, image.image, VK_IMAGE_LAYOUT_GENERAL, image.image,
            VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_LINEAR);
        vkCmdPipelineBarrier(scene.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 1, &transfer, 0, nullptr, 0, nullptr);
        vkCmdCopyImageToBuffer(scene.cmd, image.image, VK_IMAGE_LAYOUT_GENERAL, download.buffer,
            levels, copy);
        VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(scene.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
            0, 1, &host, 0, nullptr, 0, nullptr);
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        barrier.newLayout = image.layout;
        vkCmdPipelineBarrier(scene.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        OK(vkEndCommandBuffer(scene.cmd));
        one_shot(scene);
        const size_t final = copy[levels - 1].bufferOffset;
        CHECK(!std::memcmp(download.mapped, upload.mapped, final));
        for (uint32_t plane = 0; plane < (cube ? 6u : 1u); ++plane) {
            auto rgba = color(levels - 2, plane);
            if (!cube) rgba[0] += 4;
            CHECK(!std::memcmp(download.mapped + final + 4 * plane, rgba.data(), 4));
        }

        Program program = create_program(scene, cube ? "sampled-cube.spv" : "sampled-volume.spv",
            0, {combined_binding});
        const uint32_t planes = cube ? 6u : 1u;
        Sets sets = allocate_sets(program.set_layout, planes + 1);
        const SamplerModel low{false, false, WRAP_EDGE, WRAP_EDGE,
            BORDER_TRANSPARENT_BLACK, 0, 0, 0};
        const SamplerModel high{false, false, WRAP_EDGE, WRAP_EDGE,
            BORDER_TRANSPARENT_BLACK, levels - 1, levels - 1, 0};
        const VkSampler base_sampler = create_sampler(low);
        const VkSampler last_sampler = create_sampler(high);
        Texture expected[7]{};
        Uv uv[TILES]{};
        expect_clear();
        for (uint32_t i = 0; i <= planes; ++i) {
            const bool base = i == planes;
            auto rgba = base ? color(0, 0) : color(levels - 2, i);
            if (!cube && !base) rgba[0] += 4;
            uv[i] = cube ? cube_uv[base ? 0 : i] : Uv{0.0625f, 0.5f, 0.0625f, 0.5f};
            expected[i].format = RGBA8;
            expected[i].width = expected[i].height = 1;
            expected[i].texels.assign(rgba.begin(), rgba.end());
            expect(i, expected[i], base ? low : high, uv[i]);
            write_image(sets.sets[i], 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                image_info(image, base ? base_sampler : last_sampler));
        }
        shader_semantics(1);
        write_vertices(scene, uv);
        draw_sets(scene, program, sets.sets, planes + 1);
        IMAGE(0, cube ? "optimal cube mip chain" : "optimal volume mip chain");
        vkDestroySampler(device, last_sampler, nullptr);
        vkDestroySampler(device, base_sampler, nullptr);
        vkDestroyDescriptorPool(device, sets.pool, nullptr);
        destroy_program(program);
        destroy_buffer(download);
        destroy_buffer(upload);
        destroy_texture(image);
    }
}

static void test_optimal_full_mip_chains(Scene &scene)
{
    enum Shape { Flat, Volume, Cube };
    for (Shape shape : {Flat, Volume, Cube}) {
        const uint32_t width = shape == Flat ? 2048 : shape == Volume ? 128 : 512;
        const uint32_t levels = shape == Flat ? 12 : shape == Volume ? 8 : 10;
        const uint32_t layers = shape == Cube ? 6 : 1;
        Texture image{RGBA8, width, shape == Cube ? width : 1};
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.flags = shape == Cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
        info.imageType = shape == Volume ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
        info.format = vk_format(RGBA8);
        info.extent = {image.width, image.height, 1};
        info.mipLevels = levels;
        info.arrayLayers = layers;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        VkImageFormatProperties limits{};
        OK(vkGetPhysicalDeviceImageFormatProperties(physical, info.format, info.imageType,
            info.tiling, info.usage, info.flags, &limits));
        CHECK(limits.maxExtent.width >= info.extent.width &&
            limits.maxExtent.height >= info.extent.height && limits.maxArrayLayers >= layers &&
            (limits.sampleCounts & info.samples) && limits.maxMipLevels == levels);
        OK(vkCreateImage(device, &info, nullptr, &image.image));
        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(device, image.image, &requirements);
        CHECK(requirements.size <= limits.maxResourceSize);
        image.memory = allocate_memory(requirements);
        OK(vkBindImageMemory(device, image.image, image.memory, 0));

        HostBuffer upload = create_buffer(levels * 16, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        std::vector<VkBufferImageCopy> copies(levels);
        std::vector<Texture> expected(levels);
        for (uint32_t mip = 0; mip < levels; ++mip) {
            copies[mip].bufferOffset = mip * 16;
            copies[mip].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 0, 1};
            uint32_t pixels = 1;
            if (shape == Cube && width >> mip > 1) {
                // All four texels touching the centre give the same color.
                const auto start = static_cast<int32_t>((width >> mip) / 2 - 1);
                copies[mip].imageOffset = {start, start, 0};
                pixels = 2;
            }
            copies[mip].imageExtent = {pixels, pixels, 1};
            const uint8_t rgba[] = {uint8_t(20 + 17 * mip), uint8_t(220 - 11 * mip), 75, 255};
            for (uint32_t texel = 0; texel < pixels * pixels; ++texel)
                std::memcpy(upload.mapped + mip * 16 + texel * 4, rgba, 4);
            expected[mip].format = RGBA8;
            expected[mip].width = expected[mip].height = 1;
            expected[mip].texels.assign(rgba, rgba + 4);
        }
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = image.image;
        view.viewType = shape == Cube ? VK_IMAGE_VIEW_TYPE_CUBE :
            shape == Volume ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D;
        view.format = info.format;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, layers};
        OK(vkCreateImageView(device, &view, nullptr, &image.view));
        image.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image.image;
        barrier.subresourceRange = view.subresourceRange;
        begin_commands(scene);
        vkCmdPipelineBarrier(scene.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &barrier);
        vkCmdCopyBufferToImage(scene.cmd, upload.buffer, image.image, barrier.newLayout,
            levels, copies.data());
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        barrier.oldLayout = barrier.newLayout;
        barrier.newLayout = image.layout;
        vkCmdPipelineBarrier(scene.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        OK(vkEndCommandBuffer(scene.cmd));
        one_shot(scene);

        VkImageView narrowed{};
        view.subresourceRange.baseMipLevel = levels - 2;
        view.subresourceRange.levelCount = 1;
        OK(vkCreateImageView(device, &view, nullptr, &narrowed));
        const char *shader = shape == Cube ? "sampled-cube.spv" :
            shape == Volume ? "sampled-volume.spv" : "sampled-combined.spv";
        Program program = create_program(scene, shader, 0, {combined_binding});
        const Uv uv = shape == Cube ? Uv{1,0,1,0} : Uv{0,0,0,0};
        for (uint32_t first = 0; first <= levels; first += TILES) {
            const uint32_t count = std::min<uint32_t>(TILES, levels + 1 - first);
            Sets sets = allocate_sets(program.set_layout, count);
            std::vector<VkSampler> samplers(count);
            expect_clear();
            same_uv(scene, uv);
            for (uint32_t i = 0; i < count; ++i) {
                const uint32_t mip = first + i;
                const bool narrow = mip == levels;
                const float lod = narrow ? 0.0f : static_cast<float>(mip);
                const SamplerModel model{false, false, WRAP_EDGE, WRAP_EDGE,
                    BORDER_TRANSPARENT_BLACK, lod, lod, 0};
                samplers[i] = create_sampler(model);
                auto descriptor = image_info(image, samplers[i]);
                if (narrow) descriptor.imageView = narrowed;
                write_image(sets.sets[i], 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, descriptor);
                expect(i, expected[narrow ? levels - 2 : mip], model, uv);
            }
            shader_semantics(1);
            draw_sets(scene, program, sets.sets, count);
            IMAGE(0, "full optimal chain LOD and narrowed view");
            vkDestroyDescriptorPool(device, sets.pool, nullptr);
            for (auto sampler : samplers) vkDestroySampler(device, sampler, nullptr);
        }
        vkDestroyImageView(device, narrowed, nullptr);
        destroy_program(program);
        destroy_buffer(upload);
        destroy_texture(image);
    }
}

static VkInstance make_instance()
{
    const char *extensions[2] = {VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME};
    uint32_t enabled = 1;
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo create{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    create.pApplicationInfo = &application;
#ifndef OSVGPU_SAMPLED_FIXTURE
    VkDirectDriverLoadingInfoLUNARG driver{
        VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    VkDirectDriverLoadingListLUNARG drivers{
        VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
    if (tested_icd) {
        auto entry = GetProcAddress(tested_icd, "vk_icdGetInstanceProcAddr");
        CHECK(entry);
        std::memcpy(&driver.pfnGetInstanceProcAddr, &entry, sizeof(entry));
        drivers.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
        drivers.driverCount = 1;
        drivers.pDrivers = &driver;
        extensions[enabled++] = VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME;
        create.pNext = &drivers;
    }
#endif
    create.enabledExtensionCount = enabled;
    create.ppEnabledExtensionNames = extensions;
    const auto function = reinterpret_cast<PFN_vkCreateInstance>(
        gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    CHECK(function);
    VkInstance out = VK_NULL_HANDLE;
    OK(function(&create, nullptr, &out));
#ifdef OSVGPU_SAMPLED_FIXTURE
    static const osvgpu_vulkan_discovery_backend backend{nullptr, fixture::adapter_at,
        fixture::probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(out, &backend);
#endif
    return out;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    bool require_graphics = false;
    const char *only = nullptr;
    std::vector<const char *> paths;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--require-graphics")) require_graphics = true;
        else if (!std::strncmp(argv[i], "--only=", 7)) only = argv[i] + 7;
        else if (!std::strcmp(argv[i], "--control-wrong-expectation")) wrong_expectation = true;
        else paths.push_back(argv[i]);
    }
#ifdef OSVGPU_SAMPLED_FIXTURE
    CHECK(paths.empty());
    gipa = vk_icdGetInstanceProcAddr;
    std::printf("backend: fake WDDM with sampling\n");
#else
    CHECK(paths.size() >= 1 && paths.size() <= 2);
    HMODULE loader = LoadLibraryA(paths[0]);
    CHECK(loader);
    auto symbol = GetProcAddress(loader, "vkGetInstanceProcAddr");
    CHECK(symbol);
    std::memcpy(&gipa, &symbol, sizeof(gipa));
    if (paths.size() == 2) {
        tested_icd = LoadLibraryA(paths[1]);
        CHECK(tested_icd);
        std::printf("ICD: %s (direct driver loading)\n", paths[1]);
    }
#endif
    float_profile = only && !std::strcmp(only, "float-upload");
    float_off_profile = only && !std::strcmp(only, "float-bit-clear-formats");
    integer_profile = only && !std::strcmp(only, "integer-upload");
    integer_off_profile = only && (!std::strcmp(only, "integer-bit-clear-formats") ||
        !std::strcmp(only, "float-bit-set-formats"));
    packed_float_profile = only && !std::strcmp(only, "packed-float-upload");
    packed_float_off_profile = only && (!std::strcmp(only, "packed-float-bit-clear-formats") ||
        !std::strcmp(only, "integer-bit-set-formats"));
    expanded_profile = packed_float_profile || packed_float_off_profile ||
        integer_profile || integer_off_profile || float_profile || float_off_profile ||
        (only && !std::strcmp(only, "expanded-bit-set-formats")) ||
        (only && !std::strcmp(only, "expanded-upload"));
    const bool format_table = packed_float_off_profile || integer_off_profile || float_off_profile ||
        (only && (!std::strcmp(only, "bit-clear-formats") ||
            !std::strcmp(only, "expanded-bit-set-formats")));
    optimal_profile = expanded_profile || format_table ||
        (only && (!std::strcmp(only, "optimal-upload") || !std::strcmp(only, "subtexel-precision")));
    instance = make_instance();
#define LOAD(name) name = reinterpret_cast<PFN_##name>(gipa(instance, #name)); CHECK(name);
    INSTANCE_FUNCTIONS(LOAD)
#undef LOAD
    uint32_t count = 1;
    OK(vkEnumeratePhysicalDevices(instance, &count, &physical));
    CHECK(count == 1);
    if (format_table) {
        if (integer_off_profile) {
            VkPhysicalDeviceProperties properties{};
            vkGetPhysicalDeviceProperties(physical, &properties);
            CHECK(!properties.limits.sampledImageIntegerSampleCounts);
            std::puts("INTEGER_SAMPLE_COUNTS=0");
        }
        for (int i = 1; i <= 184; ++i) {
            VkFormatProperties masks{};
            vkGetPhysicalDeviceFormatProperties(physical, static_cast<VkFormat>(i), &masks);
            std::printf("FORMAT,%d,%08x,%08x,%08x\n", i, masks.linearTilingFeatures,
                masks.optimalTilingFeatures, masks.bufferFeatures);
        }
        vkDestroyInstance(instance, nullptr);
        return 0;
    }
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical, &properties);
    CHECK(properties.vendorID == 0x10de && properties.deviceID == 0x26b1);
    if (integer_profile) {
        VkPhysicalDeviceProperties2KHR query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2_KHR};
        vkGetPhysicalDeviceProperties2KHR(physical, &query);
        CHECK(properties.limits.sampledImageIntegerSampleCounts == VK_SAMPLE_COUNT_1_BIT);
        CHECK(query.properties.limits.sampledImageIntegerSampleCounts == VK_SAMPLE_COUNT_1_BIT);
        std::puts("INTEGER_SAMPLE_COUNTS=1");
    }
    uint32_t families = 1;
    VkQueueFamilyProperties family{};
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, &family);
    CHECK(families == 1);
    std::printf("device: %s (api %u.%u), queue flags 0x%x\n", properties.deviceName,
        VK_API_VERSION_MAJOR(properties.apiVersion),
        VK_API_VERSION_MINOR(properties.apiVersion), family.queueFlags);
    VkFormatProperties rgba{};
    vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM, &rgba);
    if (!(rgba.linearTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) {
        // Without the sampling path no format offers it.
        for (VkFormat format : {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM}) {
            VkFormatProperties other{};
            vkGetPhysicalDeviceFormatProperties(physical, format, &other);
            CHECK(!(other.linearTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT));
            VkImageFormatProperties limits{};
            CHECK(vkGetPhysicalDeviceImageFormatProperties(physical, format,
                VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, VK_IMAGE_USAGE_SAMPLED_BIT, 0,
                &limits) == VK_ERROR_FORMAT_NOT_SUPPORTED);
        }
        vkDestroyInstance(instance, nullptr);
        std::printf("SKIP: no sampled linear images on this adapter; none are offered\n");
        return require_graphics ? 3 : 0;
    }
    CHECK(family.queueFlags & VK_QUEUE_GRAPHICS_BIT);
    if (optimal_profile) {
        const auto &limits = properties.limits;
        std::printf("SAMPLED_LIMITS stageSamplers=%u stageImages=%u setSamplers=%u setImages=%u colorSamples=0x%x\n",
            limits.maxPerStageDescriptorSamplers, limits.maxPerStageDescriptorSampledImages,
            limits.maxDescriptorSetSamplers, limits.maxDescriptorSetSampledImages,
            limits.sampledImageColorSampleCounts);
        CHECK(limits.maxPerStageDescriptorSamplers >= 1 &&
            limits.maxPerStageDescriptorSampledImages >= 1 &&
            limits.maxDescriptorSetSamplers >= 1 && limits.maxDescriptorSetSampledImages >= 1 &&
            (limits.sampledImageColorSampleCounts & VK_SAMPLE_COUNT_1_BIT));
        CHECK(limits.maxBoundDescriptorSets >= 1 && limits.maxPerStageResources >= 2 &&
            limits.maxSamplerAllocationCount >= 2 && limits.maxImageDimension2D >= WIDTH &&
            limits.maxImageDimension2D >= HEIGHT && limits.maxImageArrayLayers >= 1);
        CHECK(limits.maxColorAttachments >= 1 && limits.maxFragmentOutputAttachments >= 1 &&
            limits.maxFragmentCombinedOutputResources >= 1 && limits.maxFramebufferLayers >= 1 &&
            limits.maxFramebufferWidth >= WIDTH && limits.maxFramebufferHeight >= HEIGHT &&
            (limits.framebufferColorSampleCounts & VK_SAMPLE_COUNT_1_BIT));
        CHECK(limits.maxViewports >= 1 && limits.maxViewportDimensions[0] >= WIDTH &&
            limits.maxViewportDimensions[1] >= HEIGHT && limits.viewportBoundsRange[0] <= 0 &&
            limits.viewportBoundsRange[1] >= WIDTH && limits.viewportBoundsRange[1] >= HEIGHT);
        CHECK(limits.maxVertexInputBindings >= 1 && limits.maxVertexInputAttributes >= 1 &&
            limits.maxVertexInputBindingStride >= 16 && limits.maxVertexOutputComponents >= 2 &&
            limits.maxFragmentInputComponents >= 2);
        constexpr VkFormatFeatureFlags attachment = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
            VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
        CHECK((rgba.linearTilingFeatures & attachment) == attachment);
        VkImageFormatProperties target{};
        OK(vkGetPhysicalDeviceImageFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM,
            VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0, &target));
        CHECK(target.maxExtent.width >= WIDTH && target.maxExtent.height >= HEIGHT &&
            target.maxExtent.depth >= 1 && target.maxMipLevels >= 1 &&
            target.maxArrayLayers >= 1 && (target.sampleCounts & VK_SAMPLE_COUNT_1_BIT));
        VkFormatProperties vertex{};
        vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R32G32B32A32_SFLOAT, &vertex);
        CHECK(vertex.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT);
    }
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    const char *extensions[3] = {VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME,
        VK_KHR_DESCRIPTOR_UPDATE_TEMPLATE_EXTENSION_NAME,
        VK_KHR_MAINTENANCE1_EXTENSION_NAME};
    if (optimal_profile) {
        uint32_t advertised_count = 0;
        OK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &advertised_count, nullptr));
        std::vector<VkExtensionProperties> advertised(advertised_count);
        OK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &advertised_count, advertised.data()));
        for (const char *extension : extensions)
            CHECK(std::any_of(advertised.begin(), advertised.end(), [extension](const auto &entry) {
                return !std::strcmp(extension, entry.extensionName);
            }));
    }
    VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    device_info.enabledExtensionCount = 3;
    device_info.ppEnabledExtensionNames = extensions;
    OK(vkCreateDevice(physical, &device_info, nullptr, &device));
#define LOAD(name) name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name)); \
    CHECK(name);
    DEVICE_FUNCTIONS(LOAD)
#undef LOAD
    vkGetDeviceQueue(device, 0, 0, &queue);
    CHECK(queue);
    Scene scene;
    create_scene(scene);
    const struct { const char *name; void (*run)(Scene &); } table[] = {
        {"spatial", test_spatial}, {"limits", test_limits}, {"gating", test_gating}, {"nearest", test_nearest}, {"linear", test_linear},
        {"address", test_address}, {"filters", test_filters}, {"separate", test_separate},
        {"immutable", test_immutable}, {"update", test_update}, {"upload", test_upload},
        {"optimal-upload", test_optimal_upload}, {"optimal-mips", test_optimal_mips},
        {"mipmap-precision", test_mipmap_precision},
        {"optimal-spatial-mips", test_optimal_spatial_mips},
        {"optimal-full-mips", test_optimal_full_mip_chains},
        {"subtexel-precision", test_subtexel_precision},
        {"tint", test_tint}, {"push", test_push}, {"push-immutable", test_push_immutable},
        {"texel-formats", test_texel_formats}, {"texel-families", test_texel_families},
        {"texel-views", test_texel_views},
        {"texel-update", test_texel_update}, {"texel-transfer", test_texel_transfer},
        {"texel-mixed", test_texel_mixed}, {"texel-lifetime", test_texel_lifetime},
    };
    unsigned groups = 0;
    for (const auto &group : table) {
        // An upload profile names itself with --only and runs the optimal upload group.
        if (expanded_profile) { if (group.run != test_optimal_upload) continue; }
        else if (only ? std::strcmp(only, group.name) :
                (group.run == test_mipmap_precision || group.run == test_subtexel_precision || group.run == test_optimal_mips || group.run == test_optimal_spatial_mips ||
                    group.run == test_optimal_full_mip_chains || group.run == test_spatial ||
                    !std::strcmp(group.name, "optimal-upload"))) continue;
        group.run(scene);
        ++groups;
    }
    CHECK(groups);
    OK(vkDeviceWaitIdle(device));
    destroy_scene(scene);
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
    std::printf("RESULT PASS: %u groups, %u submissions, %u images of %ux%u compared\n",
        groups, submissions, images_checked, unsigned(WIDTH), unsigned(HEIGHT));
    return 0;
}
