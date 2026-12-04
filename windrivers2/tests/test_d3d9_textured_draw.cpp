// SPDX-License-Identifier: MIT
// D3D9 fixed-function draws of pre-transformed vertices with one texture: the
// stage 0 operations with TFACTOR and the argument modifiers, point and linear filters, the wrap, mirror and clamp
// address modes, X8R8G8B8 alpha, blending, depth, a second upload, a managed
// texture, a dynamic one and textures that are drawn into. Each case reads the whole 64x64 target back and compares every pixel
// with a value computed here.
//
// Usage: test_d3d9_textured_draw [--dynamic-narrow | --dynamic-dxt]
// Use --capture-reference FILE or --compare-reference FILE with --dynamic-dxt.
// Exit 0: pass. 1: a check failed. 2: invalid arguments, device or reference.
#include "d3d9_probe.hpp"
#include "d3d9_reference.h"

#include <windows.h>
#include <d3d9.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>

static const UINT extent = 64, small_extent = 8;
static const DWORD background = 0xff336699u;
static unsigned failures;

static bool call(const char *what, HRESULT status)
{
    if (FAILED(status)) {
        printf("%s=0x%08lx\n", what, static_cast<unsigned long>(status));
        fflush(stdout);
        ++failures;
    }
    return SUCCEEDED(status);
}
#define CALL(expression) call(#expression, (expression))

struct vertex {
    float x, y, z, rhw;
    DWORD diffuse;
    float u, v;
};
static const DWORD textured_fvf = D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1;
struct plain_vertex {
    float x, y, z, rhw;
    float u, v;
};
static const DWORD no_diffuse_fvf = D3DFVF_XYZRHW | D3DFVF_TEX1;

// Every texel differs from its neighbours, and the alpha varies too.
static DWORD texel(UINT x, UINT y, UINT salt)
{
    return (((x + 2u * y + 31u + salt) & 255u) << 24) | (((x * 4u + salt) & 255u) << 16) |
        (((y * 4u + 3u) & 255u) << 8) | ((((x ^ y) * 3u) + salt) & 255u);
}
static DWORD small_texel(UINT x, UINT y)
{
    return 0xff000000u | ((x * 36u) << 16) | ((y * 36u) << 8) | (((x + y) & 1u) * 200u);
}

static UINT channel(DWORD colour, UINT index) { return (colour >> (8u * index)) & 255u; }
static DWORD modulate(DWORD a, DWORD b)
{
    DWORD out = 0;
    for (UINT i = 0; i < 4; ++i)
        out |= ((channel(a, i) * channel(b, i) + 127u) / 255u) << (8u * i);
    return out;
}

typedef std::function<DWORD(UINT, UINT)> expectation;

static IDirect3DDevice9 *device;
static IDirect3DSurface9 *target, *readback;

static void compare(const char *name, const expectation &expected, DWORD mask,
                    UINT tolerance)
{
    D3DLOCKED_RECT lock = {};
    if (!CALL(device->GetRenderTargetData(target, readback)) ||
        !CALL(readback->LockRect(&lock, nullptr, D3DLOCK_READONLY)))
        return;
    unsigned wrong = 0, largest = 0;
    for (UINT y = 0; y < extent; ++y) {
        const DWORD *row = reinterpret_cast<const DWORD *>(
            static_cast<const BYTE *>(lock.pBits) + y * lock.Pitch);
        for (UINT x = 0; x < extent; ++x) {
            const DWORD want = expected(x, y) & mask, got = row[x] & mask;
            UINT difference = 0;
            for (UINT i = 0; i < 4; ++i) {
                const UINT d = abs(static_cast<int>(channel(got, i)) -
                                   static_cast<int>(channel(want, i)));
                if (d > difference) difference = d;
            }
            if (difference > largest) largest = difference;
            if (difference > tolerance) {
                if (!wrong)
                    printf("  first wrong x=%u y=%u got=%08lx want=%08lx\n", x, y,
                           static_cast<unsigned long>(got), static_cast<unsigned long>(want));
                ++wrong;
            }
        }
    }
    CALL(readback->UnlockRect());
    printf("check %s wrong=%u of %u tolerance=%u largest=%u\n", name, wrong,
           extent * extent, tolerance, largest);
    fflush(stdout);
    if (wrong) ++failures;
}

// A quad over the whole target; Direct3D 9 puts pixel centres on integers.
static void quad(float u0, float v0, float u1, float v1, DWORD diffuse, float z = 0.5f)
{
    const float a = -0.5f, b = extent - 0.5f;
    const vertex corners[4] = {
        {a, a, z, 1, diffuse, u0, v0}, {b, a, z, 1, diffuse, u1, v0},
        {a, b, z, 1, diffuse, u0, v1}, {b, b, z, 1, diffuse, u1, v1},
    };
    CALL(device->SetFVF(textured_fvf));
    CALL(device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, corners, sizeof(vertex)));
}

static void begin(IDirect3DBaseTexture9 *texture)
{
    CALL(device->Clear(0, nullptr, D3DCLEAR_TARGET, background, 1.0f, 0));
    CALL(device->SetTexture(0, texture));
    CALL(device->BeginScene());
}

static void finish(const char *name, const expectation &expected, DWORD mask = 0xffffffffu,
                   UINT tolerance = 0)
{
    CALL(device->EndScene());
    compare(name, expected, mask, tolerance);
}

static void stage(D3DTEXTUREOP colour, DWORD colour1, DWORD colour2, D3DTEXTUREOP alpha,
                  DWORD alpha1, DWORD alpha2)
{
    CALL(device->SetTextureStageState(0, D3DTSS_COLOROP, colour));
    CALL(device->SetTextureStageState(0, D3DTSS_COLORARG1, colour1));
    CALL(device->SetTextureStageState(0, D3DTSS_COLORARG2, colour2));
    CALL(device->SetTextureStageState(0, D3DTSS_ALPHAOP, alpha));
    CALL(device->SetTextureStageState(0, D3DTSS_ALPHAARG1, alpha1));
    CALL(device->SetTextureStageState(0, D3DTSS_ALPHAARG2, alpha2));
}
static void texture_only()
{
    stage(D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT, D3DTOP_SELECTARG1, D3DTA_TEXTURE,
          D3DTA_CURRENT);
}
static void default_stage()
{
    stage(D3DTOP_MODULATE, D3DTA_TEXTURE, D3DTA_CURRENT, D3DTOP_SELECTARG1, D3DTA_TEXTURE,
          D3DTA_CURRENT);
}

static void filter(D3DTEXTUREFILTERTYPE type)
{
    CALL(device->SetSamplerState(0, D3DSAMP_MINFILTER, type));
    CALL(device->SetSamplerState(0, D3DSAMP_MAGFILTER, type));
}
static void address(D3DTEXTUREADDRESS mode)
{
    CALL(device->SetSamplerState(0, D3DSAMP_ADDRESSU, mode));
    CALL(device->SetSamplerState(0, D3DSAMP_ADDRESSV, mode));
}

static bool fill(IDirect3DTexture9 *texture, UINT size,
                 const std::function<DWORD(UINT, UINT)> &value)
{
    D3DLOCKED_RECT lock = {};
    if (!CALL(texture->LockRect(0, &lock, nullptr, 0))) return false;
    for (UINT y = 0; y < size; ++y) {
        DWORD *row = reinterpret_cast<DWORD *>(static_cast<BYTE *>(lock.pBits) + y * lock.Pitch);
        for (UINT x = 0; x < size; ++x) row[x] = value(x, y);
    }
    return CALL(texture->UnlockRect(0));
}

// A default-pool texture, filled through a system-memory one.
static IDirect3DTexture9 *make_texture(UINT size, D3DFORMAT format,
                                       const std::function<DWORD(UINT, UINT)> &value,
                                       IDirect3DTexture9 **system_out = nullptr)
{
    IDirect3DTexture9 *system = nullptr, *video = nullptr;
    if (!CALL(device->CreateTexture(size, size, 1, 0, format, D3DPOOL_SYSTEMMEM, &system,
            nullptr)) ||
        !CALL(device->CreateTexture(size, size, 1, 0, format, D3DPOOL_DEFAULT, &video,
            nullptr)) ||
        !fill(system, size, value) || !CALL(device->UpdateTexture(system, video)))
        return nullptr;
    if (system_out) *system_out = system;
    else system->Release();
    return video;
}

// The texel of an 8-texel axis that pixel i takes when the coordinate runs from
// -0.5 to 1.5 across the 64 pixels. No pixel centre falls on a texel edge.
static UINT addressed(UINT i, D3DTEXTUREADDRESS mode)
{
    const int raw = static_cast<int>(floorf((-0.5f + (i + 0.5f) * 2.0f / extent) *
                                            small_extent));
    const int size = small_extent;
    if (mode == D3DTADDRESS_CLAMP) return raw < 0 ? 0 : raw >= size ? size - 1 : raw;
    if (mode == D3DTADDRESS_WRAP) return ((raw % size) + size) % size;
    const int period = ((raw % (2 * size)) + 2 * size) % (2 * size);
    return period < size ? period : 2 * size - 1 - period;
}

static DWORD bilinear(float u, float v)
{
    const float x = u * small_extent - 0.5f, y = v * small_extent - 0.5f;
    const int x0 = static_cast<int>(floorf(x)), y0 = static_cast<int>(floorf(y));
    const float fx = x - x0, fy = y - y0;
    const auto at = [](int i) {
        return static_cast<UINT>(i < 0 ? 0 : i >= static_cast<int>(small_extent) ?
            small_extent - 1 : i);
    };
    DWORD out = 0;
    for (UINT c = 0; c < 4; ++c) {
        const float top = channel(small_texel(at(x0), at(y0)), c) * (1 - fx) +
            channel(small_texel(at(x0 + 1), at(y0)), c) * fx;
        const float bottom = channel(small_texel(at(x0), at(y0 + 1)), c) * (1 - fx) +
            channel(small_texel(at(x0 + 1), at(y0 + 1)), c) * fx;
        out |= static_cast<DWORD>(top * (1 - fy) + bottom * fy + 0.5f) << (8u * c);
    }
    return out;
}

// A 64x64 texture of 8 or 16 bit texels, in the default pool through a
// system-memory one, or managed.
static IDirect3DTexture9 *packed_texture(D3DFORMAT format, UINT bytes, D3DPOOL pool,
                                         const std::function<UINT(UINT, UINT)> &value)
{
    IDirect3DTexture9 *written = nullptr, *video = nullptr;
    if (!CALL(device->CreateTexture(extent, extent, 1, 0, format,
            pool == D3DPOOL_MANAGED ? D3DPOOL_MANAGED : D3DPOOL_SYSTEMMEM, &written, nullptr)))
        return nullptr;
    D3DLOCKED_RECT lock = {};
    if (CALL(written->LockRect(0, &lock, nullptr, 0))) {
        for (UINT y = 0; y < extent; ++y)
            for (UINT x = 0; x < extent; ++x) {
                const UINT texel_value = value(x, y);
                memcpy(static_cast<BYTE *>(lock.pBits) + y * lock.Pitch + x * bytes,
                       &texel_value, bytes);
            }
        CALL(written->UnlockRect(0));
    }
    if (pool == D3DPOOL_MANAGED) return written;
    if (!CALL(device->CreateTexture(extent, extent, 1, 0, format, D3DPOOL_DEFAULT, &video,
            nullptr)) || !CALL(device->UpdateTexture(written, video))) {
        written->Release();
        return nullptr;
    }
    written->Release();
    return video;
}

// The 8 and 16 bit formats, each drawn one texel to a pixel with the texture alone.
static void packed_formats()
{
    const auto luminance = [](UINT x, UINT y) { return (x * 3u + y * 5u + 7u) & 255u; };
    const auto alpha = [](UINT x, UINT y) { return (x * 5u + y * 3u + 11u) & 255u; };
    // All sixteen bits vary, the top one too.
    const auto sixteen = [](UINT x, UINT y) { return (x * 1031u + y * 523u + 77u) & 0xffffu; };
    const auto five_bits = [](UINT w) {
        return ((((w >> 10) & 31u) * 255u + 15u) / 31u << 16) |
            ((((w >> 5) & 31u) * 255u + 15u) / 31u << 8) | ((w & 31u) * 255u + 15u) / 31u;
    };
    const auto packed = [](UINT x, UINT y) {
        return ((x & 31u) << 11) | ((y & 63u) << 5) | ((x + y) & 31u);
    };
    texture_only();
    const struct {
        const char *name; D3DFORMAT format; UINT bytes; D3DPOOL pool;
        std::function<UINT(UINT, UINT)> value; expectation expected; UINT tolerance;
    } cases[] = {
        {"L8", D3DFMT_L8, 1, D3DPOOL_DEFAULT, luminance,
         [=](UINT x, UINT y) { return 0xff000000u | luminance(x, y) * 0x010101u; }, 0},
        {"A8", D3DFMT_A8, 1, D3DPOOL_DEFAULT, alpha,
         [=](UINT x, UINT y) { return alpha(x, y) << 24; }, 0},
        {"R5G6B5", D3DFMT_R5G6B5, 2, D3DPOOL_DEFAULT, packed,
         [=](UINT x, UINT y) {
             const UINT w = packed(x, y);
             return 0xff000000u | ((((w >> 11) * 255u + 15u) / 31u) << 16) |
                 (((((w >> 5) & 63u) * 255u + 31u) / 63u) << 8) |
                 (((w & 31u) * 255u + 15u) / 31u);
         }, 1},
        {"A1R5G5B5", D3DFMT_A1R5G5B5, 2, D3DPOOL_DEFAULT, sixteen,
         [=](UINT x, UINT y) {
             const UINT w = sixteen(x, y);
             return (w & 0x8000u ? 0xff000000u : 0u) | five_bits(w);
         }, 1},
        {"X1R5G5B5", D3DFMT_X1R5G5B5, 2, D3DPOOL_DEFAULT, sixteen,
         [=](UINT x, UINT y) { return 0xff000000u | five_bits(sixteen(x, y)); }, 1},
        {"A4R4G4B4", D3DFMT_A4R4G4B4, 2, D3DPOOL_DEFAULT, sixteen,
         [=](UINT x, UINT y) {
             const UINT w = sixteen(x, y);
             return ((w >> 12) * 17u << 24) | (((w >> 8) & 15u) * 17u << 16) |
                 (((w >> 4) & 15u) * 17u << 8) | (w & 15u) * 17u;
         }, 0},
        {"A8L8", D3DFMT_A8L8, 2, D3DPOOL_DEFAULT, sixteen,
         [=](UINT x, UINT y) {
             const UINT w = sixteen(x, y);
             return (w >> 8) << 24 | (w & 255u) * 0x010101u;
         }, 0},
        {"managed L8", D3DFMT_L8, 1, D3DPOOL_MANAGED, luminance,
         [=](UINT x, UINT y) { return 0xff000000u | luminance(x, y) * 0x010101u; }, 0},
    };
    for (const auto &c : cases) {
        printf("=== %s\n", c.name);
        IDirect3DTexture9 *texture = packed_texture(c.format, c.bytes, c.pool, c.value);
        if (!texture) continue;
        begin(texture);
        quad(0, 0, 1, 1, 0xffffffffu);
        finish(c.name, c.expected, 0xffffffffu, c.tolerance);
        CALL(device->SetTexture(0, nullptr));
        texture->Release();
    }
}

// The first colour of the block at (bx, by); never 0.
static UINT block_colour(UINT bx, UINT by)
{
    return (((bx * 2u) & 31u) << 11) | (((by * 4u) & 63u) << 5) | ((bx + by + 1u) & 31u);
}
static UINT widened565(UINT w)
{
    return (((w >> 11) * 255u + 15u) / 31u << 16) | ((((w >> 5) & 63u) * 255u + 31u) / 63u << 8) |
        (((w & 31u) * 255u + 15u) / 31u);
}
// `weight` thirds of a colour, each channel rounded.
static UINT thirds(UINT colour, UINT weight)
{
    UINT out = 0;
    for (UINT shift = 0; shift < 24; shift += 8)
        out |= (((colour >> shift) & 255u) * weight + 1u) / 3u << shift;
    return out;
}

// A 64x64 compressed texture filled block by block, in the default pool through
// a system-memory one, or managed. levels 0 asks for the whole chain.
static IDirect3DTexture9 *compressed_texture(D3DFORMAT format, D3DPOOL pool, UINT levels,
    const std::function<void(UINT, UINT, BYTE *)> &make_block)
{
    IDirect3DTexture9 *written = nullptr, *video = nullptr;
    if (!CALL(device->CreateTexture(extent, extent, levels, 0, format,
            pool == D3DPOOL_MANAGED ? D3DPOOL_MANAGED : D3DPOOL_SYSTEMMEM, &written, nullptr)))
        return nullptr;
    const UINT size = format == D3DFMT_DXT1 ? 8u : 16u;
    for (UINT level = 0; level < written->GetLevelCount(); ++level) {
        const UINT side = extent >> level ? extent >> level : 1u;
        const UINT count = (side + 3u) / 4u;
        D3DLOCKED_RECT lock = {};
        if (!CALL(written->LockRect(level, &lock, nullptr, 0))) break;
        for (UINT by = 0; by < count; ++by)
            for (UINT bx = 0; bx < count; ++bx) {
                BYTE block[16] = {};
                make_block(bx, by, block);
                memcpy(static_cast<BYTE *>(lock.pBits) + by * lock.Pitch + bx * size, block,
                       size);
            }
        CALL(written->UnlockRect(level));
    }
    if (pool == D3DPOOL_MANAGED) return written;
    if (!CALL(device->CreateTexture(extent, extent, levels, 0, format, D3DPOOL_DEFAULT, &video,
            nullptr)) || !CALL(device->UpdateTexture(written, video))) {
        written->Release();
        return nullptr;
    }
    written->Release();
    return video;
}

// DXT1, DXT3 and DXT5, drawn one texel to a pixel with the texture alone. In
// every block, columns 0 to 3 use colour indices 0 to 3. Interpolated colours
// and alphas are allowed to differ a little: implementations round them
// differently.
static void compressed_formats()
{
    const auto colour_block = [](BYTE *at, UINT first, UINT second) {
        at[0] = static_cast<BYTE>(first);
        at[1] = static_cast<BYTE>(first >> 8);
        at[2] = static_cast<BYTE>(second);
        at[3] = static_cast<BYTE>(second >> 8);
        memset(at + 4, 0xe4, 4);
    };
    const auto four = [](UINT x, UINT y) {
        const UINT c = widened565(block_colour(x / 4u, y / 4u));
        const UINT column = x & 3u;
        return column == 0 ? c : column == 1 ? 0u : thirds(c, column == 2 ? 2u : 1u);
    };
    const auto at_index = [](UINT x, UINT y) { return 4u * (y & 3u) + (x & 3u); };
    texture_only();
    const struct {
        const char *name; D3DFORMAT format; D3DPOOL pool; UINT levels;
        std::function<void(UINT, UINT, BYTE *)> block; expectation expected; UINT tolerance;
    } cases[] = {
        {"DXT1 four colours", D3DFMT_DXT1, D3DPOOL_DEFAULT, 1,
         [=](UINT bx, UINT by, BYTE *b) { colour_block(b, block_colour(bx, by), 0); },
         [=](UINT x, UINT y) { return 0xff000000u | four(x, y); }, 3},
        {"DXT1 three colours and transparent", D3DFMT_DXT1, D3DPOOL_DEFAULT, 1,
         [=](UINT bx, UINT by, BYTE *b) { colour_block(b, 0, block_colour(bx, by)); },
         [=](UINT x, UINT y) {
             const UINT c = widened565(block_colour(x / 4u, y / 4u));
             const UINT column = x & 3u;
             return column == 3 ? 0u : 0xff000000u |
                 (column == 0 ? 0u : column == 1 ? c : (c >> 1) & 0x7f7f7fu);
         }, 3},
        {"DXT3", D3DFMT_DXT3, D3DPOOL_DEFAULT, 1,
         [=](UINT bx, UINT by, BYTE *b) {
             for (UINT i = 0; i < 8; ++i) b[i] = static_cast<BYTE>((2u * i) | (2u * i + 1u) << 4);
             colour_block(b + 8, block_colour(bx, by), 0);
         },
         [=](UINT x, UINT y) { return (at_index(x, y) * 17u) << 24 | four(x, y); }, 3},
        {"DXT5", D3DFMT_DXT5, D3DPOOL_DEFAULT, 1,
         [=](UINT bx, UINT by, BYTE *b) {
             unsigned long long bits = 0;
             for (UINT i = 0; i < 16; ++i) bits |= static_cast<unsigned long long>(i & 7u)
                 << (3u * i);
             b[0] = 255;
             b[1] = 0;
             for (UINT i = 0; i < 6; ++i) b[2 + i] = static_cast<BYTE>(bits >> (8u * i));
             colour_block(b + 8, block_colour(bx, by), 0);
         },
         [=](UINT x, UINT y) {
             static const UINT ramp[8] = {255, 0, 219, 182, 146, 109, 73, 36};
             return ramp[at_index(x, y) & 7u] << 24 | four(x, y);
         }, 3},
        {"DXT1 mip chain, level 0", D3DFMT_DXT1, D3DPOOL_DEFAULT, 0,
         [=](UINT bx, UINT by, BYTE *b) { colour_block(b, block_colour(bx, by), 0); },
         [=](UINT x, UINT y) { return 0xff000000u | four(x, y); }, 3},
        {"managed DXT5 mip chain, level 0", D3DFMT_DXT5, D3DPOOL_MANAGED, 0,
         [=](UINT bx, UINT by, BYTE *b) {
             b[0] = 200;
             b[1] = 200;
             colour_block(b + 8, block_colour(bx, by), 0);
         },
         [=](UINT x, UINT y) { return 200u << 24 | four(x, y); }, 3},
    };
    for (const auto &c : cases) {
        printf("=== %s\n", c.name);
        IDirect3DTexture9 *texture = compressed_texture(c.format, c.pool, c.levels, c.block);
        if (!texture) continue;
        CALL(device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE));
        begin(texture);
        quad(0, 0, 1, 1, 0xffffffffu);
        finish(c.name, c.expected, 0xffffffffu, c.tolerance);
        CALL(device->SetTexture(0, nullptr));
        texture->Release();
    }
}

// Textures that are drawn into and then sampled: cleared and drawn on, sampled,
// drawn on again and sampled again, with a depth buffer, filled by StretchRect,
// and read back from their own level.
static void render_to_texture(IDirect3DBaseTexture9 *pattern_texture, D3DFORMAT format,
                              const char *format_name)
{
    // The X byte of an X8R8G8B8 texel samples as one.
    const DWORD opaque = format == D3DFMT_X8R8G8B8 ? 0xff000000u : 0u;
    IDirect3DTexture9 *texture = nullptr;
    IDirect3DSurface9 *level = nullptr, *depth = nullptr;
    char name[96];
    if (!CALL(device->CreateTexture(extent, extent, 1, D3DUSAGE_RENDERTARGET, format,
            D3DPOOL_DEFAULT, &texture, nullptr)) ||
        !CALL(texture->GetSurfaceLevel(0, &level)))
        return;
    texture_only();
    // Two rounds: the second sample must see what was drawn after the first.
    for (UINT round = 0; round < 2; ++round) {
        const DWORD cleared = round ? 0x40208060u : 0x80c02040u;
        const DWORD drawn = round ? 0xc0f0e010u : 0xff1060f0u;
        CALL(device->SetRenderTarget(0, level));
        CALL(device->Clear(0, nullptr, D3DCLEAR_TARGET, cleared, 1.0f, 0));
        CALL(device->SetTexture(0, nullptr));
        default_stage();
        CALL(device->BeginScene());
        {
            const float l = 8 - 0.5f, t = 4 - 0.5f, r = 40 - 0.5f, b = 28 - 0.5f;
            const vertex box[4] = {
                {l, t, 0.5f, 1, drawn, 0, 0}, {r, t, 0.5f, 1, drawn, 0, 0},
                {l, b, 0.5f, 1, drawn, 0, 0}, {r, b, 0.5f, 1, drawn, 0, 0},
            };
            CALL(device->SetFVF(textured_fvf));
            CALL(device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, box, sizeof(vertex)));
        }
        CALL(device->EndScene());
        CALL(device->SetRenderTarget(0, target));
        texture_only();
        begin(texture);
        quad(0, 0, 1, 1, 0xffffffffu);
        snprintf(name, sizeof(name), "%s render texture, round %u", format_name, round);
        finish(name, [=](UINT x, UINT y) {
            return (x >= 8 && x < 40 && y >= 4 && y < 28 ? drawn : cleared) | opaque;
        });
        CALL(device->SetTexture(0, nullptr));
    }

    // Another texture drawn into it, with a depth buffer: the nearer quad stays.
    if (CALL(device->CreateDepthStencilSurface(extent, extent, D3DFMT_D24S8,
            D3DMULTISAMPLE_NONE, 0, FALSE, &depth, nullptr))) {
        CALL(device->SetRenderTarget(0, level));
        CALL(device->SetDepthStencilSurface(depth));
        CALL(device->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE));
        CALL(device->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, background,
                           1.0f, 0));
        CALL(device->SetTexture(0, pattern_texture));
        CALL(device->BeginScene());
        quad(0, 0, 1, 1, 0xffffffffu, 0.25f);
        CALL(device->SetTexture(0, nullptr));
        default_stage();
        quad(0, 0, 1, 1, 0xff000000u, 0.75f);
        CALL(device->EndScene());
        CALL(device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE));
        CALL(device->SetDepthStencilSurface(nullptr));
        CALL(device->SetRenderTarget(0, target));
        texture_only();
        begin(texture);
        quad(0, 0, 1, 1, 0xffffffffu);
        snprintf(name, sizeof(name), "%s render texture with depth", format_name);
        // The pattern texture holds what its second upload wrote.
        finish(name, [=](UINT x, UINT y) { return texel(x, y, 97) | opaque; });
        CALL(device->SetTexture(0, nullptr));
        depth->Release();
    }

    // Filled by StretchRect from the other render target, as a post effect does.
    CALL(device->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff224466u, 1.0f, 0));
    if (format == D3DFMT_A8R8G8B8 &&
        CALL(device->StretchRect(target, nullptr, level, nullptr, D3DTEXF_NONE))) {
        begin(texture);
        quad(0, 0, 1, 1, 0xffffffffu);
        snprintf(name, sizeof(name), "%s render texture filled by StretchRect", format_name);
        finish(name, [](UINT, UINT) { return 0xff224466u; });
        CALL(device->SetTexture(0, nullptr));
    }
    level->Release();
    texture->Release();
}

// One stage 0 operation of a draw: its arguments in the order D3DTSS_COLORARG0,
// 1 and 2.
struct combiner_stage {
    D3DTEXTUREOP op;
    DWORD arg0, arg1, arg2;
};

// What the operation gives, from the published formulas, in 0..1.
struct combiner_sources {
    float diffuse[4], texture[4], factor[4];
};
static void combiner_argument(const combiner_sources &s, DWORD arg, float out[4])
{
    const DWORD select = arg & D3DTA_SELECTMASK;
    const float *from = select == D3DTA_TEXTURE ? s.texture :
        select == D3DTA_TFACTOR ? s.factor : s.diffuse;
    for (UINT c = 0; c < 4; ++c) {
        out[c] = arg & D3DTA_ALPHAREPLICATE ? from[3] : from[c];
        if (arg & D3DTA_COMPLEMENT) out[c] = 1.0f - out[c];
    }
}
static void combiner_operation(const combiner_sources &s, const combiner_stage &stage_of,
                               float out[4])
{
    float z[4], x[4], y[4];
    combiner_argument(s, stage_of.arg0, z);
    combiner_argument(s, stage_of.arg1, x);
    combiner_argument(s, stage_of.arg2, y);
    const float dot = 4.0f * ((x[0] - 0.5f) * (y[0] - 0.5f) +
        (x[1] - 0.5f) * (y[1] - 0.5f) + (x[2] - 0.5f) * (y[2] - 0.5f));
    for (UINT c = 0; c < 4; ++c) {
        float v = 0;
        switch (stage_of.op) {
        case D3DTOP_SELECTARG1: v = x[c]; break;
        case D3DTOP_SELECTARG2: v = y[c]; break;
        case D3DTOP_MODULATE: v = x[c] * y[c]; break;
        case D3DTOP_MODULATE2X: v = 2 * x[c] * y[c]; break;
        case D3DTOP_MODULATE4X: v = 4 * x[c] * y[c]; break;
        case D3DTOP_ADD: v = x[c] + y[c]; break;
        case D3DTOP_ADDSIGNED: v = x[c] + y[c] - 0.5f; break;
        case D3DTOP_ADDSIGNED2X: v = 2 * (x[c] + y[c] - 0.5f); break;
        case D3DTOP_SUBTRACT: v = x[c] - y[c]; break;
        case D3DTOP_ADDSMOOTH: v = x[c] + y[c] - x[c] * y[c]; break;
        case D3DTOP_BLENDDIFFUSEALPHA:
        case D3DTOP_BLENDCURRENTALPHA:
            v = x[c] * s.diffuse[3] + y[c] * (1 - s.diffuse[3]); break;
        case D3DTOP_BLENDTEXTUREALPHA:
            v = x[c] * s.texture[3] + y[c] * (1 - s.texture[3]); break;
        case D3DTOP_BLENDFACTORALPHA:
            v = x[c] * s.factor[3] + y[c] * (1 - s.factor[3]); break;
        case D3DTOP_BLENDTEXTUREALPHAPM: v = x[c] + y[c] * (1 - s.texture[3]); break;
        case D3DTOP_MODULATEALPHA_ADDCOLOR: v = x[c] + x[3] * y[c]; break;
        case D3DTOP_MODULATECOLOR_ADDALPHA: v = x[c] * y[c] + x[3]; break;
        case D3DTOP_MODULATEINVALPHA_ADDCOLOR: v = (1 - x[3]) * y[c] + x[c]; break;
        case D3DTOP_MODULATEINVCOLOR_ADDALPHA: v = (1 - x[c]) * y[c] + x[3]; break;
        case D3DTOP_DOTPRODUCT3: v = dot; break;
        case D3DTOP_MULTIPLYADD: v = z[c] + x[c] * y[c]; break;
        case D3DTOP_LERP: v = z[c] * x[c] + (1 - z[c]) * y[c]; break;
        default: break;
        }
        out[c] = v < 0 ? 0 : v > 1 ? 1 : v;
    }
}
// D3DCOLOR to red, green, blue, alpha in 0..1, and back.
static void unpack(DWORD colour, float out[4])
{
    out[0] = channel(colour, 2) / 255.0f;
    out[1] = channel(colour, 1) / 255.0f;
    out[2] = channel(colour, 0) / 255.0f;
    out[3] = channel(colour, 3) / 255.0f;
}
static DWORD pack(const float v[4])
{
    const auto byte = [](float f) { return static_cast<DWORD>(f * 255.0f + 0.5f); };
    return byte(v[3]) << 24 | byte(v[0]) << 16 | byte(v[1]) << 8 | byte(v[2]);
}

// Every operation that is not a plain product of the texel and the diffuse
// colour, with TFACTOR and the argument modifiers. The texture is drawn one texel
// to a pixel.
static void combiners()
{
    // Textures of its own: earlier cases write new contents into theirs.
    IDirect3DTexture9 *argb = make_texture(extent, D3DFMT_A8R8G8B8,
        [](UINT x, UINT y) { return texel(x, y, 0); });
    IDirect3DTexture9 *xrgb = make_texture(extent, D3DFMT_X8R8G8B8,
        [](UINT x, UINT y) { return texel(x, y, 0); });
    if (!argb || !xrgb) return;
    const DWORD diffuse = 0xa0c06030u, factor = 0x5a30d090u;
    const DWORD t = D3DTA_TEXTURE, d = D3DTA_DIFFUSE, f = D3DTA_TFACTOR;
    const combiner_stage keep = {D3DTOP_SELECTARG1, D3DTA_CURRENT, t, D3DTA_CURRENT};
    const combiner_stage keep_diffuse = {D3DTOP_SELECTARG1, D3DTA_CURRENT, d, d};
    const struct {
        const char *name;
        combiner_stage colour, alpha;
    } cases[] = {
        {"select factor", {D3DTOP_SELECTARG1, d, f, d}, {D3DTOP_SELECTARG1, d, f, d}},
        {"select complement texture", {D3DTOP_SELECTARG1, d, t | D3DTA_COMPLEMENT, d}, keep},
        {"select alpha replicate", {D3DTOP_SELECTARG1, d, t | D3DTA_ALPHAREPLICATE, d}, keep},
        {"complement of alpha replicate",
         {D3DTOP_SELECTARG2, d, t, f | D3DTA_ALPHAREPLICATE | D3DTA_COMPLEMENT}, keep_diffuse},
        {"modulate texture factor", {D3DTOP_MODULATE, d, t, f}, {D3DTOP_MODULATE, d, t, f}},
        {"modulate2x", {D3DTOP_MODULATE2X, d, t, d}, keep},
        {"modulate4x", {D3DTOP_MODULATE4X, d, t, d}, keep_diffuse},
        {"add", {D3DTOP_ADD, d, t, d}, {D3DTOP_ADD, d, t, d}},
        {"add signed", {D3DTOP_ADDSIGNED, d, t, f}, keep},
        {"add signed 2x", {D3DTOP_ADDSIGNED2X, d, t, f}, {D3DTOP_ADDSIGNED, d, t, f}},
        {"subtract", {D3DTOP_SUBTRACT, d, t, f}, {D3DTOP_SUBTRACT, d, t, d}},
        {"add smooth", {D3DTOP_ADDSMOOTH, d, t, d}, keep},
        {"blend diffuse alpha", {D3DTOP_BLENDDIFFUSEALPHA, d, t, f}, keep},
        {"blend texture alpha", {D3DTOP_BLENDTEXTUREALPHA, d, t, d},
         {D3DTOP_BLENDTEXTUREALPHA, d, f, d}},
        {"blend factor alpha", {D3DTOP_BLENDFACTORALPHA, d, t, d}, keep},
        {"blend texture alpha premultiplied", {D3DTOP_BLENDTEXTUREALPHAPM, d, t, d}, keep},
        {"blend current alpha", {D3DTOP_BLENDCURRENTALPHA, d, t, f}, keep},
        {"modulate alpha add colour", {D3DTOP_MODULATEALPHA_ADDCOLOR, d, t, d}, keep},
        {"modulate colour add alpha", {D3DTOP_MODULATECOLOR_ADDALPHA, d, t, d}, keep},
        {"modulate inverse alpha add colour",
         {D3DTOP_MODULATEINVALPHA_ADDCOLOR, d, t, f}, keep},
        {"modulate inverse colour add alpha",
         {D3DTOP_MODULATEINVCOLOR_ADDALPHA, d, t, f}, keep},
        {"dot product", {D3DTOP_DOTPRODUCT3, d, t, f}, keep},
        {"multiply add", {D3DTOP_MULTIPLYADD, f, t, d}, {D3DTOP_MULTIPLYADD, f, t, d}},
        {"lerp", {D3DTOP_LERP, f, t, d}, {D3DTOP_LERP, f, t, d}},
    };
    filter(D3DTEXF_POINT);
    CALL(device->SetRenderState(D3DRS_TEXTUREFACTOR, factor));
    const auto apply = [](const combiner_stage &colour, const combiner_stage &alpha) {
        CALL(device->SetTextureStageState(0, D3DTSS_COLORARG0, colour.arg0));
        CALL(device->SetTextureStageState(0, D3DTSS_ALPHAARG0, alpha.arg0));
        stage(colour.op, colour.arg1, colour.arg2, alpha.op, alpha.arg1, alpha.arg2);
    };
    for (UINT format = 0; format < 2; ++format) {
        for (const auto &it : cases) {
            apply(it.colour, it.alpha);
            begin(format ? xrgb : argb);
            quad(0, 0, 1, 1, diffuse);
            char name[96];
            snprintf(name, sizeof(name), "combiner %s, %s", it.name,
                     format ? "X8R8G8B8" : "A8R8G8B8");
            finish(name, [&](UINT x, UINT y) {
                combiner_sources s;
                unpack(diffuse, s.diffuse);
                unpack(factor, s.factor);
                unpack(texel(x, y, 0) | (format ? 0xff000000u : 0u), s.texture);
                float colour[4], alpha[4], out[4];
                combiner_operation(s, it.colour, colour);
                combiner_operation(s, it.alpha, alpha);
                memcpy(out, colour, sizeof(out));
                if (it.colour.op != D3DTOP_DOTPRODUCT3) out[3] = alpha[3];
                return pack(out);
            }, 0xffffffffu, 2);
        }
    }
    // With no texture bound, a combiner that reads none still runs.
    apply({D3DTOP_ADD, d, f, d}, {D3DTOP_SELECTARG1, d, f, d});
    begin(nullptr);
    quad(0, 0, 1, 1, diffuse);
    finish("combiner without a texture", [&](UINT, UINT) {
        float a[4], b[4], out[4];
        unpack(diffuse, a);
        unpack(factor, b);
        for (UINT c = 0; c < 3; ++c) out[c] = a[c] + b[c] > 1 ? 1 : a[c] + b[c];
        out[3] = b[3];
        return pack(out);
    }, 0xffffffffu, 2);
    // The alpha test reads the combiner's alpha. The factor's alpha is 90.
    apply({D3DTOP_SELECTARG1, d, t, d}, {D3DTOP_SELECTARG1, d, f, d});
    CALL(device->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE));
    CALL(device->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_EQUAL));
    for (UINT pass = 0; pass < 2; ++pass) {
        CALL(device->SetRenderState(D3DRS_ALPHAREF, pass ? 90u : 91u));
        begin(argb);
        quad(0, 0, 1, 1, diffuse);
        finish(pass ? "combiner alpha test passes" : "combiner alpha test discards",
            [&](UINT x, UINT y) {
                return pass ? (texel(x, y, 0) & 0x00ffffffu) | (factor & 0xff000000u) :
                    background;
            }, 0xffffffffu, 2);
    }
    CALL(device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE));
    CALL(device->SetTextureStageState(0, D3DTSS_COLORARG0, D3DTA_CURRENT));
    CALL(device->SetTextureStageState(0, D3DTSS_ALPHAARG0, D3DTA_CURRENT));
    CALL(device->SetRenderState(D3DRS_TEXTUREFACTOR, 0xffffffffu));
    default_stage();
    CALL(device->SetTexture(0, nullptr));
    xrgb->Release();
    argb->Release();
}

// D3DUSAGE_DYNAMIC textures of the 8 and 16 bit formats, written through
// locks between draws. After each draw every pixel is compared. A rectangle
// written after a draw must leave that draw's result alone and show in the
// next one.
static void dynamic_narrow()
{
    const auto five_bits = [](UINT w) {
        return ((((w >> 10) & 31u) * 255u + 15u) / 31u << 16) |
            ((((w >> 5) & 31u) * 255u + 15u) / 31u << 8) | ((w & 31u) * 255u + 15u) / 31u;
    };
    const struct {
        const char *name; D3DFORMAT format; UINT bytes; UINT tolerance;
        std::function<DWORD(UINT)> sampled;
    } cases[] = {
        {"L8", D3DFMT_L8, 1, 0, [](UINT w) { return 0xff000000u | w * 0x010101u; }},
        {"A8", D3DFMT_A8, 1, 0, [](UINT w) { return w << 24; }},
        {"R5G6B5", D3DFMT_R5G6B5, 2, 1, [](UINT w) {
             return 0xff000000u | ((((w >> 11) * 255u + 15u) / 31u) << 16) |
                 (((((w >> 5) & 63u) * 255u + 31u) / 63u) << 8) |
                 (((w & 31u) * 255u + 15u) / 31u);
         }},
        {"A1R5G5B5", D3DFMT_A1R5G5B5, 2, 1, [=](UINT w) {
             return (w & 0x8000u ? 0xff000000u : 0u) | five_bits(w);
         }},
        {"X1R5G5B5", D3DFMT_X1R5G5B5, 2, 1,
         [=](UINT w) { return 0xff000000u | five_bits(w); }},
        {"A4R4G4B4", D3DFMT_A4R4G4B4, 2, 0, [](UINT w) {
             return ((w >> 12) * 17u << 24) | (((w >> 8) & 15u) * 17u << 16) |
                 (((w >> 4) & 15u) * 17u << 8) | (w & 15u) * 17u;
         }},
        {"A8L8", D3DFMT_A8L8, 2, 0,
         [](UINT w) { return (w >> 8) << 24 | (w & 255u) * 0x010101u; }},
    };
    texture_only();
    for (const auto &c : cases) {
        printf("=== dynamic %s\n", c.name);
        const UINT mask = c.bytes == 1 ? 0xffu : 0xffffu;
        const auto word = [&](UINT x, UINT y, UINT salt) {
            return c.bytes == 1 ? (x * 3u + y * 5u + 7u + salt * 89u) & mask :
                (x * 1031u + y * 523u + 77u + salt * 4099u) & mask;
        };
        // What the application has written to each texel.
        std::vector<UINT> texels(extent * extent, 0);
        IDirect3DTexture9 *texture = nullptr;
        if (!CALL(device->CreateTexture(extent, extent, 1, D3DUSAGE_DYNAMIC, c.format,
                D3DPOOL_DEFAULT, &texture, nullptr)))
            continue;
        D3DSURFACE_DESC desc = {};
        if (CALL(texture->GetLevelDesc(0, &desc)))
            printf("created format=%u usage=0x%lx pool=%u\n", desc.Format,
                   static_cast<unsigned long>(desc.Usage), desc.Pool);
        const auto write = [&](const RECT *rect, DWORD flags, UINT salt) {
            const RECT whole = {0, 0, static_cast<LONG>(extent), static_cast<LONG>(extent)};
            const RECT &area = rect ? *rect : whole;
            D3DLOCKED_RECT lock = {};
            if (!CALL(texture->LockRect(0, &lock, rect, flags))) return false;
            printf("lock rect=%ld,%ld,%ld,%ld flags=0x%lx pitch=%d\n", area.left, area.top,
                   area.right, area.bottom, static_cast<unsigned long>(flags), lock.Pitch);
            for (LONG y = area.top; y < area.bottom; ++y)
                for (LONG x = area.left; x < area.right; ++x) {
                    const UINT value = word(x, y, salt);
                    texels[y * extent + x] = value;
                    memcpy(static_cast<BYTE *>(lock.pBits) + (y - area.top) * lock.Pitch +
                               (x - area.left) * c.bytes, &value, c.bytes);
                }
            return CALL(texture->UnlockRect(0));
        };
        const auto draw = [&]() {
            begin(texture);
            quad(0, 0, 1, 1, 0xffffffffu);
            CALL(device->EndScene());
        };
        const auto check = [&](const char *what, const std::vector<UINT> &want) {
            char name[96];
            snprintf(name, sizeof(name), "%s %s", c.name, what);
            compare(name, [&](UINT x, UINT y) { return c.sampled(want[y * extent + x]); },
                    0xffffffffu, c.tolerance);
        };
        const RECT first = {8, 4, 40, 28};
        // An odd start and width: rows of one-byte texels are not 4-byte units.
        const RECT second = {1, 33, 4, 64};

        if (write(nullptr, D3DLOCK_DISCARD, 0)) {
            draw();
            check("whole lock, draw", texels);
            // The draw, then a partial write, and only then the read of the
            // draw's result: it must not show the new texels.
            draw();
            const std::vector<UINT> drawn = texels;
            if (write(&first, 0, 1)) {
                check("earlier draw after a partial lock", drawn);
                draw();
                check("partial lock, draw", texels);
            }
            D3DLOCKED_RECT lock = {};
            if (CALL(texture->LockRect(0, &lock, nullptr, D3DLOCK_READONLY))) {
                unsigned wrong = 0;
                for (UINT y = 0; y < extent; ++y)
                    for (UINT x = 0; x < extent; ++x) {
                        UINT value = 0;
                        memcpy(&value, static_cast<BYTE *>(lock.pBits) + y * lock.Pitch +
                                           x * c.bytes, c.bytes);
                        wrong += value != texels[y * extent + x];
                    }
                CALL(texture->UnlockRect(0));
                printf("check %s read-only lock wrong=%u of %u\n", c.name, wrong,
                       extent * extent);
                if (wrong) ++failures;
            }
            draw();
            check("draw after the read-only lock", texels);
            if (write(&second, 0, 2)) {
                draw();
                check("odd rectangle, draw", texels);
            }
            if (write(nullptr, D3DLOCK_DISCARD, 3)) {
                draw();
                check("second whole discard lock, draw", texels);
            }
        }
        CALL(device->SetTexture(0, nullptr));
        texture->Release();
    }
}

// ---- --dynamic-dxt (card #213) ----
// Every block is one colour (index 0 with c0 > c1 = 0, one alpha), so its 16
// texels are known without a second decoder.
struct dxt_block {
    UINT colour, alpha;
};
typedef std::vector<std::vector<dxt_block>> dxt_model; // blocks of each level

static UINT dxt_side(UINT top, UINT level) { return top >> level ? top >> level : 1u; }
static UINT dxt_across(UINT top, UINT level) { return (dxt_side(top, level) + 3u) / 4u; }
static UINT dxt_size(D3DFORMAT format) { return format == D3DFMT_DXT1 ? 8u : 16u; }

static dxt_block dxt_value(D3DFORMAT format, UINT level, UINT bx, UINT by, UINT salt)
{
    UINT c = (((bx * 3u + level * 7u + salt * 11u + 1u) & 31u) << 11) |
        (((by * 5u + salt * 17u + level * 13u) & 63u) << 5) |
        ((bx + by + salt * 5u + level * 3u) & 31u);
    if (!c) c = 0x0841u;
    const UINT alpha = format == D3DFMT_DXT1 ? 255u :
        format == D3DFMT_DXT3 ? ((bx + by * 3u + salt * 7u + level) & 15u) * 17u :
        (bx * 29u + by * 53u + salt * 97u + level * 11u + 40u) & 255u;
    return {c, alpha};
}

static void dxt_encode(D3DFORMAT format, const dxt_block &block, BYTE *out)
{
    memset(out, 0, dxt_size(format));
    BYTE *colour = out;
    if (format == D3DFMT_DXT3) {
        memset(out, static_cast<int>(block.alpha / 17u * 0x11u), 8);
        colour = out + 8;
    } else if (format == D3DFMT_DXT5) {
        out[0] = out[1] = static_cast<BYTE>(block.alpha);
        colour = out + 8;
    }
    colour[0] = static_cast<BYTE>(block.colour);
    colour[1] = static_cast<BYTE>(block.colour >> 8);
}

static DWORD dxt_texel(const dxt_model &model, UINT top, UINT level, UINT x, UINT y)
{
    const dxt_block &b = model[level][(y / 4u) * dxt_across(top, level) + x / 4u];
    return b.alpha << 24 | widened565(b.colour);
}

static dxt_model dxt_fresh(UINT top, UINT levels)
{
    dxt_model model(levels);
    for (UINT i = 0; i < levels; ++i)
        model[i].assign(dxt_across(top, i) * dxt_across(top, i), dxt_block{0, 0});
    return model;
}

static void result(const char *what, HRESULT status)
{
    printf("result %s = 0x%08lx\n", what, static_cast<unsigned long>(status));
}

// Writes the blocks a block-aligned rectangle covers (nullptr: the whole level).
static bool dxt_write(IDirect3DTexture9 *texture, D3DFORMAT format, UINT top, UINT level,
                      const RECT *rect, DWORD flags, UINT salt, dxt_model &model)
{
    const LONG side = static_cast<LONG>(dxt_side(top, level));
    const RECT area = rect ? *rect : RECT{0, 0, side, side};
    D3DLOCKED_RECT lock = {};
    if (!CALL(texture->LockRect(level, &lock, rect, flags))) return false;
    printf("lock level=%u side=%ld rect=%ld,%ld,%ld,%ld flags=0x%lx pitch=%d\n", level, side,
           area.left, area.top, area.right, area.bottom, static_cast<unsigned long>(flags),
           lock.Pitch);
    for (UINT by = area.top / 4u; by < (area.bottom + 3u) / 4u; ++by)
        for (UINT bx = area.left / 4u; bx < (area.right + 3u) / 4u; ++bx) {
            const dxt_block value = dxt_value(format, level, bx, by, salt);
            model[level][by * dxt_across(top, level) + bx] = value;
            dxt_encode(format, value, static_cast<BYTE *>(lock.pBits) +
                (by - area.top / 4u) * lock.Pitch + (bx - area.left / 4u) * dxt_size(format));
        }
    return CALL(texture->UnlockRect(level));
}

// Every level through a read-only lock: the blocks that differ from the model.
static void dxt_locks(const char *what, IDirect3DTexture9 *texture, D3DFORMAT format, UINT top,
                      const dxt_model &model)
{
    unsigned wrong = 0, total = 0;
    std::string levels;
    for (UINT level = 0; level < model.size(); ++level) {
        D3DLOCKED_RECT lock = {};
        if (!CALL(texture->LockRect(level, &lock, nullptr, D3DLOCK_READONLY))) return;
        const UINT across = dxt_across(top, level);
        unsigned here = 0;
        for (UINT by = 0; by < across; ++by)
            for (UINT bx = 0; bx < across; ++bx) {
                BYTE want[16];
                dxt_encode(format, model[level][by * across + bx], want);
                here += memcmp(static_cast<BYTE *>(lock.pBits) + by * lock.Pitch +
                                   bx * dxt_size(format), want, dxt_size(format)) != 0;
                ++total;
            }
        CALL(texture->UnlockRect(level));
        if (here) levels += " level" + std::to_string(level) + ":" + std::to_string(here);
        wrong += here;
    }
    printf("check %s read-only locks of %u levels: wrong blocks=%u of %u%s\n", what,
           static_cast<UINT>(model.size()), wrong, total, levels.c_str());
    if (wrong) ++failures;
}

// Level 0 drawn one texel to a pixel.
static void dxt_draw(const char *what, IDirect3DTexture9 *texture, UINT top,
                     const dxt_model &model)
{
    texture_only();
    CALL(device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE));
    begin(texture);
    quad(0, 0, 1, 1, 0xffffffffu);
    char name[128];
    snprintf(name, sizeof(name), "%s level 0 draw", what);
    finish(name, [&](UINT x, UINT y) { return dxt_texel(model, top, 0, x, y); }, 0xffffffffu, 1);
    CALL(device->SetTexture(0, nullptr));
}

static std::vector<DWORD> read_target()
{
    std::vector<DWORD> pixels;
    D3DLOCKED_RECT lock = {};
    if (!CALL(device->GetRenderTargetData(target, readback)) ||
        !CALL(readback->LockRect(&lock, nullptr, D3DLOCK_READONLY)))
        return pixels;
    for (UINT y = 0; y < extent; ++y) {
        const DWORD *row = reinterpret_cast<const DWORD *>(
            static_cast<const BYTE *>(lock.pBits) + y * lock.Pitch);
        pixels.insert(pixels.end(), row, row + extent);
    }
    CALL(readback->UnlockRect());
    return pixels;
}

// Not a check: what a draw shows when it asks for a lower level. The HAL binds
// level 0 only, so this is recorded and judged by hand.
static d3d9_reference::Session reference;
static constexpr DWORD dxt_schema = 1;
static constexpr DWORD dxt_values = 3 * 6 * extent * extent;

// The managed chain was filled through LockRect at each level, with no
// AUTOGENMIPMAP usage. Later rectangle writes replace only their own blocks.
static bool dxt_pixel_differs(DWORD got, DWORD want)
{
    // Allow one 8-bit code for RGB565 expansion/render-target rounding.
    // These blocks select an endpoint, so no interpolation error is expected.
    for (UINT channel_index = 0; channel_index < 4; ++channel_index)
        if (abs(static_cast<int>(channel(got, channel_index)) -
                static_cast<int>(channel(want, channel_index))) > 1)
            return true;
    return false;
}

static void dxt_probe_level(const char *what, IDirect3DTexture9 *texture, UINT top,
                            const dxt_model &model, UINT level, bool managed, UINT format_index)
{
    texture_only();
    // Use point mip filtering for the judged draw so MAXMIPLEVEL clamps
    // sampling to the requested level even on a runtime that ignores the
    // clamp when mip filtering is disabled.
    CALL(device->SetSamplerState(0, D3DSAMP_MIPFILTER, managed ? D3DTEXF_POINT : D3DTEXF_NONE));
    CALL(device->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, level));
    begin(texture);
    const float a = -0.5f, b = extent - 0.5f;
    const vertex corners[4] = {
        {a, a, 0.5f, 1, 0xffffffffu, 0, 0}, {b, a, 0.5f, 1, 0xffffffffu, 1, 0},
        {a, b, 0.5f, 1, 0xffffffffu, 0, 1}, {b, b, 0.5f, 1, 0xffffffffu, 1, 1},
    };
    CALL(device->SetFVF(textured_fvf));
    const HRESULT drawn = device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, corners,
                                                  sizeof(vertex));
    CALL(device->EndScene());
    const std::vector<DWORD> pixels = read_target();
    unsigned not_level = 0, not_zero = 0, background_pixels = 0, not_reference = 0;
    const size_t offset = (format_index * 6 + level - 1) * extent * extent;
    const UINT side = dxt_side(top, level);
    for (UINT y = 0; y < extent && pixels.size() == extent * extent; ++y)
        for (UINT x = 0; x < extent; ++x) {
            const DWORD got = pixels[y * extent + x];
            not_level += dxt_pixel_differs(got, dxt_texel(model, top, level,
                x * side / extent, y * side / extent));
            not_zero += dxt_pixel_differs(got, dxt_texel(model, top, 0, x, y));
            if (managed && reference.compare)
                not_reference += dxt_pixel_differs(got, reference.expected[offset + y * extent + x]);
            background_pixels += got == background;
        }
    printf("%s %s MAXMIPLEVEL=%u draw=0x%08lx: pixels unlike level %u=%u, unlike level 0=%u, "
           "background=%u of %u\n", managed ? "check" : "probe", what, level, static_cast<unsigned long>(drawn), level,
           not_level, not_zero, background_pixels, extent * extent);
    if (managed) {
        const bool ok = SUCCEEDED(drawn) && pixels.size() == extent * extent && !not_level;
        printf("managed mip oracle %s %s level %u tolerance=1 per channel\n",
               ok ? "PASS" : "FAIL", what, level);
        if (!ok) ++failures;
        if (reference.capture && ok)
            reference.observed.insert(reference.observed.end(), pixels.begin(), pixels.end());
        if (reference.compare) {
            printf("reference %s level %u differing pixels=%u\n", what, level, not_reference);
            if (not_reference) ++failures;
        }
    }
    CALL(device->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, 0));
    CALL(device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE));
    CALL(device->SetTexture(0, nullptr));
}

static IDirect3DTexture9 *dxt_create(UINT top, DWORD usage, D3DFORMAT format, D3DPOOL pool)
{
    IDirect3DTexture9 *texture = nullptr;
    if (!CALL(device->CreateTexture(top, top, 0, usage, format, pool, &texture, nullptr)))
        return nullptr;
    return texture;
}

static bool dxt_write_chain(IDirect3DTexture9 *texture, D3DFORMAT format, UINT top, UINT salt,
                            DWORD flags, dxt_model &model)
{
    for (UINT level = 0; level < model.size(); ++level)
        if (!dxt_write(texture, format, top, level, nullptr, flags, salt, model)) return false;
    return true;
}

// Which blocks of each level now hold `after` and not `before`; -1 for a block
// that holds neither. Compared with `expected` blocks [first,last) on both axes.
static void dxt_changed(const char *what, IDirect3DTexture9 *texture, D3DFORMAT format, UINT top,
                        const dxt_model &before, const dxt_model &after,
                        const std::vector<std::pair<UINT, UINT>> &expected, dxt_model &now)
{
    bool as_predicted = true;
    for (UINT level = 0; level < before.size(); ++level) {
        D3DLOCKED_RECT lock = {};
        if (!CALL(texture->LockRect(level, &lock, nullptr, D3DLOCK_READONLY))) return;
        const UINT across = dxt_across(top, level);
        const UINT first = level < expected.size() ? expected[level].first : 0;
        const UINT last = level < expected.size() ? expected[level].second : 0;
        UINT changed = 0, neither = 0, x0 = across, y0 = across, x1 = 0, y1 = 0;
        for (UINT by = 0; by < across; ++by)
            for (UINT bx = 0; bx < across; ++bx) {
                const UINT at = by * across + bx;
                BYTE old_bytes[16], new_bytes[16];
                dxt_encode(format, before[level][at], old_bytes);
                dxt_encode(format, after[level][at], new_bytes);
                const BYTE *got = static_cast<BYTE *>(lock.pBits) + by * lock.Pitch +
                    bx * dxt_size(format);
                const bool is_new = !memcmp(got, new_bytes, dxt_size(format));
                const bool is_old = !memcmp(got, old_bytes, dxt_size(format));
                const bool inside = bx >= first && bx < last && by >= first && by < last;
                if (inside ? !is_new : !is_old) as_predicted = false;
                if (is_new && !is_old) {
                    ++changed;
                    now[level][at] = after[level][at];
                    if (bx < x0) x0 = bx;
                    if (by < y0) y0 = by;
                    if (bx + 1 > x1) x1 = bx + 1;
                    if (by + 1 > y1) y1 = by + 1;
                } else if (!is_old) {
                    ++neither;
                } else {
                    now[level][at] = before[level][at];
                }
            }
        CALL(texture->UnlockRect(level));
        printf("  %s level %u: changed blocks=%u box=%u,%u-%u,%u neither=%u\n", what, level,
               changed, changed ? x0 : 0, changed ? y0 : 0, x1, y1, neither);
    }
    printf("check %s changed blocks as predicted=%u\n", what, as_predicted ? 1u : 0u);
    if (!as_predicted) ++failures;
}

// The whole texture over as many pixels a side as the level is wide, with point
// filtering between levels too, so that Direct3D 9 samples that level.
static void dxt_minified_draw(const char *what, IDirect3DTexture9 *texture, UINT top,
                              const dxt_model &model, UINT level)
{
    texture_only();
    CALL(device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_POINT));
    begin(texture);
    const UINT side = dxt_side(top, level);
    const float a = -0.5f, b = side - 0.5f;
    const vertex corners[4] = {
        {a, a, 0.5f, 1, 0xffffffffu, 0, 0}, {b, a, 0.5f, 1, 0xffffffffu, 1, 0},
        {a, b, 0.5f, 1, 0xffffffffu, 0, 1}, {b, b, 0.5f, 1, 0xffffffffu, 1, 1},
    };
    CALL(device->SetFVF(textured_fvf));
    const HRESULT drawn = device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, corners,
                                                  sizeof(vertex));
    CALL(device->EndScene());
    const std::vector<DWORD> pixels = read_target();
    unsigned unlike_level = 0, unlike_zero = 0, outside = 0;
    for (UINT y = 0; y < extent && !pixels.empty(); ++y)
        for (UINT x = 0; x < extent; ++x) {
            const DWORD got = pixels[y * extent + x];
            if (x >= side || y >= side) {
                outside += got != background;
                continue;
            }
            const auto far_from = [got](DWORD want) {
                for (UINT i = 0; i < 4; ++i)
                    if (abs(static_cast<int>(channel(got, i)) -
                            static_cast<int>(channel(want, i))) > 1) return true;
                return false;
            };
            unlike_level += far_from(dxt_texel(model, top, level, x, y));
            // Where the same pixel centre falls in level 0.
            unlike_zero += far_from(dxt_texel(model, top, 0, (2 * x + 1) * top / (2 * side),
                                              (2 * y + 1) * top / (2 * side)));
        }
    printf("probe %s minified draw of level %u over %ux%u pixels: draw=0x%08lx read=%u pixels unlike "
           "level %u=%u, unlike level 0=%u of %u, outside not background=%u\n",
           what, level, side, side,
           static_cast<unsigned long>(drawn), !pixels.empty(), level, unlike_level, unlike_zero,
           side * side, outside);
    CALL(device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE));
    CALL(device->SetTexture(0, nullptr));
}

// A chain that starts larger than the destination (card #204): the destination
// takes the source's levels from its own size down. Last, in case it harms the
// device.
static void dxt_larger_source(D3DFORMAT format, const char *name)
{
    printf("=== %s UpdateTexture from a 128 chain into a 64 chain\n", name);
    const unsigned at_start = failures;
    IDirect3DTexture9 *dst = dxt_create(extent, D3DUSAGE_DYNAMIC, format, D3DPOOL_DEFAULT);
    IDirect3DTexture9 *big = dxt_create(extent * 2, 0, format, D3DPOOL_SYSTEMMEM);
    if (dst && big) {
        printf("levels: destination %lu, source %lu\n", dst->GetLevelCount(),
               big->GetLevelCount());
        if (dst->GetLevelCount() != 7 || big->GetLevelCount() != 8) ++failures;
        dxt_model dst_model = dxt_fresh(extent, dst->GetLevelCount());
        dxt_model big_model = dxt_fresh(extent * 2, big->GetLevelCount());
        dxt_write_chain(dst, format, extent, 0, 0, dst_model);
        dxt_write_chain(big, format, extent * 2, 7, 0, big_model);
        const HRESULT copied = device->UpdateTexture(big, dst);
        char what[96];
        snprintf(what, sizeof(what), "%s UpdateTexture 128 chain into 64 chain", name);
        result(what, copied);
        if (copied != S_OK) ++failures;
        // What each destination level should now hold.
        const dxt_model taken(big_model.begin() + 1, big_model.end());
        std::vector<std::pair<UINT, UINT>> all;
        for (UINT level = 0; level < dst_model.size(); ++level)
            all.push_back({0u, dxt_across(extent, level)});
        dxt_model now = dst_model;
        snprintf(what, sizeof(what), "%s 128 into 64", name);
        if (taken.size() == dst_model.size()) {
            dxt_changed(what, dst, format, extent, dst_model, taken, all, now);
            dxt_locks(what, dst, format, extent, taken);
            dxt_draw(what, dst, extent, taken);
            for (UINT level = 1; level < taken.size(); ++level)
                dxt_minified_draw(what, dst, extent, taken, level);
        }
        const HRESULT usable = device->TestCooperativeLevel();
        result("TestCooperativeLevel", usable);
        if (usable != S_OK) ++failures;
        if (taken.size() == dst_model.size()) {
            snprintf(what, sizeof(what), "%s 128 into 64, again after the lower levels", name);
            dxt_draw(what, dst, extent, taken);
        }
    } else {
        ++failures;
    }
    printf("larger source %s: new failures=%u\n", name, failures - at_start);
    if (big) big->Release();
    if (dst) dst->Release();
}

static void dynamic_dxt()
{
    const struct { const char *name; D3DFORMAT format; } formats[] = {
        {"DXT1", D3DFMT_DXT1}, {"DXT3", D3DFMT_DXT3}, {"DXT5", D3DFMT_DXT5},
    };
    const bool managed_only = reference.capture || reference.compare;
    for (const auto &f : formats) {
        const D3DFORMAT format = f.format;
        char what[96];
        if (!managed_only) {
            printf("=== %s creation by pool and usage\n", f.name);
            const struct { const char *name; D3DPOOL pool; DWORD usage; bool must; } kinds[] = {
                {"default, no usage", D3DPOOL_DEFAULT, 0, true},
                {"default, dynamic", D3DPOOL_DEFAULT, D3DUSAGE_DYNAMIC, true},
                {"managed", D3DPOOL_MANAGED, 0, true},
                {"managed, dynamic", D3DPOOL_MANAGED, D3DUSAGE_DYNAMIC, false},
                {"systemmem", D3DPOOL_SYSTEMMEM, 0, true},
                {"systemmem, dynamic", D3DPOOL_SYSTEMMEM, D3DUSAGE_DYNAMIC, false},
                {"default, dynamic, writeonly", D3DPOOL_DEFAULT,
                 D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, false},
            };
            for (const auto &k : kinds) {
                printf("--- create %s %s\n", f.name, k.name);
                IDirect3DTexture9 *texture = nullptr;
                const HRESULT created = device->CreateTexture(extent, extent, 0, k.usage, format,
                    k.pool, &texture, nullptr);
                snprintf(what, sizeof(what), "create %s %s", f.name, k.name);
                result(what, created);
                if (FAILED(created)) {
                    if (k.must) ++failures;
                    continue;
                }
                D3DLOCKED_RECT lock = {};
                const HRESULT locked = texture->LockRect(0, &lock, nullptr, 0);
                printf("levels=%lu lock level 0=0x%08lx\n", texture->GetLevelCount(),
                       static_cast<unsigned long>(locked));
                if (SUCCEEDED(locked)) CALL(texture->UnlockRect(0));
                texture->Release();
            }
        }

        const struct { const char *name; D3DPOOL pool; DWORD usage; } lockable[] = {
            {"dynamic", D3DPOOL_DEFAULT, D3DUSAGE_DYNAMIC}, {"managed", D3DPOOL_MANAGED, 0},
        };
        for (const auto &k : lockable) {
            if (managed_only && k.pool != D3DPOOL_MANAGED) continue;
            printf("=== %s %s: locks of every level, then draws\n", f.name, k.name);
            IDirect3DTexture9 *texture = dxt_create(extent, k.usage, format, k.pool);
            if (!texture) continue;
            if (texture->GetLevelCount() != 7) {
                puts("expected seven DXT mip levels");
                ++failures;
                texture->Release();
                continue;
            }
            dxt_model model = dxt_fresh(extent, texture->GetLevelCount());
            snprintf(what, sizeof(what), "%s %s whole locks", f.name, k.name);
            if (dxt_write_chain(texture, format, extent, 0, 0, model)) {
                dxt_locks(what, texture, format, extent, model);
                dxt_draw(what, texture, extent, model);
            }
            // One or two blocks of every level that has a block to leave alone.
            snprintf(what, sizeof(what), "%s %s rectangle locks", f.name, k.name);
            for (UINT level = 0; level < model.size(); ++level) {
                const LONG side = static_cast<LONG>(dxt_side(extent, level));
                if (side < 8) continue;
                const RECT rect = {4, 4, side >= 16 ? 12 : 8, 8};
                dxt_write(texture, format, extent, level, &rect, 0, 1, model);
            }
            // D3D9 records dirty regions at level zero. The rectangles just
            // rewritten in the smaller levels extend beyond the projection
            // of the top-level rectangle. Advertise the full managed chain.
            if (k.pool == D3DPOOL_MANAGED)
                CALL(texture->AddDirtyRect(nullptr));
            dxt_locks(what, texture, format, extent, model);
            dxt_draw(what, texture, extent, model);
            if (k.usage & D3DUSAGE_DYNAMIC) {
                snprintf(what, sizeof(what), "%s %s discard lock after a draw", f.name, k.name);
                if (dxt_write(texture, format, extent, 0, nullptr, D3DLOCK_DISCARD, 2, model)) {
                    dxt_locks(what, texture, format, extent, model);
                    dxt_draw(what, texture, extent, model);
                }
                const RECT cutting = {2, 2, 6, 6};
                D3DLOCKED_RECT lock = {};
                const HRESULT cut = texture->LockRect(0, &lock, &cutting, 0);
                snprintf(what, sizeof(what), "%s lock of a rectangle that cuts blocks", f.name);
                result(what, cut);
                if (SUCCEEDED(cut)) CALL(texture->UnlockRect(0));
            }
            for (UINT level = 1; level < model.size(); ++level) {
                snprintf(what, sizeof(what), "%s %s", f.name, k.name);
                dxt_probe_level(what, texture, extent, model, level,
                                k.pool == D3DPOOL_MANAGED, &f - formats);
            }
            if (managed_only) {
                texture->Release();
                continue;
            }
            IDirect3DSurface9 *level_one = nullptr, *small_target = nullptr;
            if (CALL(texture->GetSurfaceLevel(1, &level_one)) &&
                CALL(device->CreateRenderTarget(extent / 2, extent / 2, D3DFMT_A8R8G8B8,
                    D3DMULTISAMPLE_NONE, 0, FALSE, &small_target, nullptr))) {
                snprintf(what, sizeof(what), "%s %s StretchRect from level 1 to a target", f.name,
                         k.name);
                result(what, device->StretchRect(level_one, nullptr, small_target, nullptr,
                                                 D3DTEXF_NONE));
            }
            if (small_target) small_target->Release();
            if (level_one) level_one->Release();
            snprintf(what, sizeof(what), "%s %s after the probes", f.name, k.name);
            dxt_draw(what, texture, extent, model);
            texture->Release();
        }

        if (managed_only) continue;
        printf("=== %s copies that end partway through a block\n", f.name);
        IDirect3DTexture9 *dst = dxt_create(extent, D3DUSAGE_DYNAMIC, format, D3DPOOL_DEFAULT);
        IDirect3DTexture9 *src = dxt_create(extent, 0, format, D3DPOOL_SYSTEMMEM);
        IDirect3DSurface9 *dst0 = nullptr, *src0 = nullptr;
        if (!dst || !src || !CALL(dst->GetSurfaceLevel(0, &dst0)) ||
            !CALL(src->GetSurfaceLevel(0, &src0)))
            continue;
        dxt_model dst_model = dxt_fresh(extent, dst->GetLevelCount());
        dxt_model src_model = dxt_fresh(extent, src->GetLevelCount());
        dxt_write_chain(dst, format, extent, 0, 0, dst_model);
        dxt_write_chain(src, format, extent, 9, 0, src_model);
        const auto unchanged = [&](const char *name, HRESULT status) {
            char label[128];
            snprintf(label, sizeof(label), "%s %s", f.name, name);
            result(label, status);
            dxt_locks(label, dst, format, extent, dst_model);
            dxt_draw(label, dst, extent, dst_model);
        };
        {
            IDirect3DTexture9 *twelve = nullptr;
            const HRESULT made = device->CreateTexture(12, 12, 0, 0, format, D3DPOOL_SYSTEMMEM,
                                                       &twelve, nullptr);
            snprintf(what, sizeof(what), "%s create 12x12 systemmem chain", f.name);
            result(what, made);
            IDirect3DSurface9 *six = nullptr;
            if (SUCCEEDED(made) && twelve->GetLevelCount() > 1 &&
                CALL(twelve->GetSurfaceLevel(1, &six))) {
                D3DSURFACE_DESC desc = {};
                CALL(six->GetDesc(&desc));
                printf("source surface %ux%u\n", desc.Width, desc.Height);
                D3DLOCKED_RECT lock = {};
                if (CALL(six->LockRect(&lock, nullptr, 0))) {
                    for (UINT by = 0; by < 2; ++by)
                        for (UINT bx = 0; bx < 2; ++bx)
                            dxt_encode(format, dxt_value(format, 0, bx, by, 11),
                                static_cast<BYTE *>(lock.pBits) + by * lock.Pitch +
                                    bx * dxt_size(format));
                    CALL(six->UnlockRect());
                }
                const POINT origin = {0, 0}, inner = {8, 8};
                unchanged("UpdateSurface of a 6x6 source to 0,0",
                          device->UpdateSurface(six, nullptr, dst0, &origin));
                unchanged("UpdateSurface of a 6x6 source to 8,8",
                          device->UpdateSurface(six, nullptr, dst0, &inner));
            }
            if (six) six->Release();
            if (twelve) twelve->Release();
        }
        {
            const RECT six_by_six = {0, 0, 6, 6}, eight = {0, 0, 8, 8};
            const POINT origin = {0, 0}, odd = {2, 2};
            unchanged("UpdateSurface of rectangle 0,0,6,6 to 0,0",
                      device->UpdateSurface(src0, &six_by_six, dst0, &origin));
            unchanged("UpdateSurface of rectangle 0,0,8,8 to 2,2",
                      device->UpdateSurface(src0, &eight, dst0, &odd));
        }

        printf("=== %s UpdateTexture, and a destination point 4 texels off\n", f.name);
        snprintf(what, sizeof(what), "%s whole UpdateTexture", f.name);
        CALL(src->AddDirtyRect(nullptr));
        result(what, device->UpdateTexture(src, dst));
        dst_model = src_model;
        dxt_locks(what, dst, format, extent, dst_model);
        dxt_draw(what, dst, extent, dst_model);
        {
            // New blocks in the source that mark nothing dirty, then one rectangle.
            dxt_model next = src_model;
            dxt_write_chain(src, format, extent, 5, D3DLOCK_NO_DIRTY_UPDATE, next);
            const RECT dirty = {4, 4, 20, 20};
            CALL(src->AddDirtyRect(&dirty));
            snprintf(what, sizeof(what), "%s UpdateTexture of dirty 4,4,20,20", f.name);
            result(what, device->UpdateTexture(src, dst));
            // Offline rule: halve the rectangle outwards, then widen to blocks.
            std::vector<std::pair<UINT, UINT>> predicted;
            for (UINT level = 0; level < dst_model.size(); ++level) {
                const UINT side = dxt_side(extent, level);
                UINT right = (20u + (1u << level) - 1u) >> level;
                if (right > side) right = side;
                predicted.push_back({(4u >> level) / 4u, (right + 3u) / 4u});
            }
            dxt_model now = dst_model;
            dxt_changed(what, dst, format, extent, dst_model, next, predicted, now);
            dst_model = now;
            dxt_draw(what, dst, extent, dst_model);
            src_model = next;
        }
        {
            // UpdateTexture takes no point; UpdateSurface is the call that does.
            dxt_model next = dst_model;
            dxt_write_chain(src, format, extent, 6, 0, src_model);
            for (UINT by = 0; by < 4; ++by)
                for (UINT bx = 0; bx < 4; ++bx)
                    next[0][(by + 2) * dxt_across(extent, 0) + bx + 2] =
                        src_model[0][(by + 1) * dxt_across(extent, 0) + bx + 1];
            const RECT from = {4, 4, 20, 20};
            const POINT to = {8, 8};
            snprintf(what, sizeof(what), "%s UpdateSurface 4,4,20,20 to 8,8", f.name);
            result(what, device->UpdateSurface(src0, &from, dst0, &to));
            dxt_model now = dst_model;
            dxt_changed(what, dst, format, extent, dst_model, next, {{2u, 6u}}, now);
            dst_model = now;
            dxt_draw(what, dst, extent, dst_model);
        }
        result("TestCooperativeLevel", device->TestCooperativeLevel());
        if (dst0) dst0->Release();
        if (src0) src0->Release();
        dst->Release();
        src->Release();
    }
    if (managed_only) return;
    for (const auto &f : formats)
        dxt_larger_source(f.format, f.name);
}

static bool narrow_only, dxt_only;

static void run()
{
    if (dxt_only) {
        dynamic_dxt();
        return;
    }
    if (narrow_only) {
        dynamic_narrow();
        return;
    }
    IDirect3DTexture9 *system = nullptr;
    IDirect3DTexture9 *argb = make_texture(extent, D3DFMT_A8R8G8B8,
        [](UINT x, UINT y) { return texel(x, y, 0); }, &system);
    // The X byte of the X8R8G8B8 texture holds zero; sampling has to read one.
    IDirect3DTexture9 *xrgb = make_texture(extent, D3DFMT_X8R8G8B8,
        [](UINT x, UINT y) { return texel(x, y, 0) & 0x00ffffffu; });
    IDirect3DTexture9 *little = make_texture(small_extent, D3DFMT_A8R8G8B8, small_texel);
    if (!argb || !xrgb || !little) return;

    const expectation texture_pixels = [](UINT x, UINT y) { return texel(x, y, 0); };
    texture_only();
    begin(argb);
    quad(0, 0, 1, 1, 0x00000000u);
    finish("texture only", texture_pixels);

    default_stage();
    begin(argb);
    quad(0, 0, 1, 1, 0xffffffffu);
    finish("default stage, white diffuse", texture_pixels);

    const DWORD tint = 0x40ff8040u;
    begin(argb);
    quad(0, 0, 1, 1, tint);
    finish("default stage, tinted", [=](UINT x, UINT y) {
        return (modulate(texel(x, y, 0), tint) & 0x00ffffffu) | (texel(x, y, 0) & 0xff000000u);
    }, 0xffffffffu, 1);

    stage(D3DTOP_MODULATE, D3DTA_DIFFUSE, D3DTA_TEXTURE, D3DTOP_MODULATE, D3DTA_TEXTURE,
          D3DTA_DIFFUSE);
    begin(argb);
    quad(0, 0, 1, 1, tint);
    finish("modulate colour and alpha",
        [=](UINT x, UINT y) { return modulate(texel(x, y, 0), tint); }, 0xffffffffu, 1);

    stage(D3DTOP_SELECTARG2, D3DTA_TEXTURE, D3DTA_DIFFUSE, D3DTOP_SELECTARG1, D3DTA_TEXTURE,
          D3DTA_CURRENT);
    begin(argb);
    quad(0, 0, 1, 1, tint);
    finish("diffuse colour, texture alpha", [=](UINT x, UINT y) {
        return (tint & 0x00ffffffu) | (texel(x, y, 0) & 0xff000000u);
    });

    stage(D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT, D3DTOP_SELECTARG1, D3DTA_DIFFUSE,
          D3DTA_CURRENT);
    begin(argb);
    quad(0, 0, 1, 1, tint);
    finish("texture colour, diffuse alpha", [=](UINT x, UINT y) {
        return (texel(x, y, 0) & 0x00ffffffu) | (tint & 0xff000000u);
    });

    texture_only();
    begin(xrgb);
    quad(0, 0, 1, 1, 0xffffffffu);
    finish("X8R8G8B8 texture has alpha one",
        [](UINT x, UINT y) { return texel(x, y, 0) | 0xff000000u; });

    const struct { D3DTEXTUREADDRESS mode; const char *name; } modes[] = {
        {D3DTADDRESS_WRAP, "wrap"}, {D3DTADDRESS_MIRROR, "mirror"},
        {D3DTADDRESS_CLAMP, "clamp"},
    };
    for (const auto &m : modes) {
        address(m.mode);
        begin(little);
        quad(-0.5f, -0.5f, 1.5f, 1.5f, 0xffffffffu);
        char name[32];
        snprintf(name, sizeof(name), "point %s", m.name);
        finish(name, [&](UINT x, UINT y) {
            return small_texel(addressed(x, m.mode), addressed(y, m.mode));
        });
    }

    address(D3DTADDRESS_CLAMP);
    filter(D3DTEXF_LINEAR);
    begin(little);
    quad(0, 0, 1, 1, 0xffffffffu);
    finish("linear magnification", [](UINT x, UINT y) {
        return bilinear((x + 0.5f) / extent, (y + 0.5f) / extent);
    }, 0xffffffffu, 2);
    filter(D3DTEXF_POINT);
    address(D3DTADDRESS_WRAP);

    // A vertex without a diffuse colour has a white one.
    default_stage();
    begin(argb);
    {
        const float a = -0.5f, b = extent - 0.5f;
        const plain_vertex corners[4] = {
            {a, a, 0.5f, 1, 0, 0}, {b, a, 0.5f, 1, 1, 0},
            {a, b, 0.5f, 1, 0, 1}, {b, b, 0.5f, 1, 1, 1},
        };
        CALL(device->SetFVF(no_diffuse_fvf));
        CALL(device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, corners, sizeof(plain_vertex)));
    }
    finish("no diffuse in the vertex", texture_pixels);

    texture_only();
    CALL(device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE));
    CALL(device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA));
    CALL(device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA));
    begin(argb);
    quad(0, 0, 1, 1, 0xffffffffu);
    finish("alpha blended texture", [](UINT x, UINT y) {
        const DWORD source = texel(x, y, 0);
        const UINT a = source >> 24;
        DWORD out = 0;
        for (UINT c = 0; c < 3; ++c)
            out |= ((channel(source, c) * a + channel(background, c) * (255 - a) + 127) /
                    255) << (8u * c);
        return out;
    }, 0x00ffffffu, 1);
    CALL(device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE));

    // The nearer textured quad stays in front of a later, farther one.
    IDirect3DSurface9 *depth = nullptr;
    if (CALL(device->CreateDepthStencilSurface(extent, extent, D3DFMT_D24S8,
            D3DMULTISAMPLE_NONE, 0, FALSE, &depth, nullptr)) &&
        CALL(device->SetDepthStencilSurface(depth))) {
        CALL(device->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE));
        CALL(device->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, background,
                           1.0f, 0));
        CALL(device->SetTexture(0, argb));
        CALL(device->BeginScene());
        quad(0, 0, 1, 1, 0xffffffffu, 0.25f);
        CALL(device->SetTexture(0, little));
        quad(0, 0, 1, 1, 0xffffffffu, 0.75f);
        finish("textured with depth", texture_pixels);
        CALL(device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE));
        CALL(device->SetDepthStencilSurface(nullptr));
        depth->Release();
    }

    // New contents in the same texture have to be what the next draw reads.
    if (fill(system, extent, [](UINT x, UINT y) { return texel(x, y, 97); }) &&
        CALL(device->UpdateTexture(system, argb))) {
        begin(argb);
        quad(0, 0, 1, 1, 0xffffffffu);
        finish("after a second upload", [](UINT x, UINT y) { return texel(x, y, 97); });
    }

    IDirect3DTexture9 *managed = nullptr;
    if (CALL(device->CreateTexture(extent, extent, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED,
            &managed, nullptr)) &&
        fill(managed, extent, [](UINT x, UINT y) { return texel(x, y, 41); })) {
        begin(managed);
        quad(0, 0, 1, 1, 0xffffffffu);
        finish("managed texture", [](UINT x, UINT y) { return texel(x, y, 41); });
    }

    // A dynamic texture rewritten through a discard lock after a draw sampled it.
    IDirect3DTexture9 *dynamic = nullptr;
    if (CALL(device->CreateTexture(extent, extent, 1, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8,
            D3DPOOL_DEFAULT, &dynamic, nullptr))) {
        for (UINT round = 0; round < 2; ++round) {
            const UINT salt = 13u + 71u * round;
            D3DLOCKED_RECT lock = {};
            if (!CALL(dynamic->LockRect(0, &lock, nullptr, D3DLOCK_DISCARD))) break;
            for (UINT y = 0; y < extent; ++y) {
                DWORD *row = reinterpret_cast<DWORD *>(
                    static_cast<BYTE *>(lock.pBits) + y * lock.Pitch);
                for (UINT x = 0; x < extent; ++x) row[x] = texel(x, y, salt);
            }
            CALL(dynamic->UnlockRect(0));
            begin(dynamic);
            quad(0, 0, 1, 1, 0xffffffffu);
            char name[64];
            snprintf(name, sizeof(name), "dynamic texture, discard lock %u", round);
            finish(name, [=](UINT x, UINT y) { return texel(x, y, salt); });
        }
    }

    packed_formats();
    compressed_formats();

    combiners();

    render_to_texture(argb, D3DFMT_A8R8G8B8, "A8R8G8B8");
    render_to_texture(argb, D3DFMT_X8R8G8B8, "X8R8G8B8");

    // Without a texture the default stage still draws the diffuse colour.
    default_stage();
    begin(nullptr);
    quad(0, 0, 1, 1, tint);
    finish("no texture afterwards", [=](UINT, UINT) { return tint; });

    CALL(device->SetTexture(0, nullptr));
    if (dynamic) dynamic->Release();
    if (managed) managed->Release();
    little->Release();
    xrgb->Release();
    system->Release();
    argb->Release();
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0); /* keep what came before a crash */
    D3D9Options options;
    const auto parse = [](int count, char *const *args, void *) {
        if (count > 1 && args[1][0] && strncmp(args[1], "--", 2)) {
            if (!strcmp(args[0], "--capture-reference") && !reference.capture) {
                reference.capture = args[1];
                return 2;
            }
            if (!strcmp(args[0], "--compare-reference") && !reference.compare) {
                reference.compare = args[1];
                return 2;
            }
        }
        if (!strcmp(args[0], "--dynamic-narrow") && !narrow_only) {
            narrow_only = true;
            return 1;
        }
        if (!strcmp(args[0], "--dynamic-dxt") && !dxt_only) {
            dxt_only = true;
            return 1;
        }
        return 0;
    };
    if (!options.parse(argc, argv, parse, nullptr) || (narrow_only && dxt_only) ||
        ((reference.capture || reference.compare) && !dxt_only) ||
        (reference.capture && reference.compare) ||
        ((reference.capture || reference.compare) && options.common.adapter != PROBE_OURS))
        return d3d9_setup_failure("arguments");
    if (reference.capture) options.common.adapter = PROBE_BASIC_RENDER;
    if (!reference.load(dxt_schema, dxt_values))
        return d3d9_setup_failure("reference input");
    IDirect3D9 *d3d = Direct3DCreate9(D3D_SDK_VERSION);
    HWND window = CreateWindowA("STATIC", "osvgpu", WS_OVERLAPPEDWINDOW, 0, 0, 128, 128,
                                nullptr, nullptr, nullptr, nullptr);
    D3DPRESENT_PARAMETERS pp = {};
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferWidth = pp.BackBufferHeight = extent;
    pp.hDeviceWindow = window;
    if (FAILED(d3d9_create(d3d, options.common.adapter, pp, &device)))
        return d3d9_setup_failure("device creation");
    D3DDEVICE_CREATION_PARAMETERS created = {};
    if (FAILED(device->GetCreationParameters(&created)) ||
        !d3d9_reference::identify(d3d, created.AdapterOrdinal, reference.identity) ||
        !d3d9_reference::check_device(reference.identity, options.common.adapter == PROBE_BASIC_RENDER))
        return d3d9_setup_failure("device identity");
    d3d9_reference::print_caps(d3d, created.AdapterOrdinal);
    D3DCAPS9 caps = {};
    if (CALL(device->GetDeviceCaps(&caps)))
        printf("TextureOpCaps=0x%08lx MaxTextureBlendStages=%lu MaxSimultaneousTextures=%lu\n",
               caps.TextureOpCaps, caps.MaxTextureBlendStages, caps.MaxSimultaneousTextures);
    if (!CALL(device->CreateRenderTarget(extent, extent, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE,
            0, FALSE, &target, nullptr)) ||
        !CALL(device->CreateOffscreenPlainSurface(extent, extent, D3DFMT_A8R8G8B8,
            D3DPOOL_SYSTEMMEM, &readback, nullptr)) ||
        !CALL(device->SetRenderTarget(0, target)))
        return d3d9_setup_failure("render setup");
    CALL(device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE));
    CALL(device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE));
    CALL(device->SetRenderState(D3DRS_LIGHTING, FALSE));
    filter(D3DTEXF_POINT);
    address(D3DTADDRESS_WRAP);
    if (failures) return d3d9_setup_failure("render setup");
    run();
    IDirect3DSurface9 *back = nullptr;
    if (SUCCEEDED(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back))) {
        CALL(device->SetRenderTarget(0, back));
        back->Release();
    }
    if (!d3d9_drain(device)) return d3d9_setup_failure("device drain");
    if (readback) readback->Release();
    if (target) target->Release();
    const ULONG left = device->Release();
    printf("device references left=%lu\n", left);
    d3d->Release();
    DestroyWindow(window);
    if (!failures && !left && !reference.save(dxt_schema, dxt_values))
        return d3d9_setup_failure("reference output");
    printf("%s failures=%u\n", failures || left ? "FAIL" : "PASS", failures);
    return d3d9_verdict("textured draw", !failures && !left);
}
