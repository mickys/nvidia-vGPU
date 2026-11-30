// SPDX-License-Identifier: MIT
// D3D9 fixed-function draws of pre-transformed vertices with one texture: the
// stage 0 operations, point and linear filters, the wrap, mirror and clamp
// address modes, X8R8G8B8 alpha, blending, depth, a second upload, a managed
// texture and a dynamic one. Each case reads the whole 64x64 target back and compares every pixel
// with a value computed here.
//
// Usage: test_d3d9_textured_draw [--warp-reference]
// --warp-reference uses adapter 0 instead of the NVIDIA one, to check the test
// itself against another implementation.
// Exit 0: every call succeeded and every pixel was within the case's tolerance.
// 1: a call failed or a pixel differed. 2: no device.
#include <windows.h>
#include <d3d9.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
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

// L8, A8 and R5G6B5, each drawn one texel to a pixel with the texture alone.
static void packed_formats()
{
    const auto luminance = [](UINT x, UINT y) { return (x * 3u + y * 5u + 7u) & 255u; };
    const auto alpha = [](UINT x, UINT y) { return (x * 5u + y * 3u + 11u) & 255u; };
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

static void run()
{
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
    const bool reference = argc == 2 && !strcmp(argv[1], "--warp-reference");
    IDirect3D9 *d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (!d3d) return 2;
    UINT ordinal = reference ? 0 : D3DADAPTER_DEFAULT;
    bool found = reference;
    for (UINT i = 0; !reference && i < d3d->GetAdapterCount(); ++i) {
        D3DADAPTER_IDENTIFIER9 id = {};
        if (SUCCEEDED(d3d->GetAdapterIdentifier(i, 0, &id)) && id.VendorId == 0x10de) {
            printf("adapter %u \"%s\"\n", i, id.Description);
            ordinal = i;
            found = true;
            break;
        }
    }
    if (!found) { puts("no NVIDIA Direct3D 9 adapter"); return 2; }
    HWND window = CreateWindowA("STATIC", "osvgpu", WS_OVERLAPPEDWINDOW, 0, 0, 128, 128,
                                nullptr, nullptr, nullptr, nullptr);
    D3DPRESENT_PARAMETERS pp = {};
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferWidth = pp.BackBufferHeight = extent;
    pp.hDeviceWindow = window;
    const HRESULT created = d3d->CreateDevice(ordinal, D3DDEVTYPE_HAL, window,
        D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &device);
    if (FAILED(created)) {
        printf("CreateDevice=0x%08lx\n", static_cast<unsigned long>(created));
        return 2;
    }
    if (!reference) {
        const bool ours = GetModuleHandleA("osvgpu-wddm-umd.dll") != nullptr;
        printf("osvgpu-wddm-umd.dll loaded=%u\n", ours);
        if (!ours) ++failures;
    }
    D3DCAPS9 caps = {};
    if (CALL(device->GetDeviceCaps(&caps)))
        printf("TextureOpCaps=0x%08lx MaxTextureBlendStages=%lu MaxSimultaneousTextures=%lu\n",
               caps.TextureOpCaps, caps.MaxTextureBlendStages, caps.MaxSimultaneousTextures);
    if (CALL(device->CreateRenderTarget(extent, extent, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE,
            0, FALSE, &target, nullptr)) &&
        CALL(device->CreateOffscreenPlainSurface(extent, extent, D3DFMT_A8R8G8B8,
            D3DPOOL_SYSTEMMEM, &readback, nullptr)) &&
        CALL(device->SetRenderTarget(0, target))) {
        CALL(device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE));
        CALL(device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE));
        CALL(device->SetRenderState(D3DRS_LIGHTING, FALSE));
        filter(D3DTEXF_POINT);
        address(D3DTADDRESS_WRAP);
        run();
    }
    IDirect3DSurface9 *back = nullptr;
    if (SUCCEEDED(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back))) {
        CALL(device->SetRenderTarget(0, back));
        back->Release();
    }
    if (readback) readback->Release();
    if (target) target->Release();
    const ULONG left = device->Release();
    printf("device references left=%lu\n", left);
    d3d->Release();
    DestroyWindow(window);
    printf("%s failures=%u\n", failures || left ? "FAIL" : "PASS", failures);
    return failures || left ? 1 : 0;
}
