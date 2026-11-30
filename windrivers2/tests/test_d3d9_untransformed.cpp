// SPDX-License-Identifier: MIT
// D3D9 draws of untransformed vertices (D3DFVF_XYZ). The driver's caps claim no
// hardware vertex processing, so d3d9.dll transforms and lights them itself.
// Each case reads the whole 64x64 target back and compares every pixel with a
// value computed here. The projection maps object x and y to screen
// coordinates, and every edge lies half way between two pixel centres.
//
// Usage: test_d3d9_untransformed [--warp-reference]
// --warp-reference uses adapter 0 instead of the NVIDIA one, to check the test
// itself against another implementation.
// Exit 0: every call succeeded and every pixel was within the case's tolerance.
// 1: a call failed or a pixel differed. 2: no device.
#include <windows.h>
#include <d3d9.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>

static const UINT extent = 64;
static const DWORD background = 0xff336699u;
static unsigned failures;
static IDirect3DDevice9 *device;
static IDirect3DSurface9 *target, *readback;

static bool call(const char *what, HRESULT status)
{
    if (FAILED(status)) {
        printf("%s=0x%08lx\n", what, static_cast<unsigned long>(status));
        ++failures;
    }
    return SUCCEEDED(status);
}
#define CALL(expression) call(#expression, (expression))

static UINT channel(DWORD colour, UINT index) { return (colour >> (8u * index)) & 255u; }
static DWORD texel(UINT x, UINT y)
{
    return 0xff000000u | ((x * 4u) << 16) | ((y * 4u) << 8) | (((x ^ y) * 3u) & 255u);
}

typedef std::function<DWORD(UINT, UINT)> expectation;

static void compare(const char *name, const expectation &expected, UINT tolerance)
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
            const DWORD want = expected(x, y);
            UINT difference = 0;
            for (UINT i = 0; i < 4; ++i) {
                const UINT d = abs(static_cast<int>(channel(row[x], i)) -
                                   static_cast<int>(channel(want, i)));
                if (d > difference) difference = d;
            }
            if (difference > largest) largest = difference;
            if (difference > tolerance) {
                if (!wrong)
                    printf("  first wrong x=%u y=%u got=%08lx want=%08lx\n", x, y,
                           static_cast<unsigned long>(row[x]),
                           static_cast<unsigned long>(want));
                ++wrong;
            }
        }
    }
    CALL(readback->UnlockRect());
    printf("check %s wrong=%u of %u tolerance=%u largest=%u\n", name, wrong,
           extent * extent, tolerance, largest);
    if (wrong) ++failures;
}

// [left, right) x [top, bottom) in the given colour, the rest background.
static expectation filled(LONG left, LONG top, LONG right, LONG bottom, DWORD colour)
{
    return [=](UINT x, UINT y) {
        return static_cast<LONG>(x) >= left && static_cast<LONG>(x) < right &&
            static_cast<LONG>(y) >= top && static_cast<LONG>(y) < bottom ? colour : background;
    };
}

struct point { float x, y, z; };
// The corners of the pixel rectangle, as a triangle strip.
static void corners(point out[4], LONG left, LONG top, LONG right, LONG bottom, float z)
{
    const float l = left - 0.5f, t = top - 0.5f, r = right - 0.5f, b = bottom - 0.5f;
    out[0] = {l, t, z};
    out[1] = {r, t, z};
    out[2] = {l, b, z};
    out[3] = {r, b, z};
}

static D3DMATRIX identity()
{
    D3DMATRIX m = {};
    m._11 = m._22 = m._33 = m._44 = 1;
    return m;
}
// Object (x, y) to screen (x, y): a viewport maps -1..1 onto 0..64, and a pixel
// centre is on an integer.
static D3DMATRIX screen_projection()
{
    D3DMATRIX m = identity();
    m._11 = 2.0f / extent;
    m._22 = -2.0f / extent;
    m._41 = -1;
    m._42 = 1;
    return m;
}

static void begin()
{
    CALL(device->Clear(0, nullptr, D3DCLEAR_TARGET, background, 1.0f, 0));
    CALL(device->BeginScene());
}
static void finish(const char *name, const expectation &expected, UINT tolerance = 0)
{
    CALL(device->EndScene());
    compare(name, expected, tolerance);
}

struct coloured { point p; DWORD diffuse; };
struct lit { point p; float nx, ny, nz; DWORD diffuse; };
struct textured { point p; float u, v; };
struct tinted { point p; DWORD diffuse; float u, v; };

static void draw_coloured(LONG left, LONG top, LONG right, LONG bottom, DWORD colour)
{
    point at[4];
    corners(at, left, top, right, bottom, 0.5f);
    coloured strip[4];
    for (UINT i = 0; i < 4; ++i) strip[i] = {at[i], colour};
    CALL(device->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE));
    CALL(device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, strip, sizeof(strip[0])));
}

static void draw_lit(LONG left, LONG top, LONG right, LONG bottom, DWORD colour)
{
    point at[4];
    corners(at, left, top, right, bottom, 0.5f);
    lit strip[4];
    for (UINT i = 0; i < 4; ++i) strip[i] = {at[i], 0, 0, -1, colour};
    CALL(device->SetFVF(D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_DIFFUSE));
    CALL(device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, strip, sizeof(strip[0])));
}

static void light(float intensity)
{
    D3DMATERIAL9 material = {};
    material.Diffuse.r = material.Diffuse.g = material.Diffuse.b = 1;
    material.Diffuse.a = 1;
    D3DLIGHT9 sun = {};
    sun.Type = D3DLIGHT_DIRECTIONAL;
    sun.Diffuse.r = sun.Diffuse.g = sun.Diffuse.b = intensity;
    sun.Direction.z = 1; // towards +z; the normals face -z
    CALL(device->SetMaterial(&material));
    CALL(device->SetLight(0, &sun));
    CALL(device->LightEnable(0, TRUE));
    CALL(device->SetRenderState(D3DRS_AMBIENT, 0));
}

static IDirect3DTexture9 *make_texture()
{
    IDirect3DTexture9 *system = nullptr, *video = nullptr;
    D3DLOCKED_RECT lock = {};
    if (!CALL(device->CreateTexture(extent, extent, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM,
            &system, nullptr)) ||
        !CALL(device->CreateTexture(extent, extent, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT,
            &video, nullptr)) ||
        !CALL(system->LockRect(0, &lock, nullptr, 0)))
        return nullptr;
    for (UINT y = 0; y < extent; ++y) {
        DWORD *row = reinterpret_cast<DWORD *>(static_cast<BYTE *>(lock.pBits) + y * lock.Pitch);
        for (UINT x = 0; x < extent; ++x) row[x] = texel(x, y);
    }
    CALL(system->UnlockRect(0));
    CALL(device->UpdateTexture(system, video));
    system->Release();
    return video;
}

static void run()
{
    const D3DMATRIX one = identity(), projection = screen_projection();
    CALL(device->SetTransform(D3DTS_WORLD, &one));
    CALL(device->SetTransform(D3DTS_VIEW, &one));
    CALL(device->SetTransform(D3DTS_PROJECTION, &projection));
    CALL(device->SetRenderState(D3DRS_LIGHTING, FALSE));

    begin();
    draw_coloured(8, 4, 40, 28, 0xff10c030u);
    finish("unlit colour", filled(8, 4, 40, 28, 0xff10c030u));

    D3DMATRIX moved = identity();
    moved._41 = 10;
    moved._42 = 20;
    CALL(device->SetTransform(D3DTS_WORLD, &moved));
    begin();
    draw_coloured(8, 4, 40, 28, 0xffc08040u);
    finish("world translation", filled(18, 24, 50, 48, 0xffc08040u));
    CALL(device->SetTransform(D3DTS_WORLD, &one));

    // The runtime has to clip this one against the viewport.
    begin();
    draw_coloured(-20, -12, 40, 28, 0xff4050e0u);
    finish("clipped at two edges", filled(0, 0, 40, 28, 0xff4050e0u));

    CALL(device->SetRenderState(D3DRS_LIGHTING, TRUE));
    light(1.0f);
    begin();
    draw_lit(8, 4, 56, 60, 0xff80c040u);
    finish("lit head on", filled(8, 4, 56, 60, 0xff80c040u), 1);

    light(0.5f);
    begin();
    draw_lit(8, 4, 56, 60, 0xff80c040u);
    finish("lit at half intensity", filled(8, 4, 56, 60, 0xff406020u), 1);
    CALL(device->SetRenderState(D3DRS_LIGHTING, FALSE));

    // From a vertex buffer, and indexed from buffers.
    {
        point at[4];
        corners(at, 12, 16, 52, 48, 0.5f);
        coloured vertices[4];
        for (UINT i = 0; i < 4; ++i) vertices[i] = {at[i], 0xffe0e040u};
        const WORD indices[6] = {0, 1, 2, 2, 1, 3};
        IDirect3DVertexBuffer9 *vb = nullptr;
        IDirect3DIndexBuffer9 *ib = nullptr;
        void *bytes = nullptr;
        if (CALL(device->CreateVertexBuffer(sizeof(vertices), D3DUSAGE_WRITEONLY,
                D3DFVF_XYZ | D3DFVF_DIFFUSE, D3DPOOL_DEFAULT, &vb, nullptr)) &&
            CALL(device->CreateIndexBuffer(sizeof(indices), D3DUSAGE_WRITEONLY,
                D3DFMT_INDEX16, D3DPOOL_DEFAULT, &ib, nullptr)) &&
            CALL(vb->Lock(0, 0, &bytes, 0))) {
            memcpy(bytes, vertices, sizeof(vertices));
            CALL(vb->Unlock());
            CALL(ib->Lock(0, 0, &bytes, 0));
            memcpy(bytes, indices, sizeof(indices));
            CALL(ib->Unlock());
            CALL(device->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE));
            CALL(device->SetStreamSource(0, vb, 0, sizeof(coloured)));
            begin();
            CALL(device->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2));
            finish("vertex buffer", filled(12, 16, 52, 48, 0xffe0e040u));
            CALL(device->SetIndices(ib));
            begin();
            CALL(device->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 4, 0, 2));
            finish("indexed from buffers", filled(12, 16, 52, 48, 0xffe0e040u));
        }
        device->SetStreamSource(0, nullptr, 0, 0);
        device->SetIndices(nullptr);
        if (ib) ib->Release();
        if (vb) vb->Release();
    }

    IDirect3DTexture9 *texture = make_texture();
    if (!texture) return;
    CALL(device->SetTexture(0, texture));
    CALL(device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT));
    CALL(device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT));

    point whole[4];
    corners(whole, 0, 0, extent, extent, 0.5f);
    const float uv[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
    {
        textured strip[4];
        for (UINT i = 0; i < 4; ++i) strip[i] = {whole[i], uv[i][0], uv[i][1]};
        begin();
        CALL(device->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1));
        CALL(device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, strip, sizeof(strip[0])));
        finish("textured, no diffuse", [](UINT x, UINT y) { return texel(x, y); });
    }
    {
        const DWORD tint = 0xff80ffc0u;
        tinted strip[4];
        for (UINT i = 0; i < 4; ++i) strip[i] = {whole[i], tint, uv[i][0], uv[i][1]};
        begin();
        CALL(device->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1));
        CALL(device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, strip, sizeof(strip[0])));
        finish("textured and tinted", [=](UINT x, UINT y) {
            DWORD out = 0;
            for (UINT i = 0; i < 4; ++i)
                out |= ((channel(texel(x, y), i) * channel(tint, i) + 127u) / 255u) << (8u * i);
            return out;
        }, 1);
    }
    {
        // w = z, so rhw is not one: the same rectangle twice as far away and
        // twice as large.
        D3DMATRIX perspective = {};
        perspective._11 = 2.0f / extent;
        perspective._22 = -2.0f / extent;
        perspective._31 = -1;
        perspective._32 = 1;
        perspective._33 = 0.25f;
        perspective._34 = 1;
        CALL(device->SetTransform(D3DTS_PROJECTION, &perspective));
        textured strip[4];
        for (UINT i = 0; i < 4; ++i)
            strip[i] = {{whole[i].x * 2, whole[i].y * 2, 2}, uv[i][0], uv[i][1]};
        begin();
        CALL(device->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1));
        CALL(device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, strip, sizeof(strip[0])));
        finish("textured with perspective divide",
               [](UINT x, UINT y) { return texel(x, y); });
        CALL(device->SetTransform(D3DTS_PROJECTION, &projection));
    }

    // Lit and textured: the default stage multiplies the two.
    CALL(device->SetRenderState(D3DRS_LIGHTING, TRUE));
    light(0.5f);
    {
        struct { point p; float nx, ny, nz, u, v; } strip[4];
        for (UINT i = 0; i < 4; ++i)
            strip[i] = {whole[i], 0, 0, -1, uv[i][0], uv[i][1]};
        begin();
        CALL(device->SetFVF(D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_TEX1));
        CALL(device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, strip, sizeof(strip[0])));
        finish("lit and textured", [](UINT x, UINT y) {
            DWORD out = 0xff000000u;
            for (UINT i = 0; i < 3; ++i)
                out |= ((channel(texel(x, y), i) + 1u) / 2u) << (8u * i);
            return out;
        }, 1);
    }
    CALL(device->SetRenderState(D3DRS_LIGHTING, FALSE));
    CALL(device->SetTexture(0, nullptr));
    texture->Release();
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
    if (CALL(device->CreateRenderTarget(extent, extent, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE,
            0, FALSE, &target, nullptr)) &&
        CALL(device->CreateOffscreenPlainSurface(extent, extent, D3DFMT_A8R8G8B8,
            D3DPOOL_SYSTEMMEM, &readback, nullptr)) &&
        CALL(device->SetRenderTarget(0, target))) {
        CALL(device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE));
        CALL(device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE));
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
