// SPDX-License-Identifier: MIT
// The D3D9 alpha test on pre-transformed draws: every compare function against
// a texture whose alpha rises by 4 per column, references at the edges, the
// alpha after the stage's modulate, untextured draws, and a depth buffer that a
// discarded pixel must not write. Each case reads the whole 64x64 target back
// and compares every pixel.
//
// Usage: test_d3d9_alpha_test [--warp-reference]
// --warp-reference uses adapter 0 instead of the NVIDIA one, to check the test
// itself against another implementation.
// Exit 0: every call succeeded with exact pixels. 1: a call failed or a pixel
// differed. 2: no device.
#include <windows.h>
#include <d3d9.h>
#include <cstdio>
#include <cstring>
#include <functional>

static const UINT extent = 64;
static const DWORD background = 0xff336699u, behind = 0xff10c030u;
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

// Alpha is 4 x column: 0 to 252.
static DWORD texel(UINT x, UINT y)
{
    return ((4u * x) << 24) | ((x * 4u) << 16) | ((y * 4u) << 8) | (((x ^ y) * 3u) & 255u);
}

static bool passes(UINT alpha, DWORD function, UINT reference)
{
    switch (function) {
    case D3DCMP_NEVER: return false;
    case D3DCMP_LESS: return alpha < reference;
    case D3DCMP_EQUAL: return alpha == reference;
    case D3DCMP_LESSEQUAL: return alpha <= reference;
    case D3DCMP_GREATER: return alpha > reference;
    case D3DCMP_NOTEQUAL: return alpha != reference;
    case D3DCMP_GREATEREQUAL: return alpha >= reference;
    default: return true;
    }
}

typedef std::function<DWORD(UINT, UINT)> expectation;

static void compare(const char *name, const expectation &expected)
{
    D3DLOCKED_RECT lock = {};
    if (!CALL(device->GetRenderTargetData(target, readback)) ||
        !CALL(readback->LockRect(&lock, nullptr, D3DLOCK_READONLY)))
        return;
    unsigned wrong = 0;
    for (UINT y = 0; y < extent; ++y) {
        const DWORD *row = reinterpret_cast<const DWORD *>(
            static_cast<const BYTE *>(lock.pBits) + y * lock.Pitch);
        for (UINT x = 0; x < extent; ++x)
            if (row[x] != expected(x, y)) {
                if (!wrong)
                    printf("  first wrong x=%u y=%u got=%08lx want=%08lx\n", x, y,
                           static_cast<unsigned long>(row[x]),
                           static_cast<unsigned long>(expected(x, y)));
                ++wrong;
            }
    }
    CALL(readback->UnlockRect());
    printf("check %s wrong=%u of %u\n", name, wrong, extent * extent);
    if (wrong) ++failures;
}

struct vertex {
    float x, y, z, rhw;
    DWORD diffuse;
    float u, v;
};

static void quad(DWORD diffuse, float z = 0.5f)
{
    const float a = -0.5f, b = extent - 0.5f;
    const vertex corners[4] = {
        {a, a, z, 1, diffuse, 0, 0}, {b, a, z, 1, diffuse, 1, 0},
        {a, b, z, 1, diffuse, 0, 1}, {b, b, z, 1, diffuse, 1, 1},
    };
    CALL(device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1));
    CALL(device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, corners, sizeof(vertex)));
}

static void begin(IDirect3DBaseTexture9 *texture)
{
    CALL(device->Clear(0, nullptr, D3DCLEAR_TARGET, background, 1.0f, 0));
    CALL(device->SetTexture(0, texture));
    CALL(device->BeginScene());
}
static void finish(const char *name, const expectation &expected)
{
    CALL(device->EndScene());
    compare(name, expected);
}

static void alpha_test(BOOL enabled, DWORD function, DWORD reference)
{
    CALL(device->SetRenderState(D3DRS_ALPHATESTENABLE, enabled));
    CALL(device->SetRenderState(D3DRS_ALPHAFUNC, function));
    CALL(device->SetRenderState(D3DRS_ALPHAREF, reference));
}

static void stage(D3DTEXTUREOP colour, D3DTEXTUREOP alpha)
{
    CALL(device->SetTextureStageState(0, D3DTSS_COLOROP, colour));
    CALL(device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE));
    CALL(device->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE));
    CALL(device->SetTextureStageState(0, D3DTSS_ALPHAOP, alpha));
    CALL(device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE));
    CALL(device->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE));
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
    IDirect3DTexture9 *texture = make_texture();
    if (!texture) return;
    stage(D3DTOP_SELECTARG1, D3DTOP_SELECTARG1);

    const char *names[] = {"", "never", "less", "equal", "lessequal", "greater", "notequal",
                           "greaterequal", "always"};
    for (DWORD function = D3DCMP_NEVER; function <= D3DCMP_ALWAYS; ++function) {
        alpha_test(TRUE, function, 128);
        begin(texture);
        quad(0xffffffffu);
        char name[64];
        snprintf(name, sizeof(name), "textured %s 128", names[function]);
        finish(name, [=](UINT x, UINT y) {
            return passes(4 * x, function, 128) ? texel(x, y) : background;
        });
    }

    // References at the ends, one no alpha equals, and one with higher bits set:
    // only the low eight count.
    const struct { DWORD function, reference; const char *name; } edges[] = {
        {D3DCMP_EQUAL, 0, "equal 0"}, {D3DCMP_EQUAL, 252, "equal 252"},
        {D3DCMP_EQUAL, 130, "equal 130, which no texel has"},
        {D3DCMP_GREATEREQUAL, 253, "greaterequal 253"}, {D3DCMP_NOTEQUAL, 255, "notequal 255"},
        {D3DCMP_LESS, 0, "less 0"}, {D3DCMP_GREATEREQUAL, 0x1280, "greaterequal 0x1280"},
    };
    for (const auto &edge : edges) {
        alpha_test(TRUE, edge.function, edge.reference);
        begin(texture);
        quad(0xffffffffu);
        finish(edge.name, [=](UINT x, UINT y) {
            return passes(4 * x, edge.function, edge.reference & 0xffu) ?
                texel(x, y) : background;
        });
    }

    // The alpha tested is the stage's result: texture x diffuse (128/255).
    stage(D3DTOP_SELECTARG1, D3DTOP_MODULATE);
    alpha_test(TRUE, D3DCMP_GREATEREQUAL, 64);
    begin(texture);
    quad(0x80ffffffu);
    CALL(device->EndScene());
    {
        D3DLOCKED_RECT lock = {};
        unsigned wrong = 0;
        if (CALL(device->GetRenderTargetData(target, readback)) &&
            CALL(readback->LockRect(&lock, nullptr, D3DLOCK_READONLY))) {
            // Which pixels were drawn; their values are the textured test's job.
            for (UINT y = 0; y < extent; ++y) {
                const DWORD *row = reinterpret_cast<const DWORD *>(
                    static_cast<const BYTE *>(lock.pBits) + y * lock.Pitch);
                for (UINT x = 0; x < extent; ++x)
                    if ((row[x] != background) != (x >= 32)) ++wrong;
            }
            CALL(readback->UnlockRect());
        }
        printf("check modulated alpha greaterequal 64 wrong=%u of %u\n", wrong,
               extent * extent);
        if (wrong) ++failures;
    }

    // Without a texture the vertex's alpha is tested.
    const DWORD half = 0x80c08040u;
    const struct { DWORD function, reference; bool drawn; const char *name; } untextured[] = {
        {D3DCMP_EQUAL, 0x80, true, "untextured equal"},
        {D3DCMP_GREATER, 0x80, false, "untextured greater"},
        {D3DCMP_LESS, 0x81, true, "untextured less"},
        {D3DCMP_NEVER, 0x80, false, "untextured never"},
        {D3DCMP_ALWAYS, 0xff, true, "untextured always"},
    };
    for (const auto &c : untextured) {
        alpha_test(TRUE, c.function, c.reference);
        begin(nullptr);
        quad(half);
        finish(c.name, [=](UINT, UINT) { return c.drawn ? half : background; });
    }

    // A discarded pixel writes no depth: the quad behind shows through there.
    stage(D3DTOP_SELECTARG1, D3DTOP_SELECTARG1);
    IDirect3DSurface9 *depth = nullptr;
    if (CALL(device->CreateDepthStencilSurface(extent, extent, D3DFMT_D24S8,
            D3DMULTISAMPLE_NONE, 0, FALSE, &depth, nullptr)) &&
        CALL(device->SetDepthStencilSurface(depth))) {
        CALL(device->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE));
        CALL(device->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, background,
                           1.0f, 0));
        CALL(device->SetTexture(0, texture));
        CALL(device->BeginScene());
        alpha_test(TRUE, D3DCMP_GREATEREQUAL, 128);
        quad(0xffffffffu, 0.25f);
        alpha_test(FALSE, D3DCMP_ALWAYS, 0);
        CALL(device->SetTexture(0, nullptr));
        quad(behind, 0.75f);
        finish("discarded pixels leave depth", [](UINT x, UINT y) {
            return x >= 32 ? texel(x, y) : behind;
        });
        CALL(device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE));
        CALL(device->SetDepthStencilSurface(nullptr));
        depth->Release();
    }

    // Disabled, the function and reference have no effect.
    alpha_test(FALSE, D3DCMP_NEVER, 128);
    begin(texture);
    quad(0xffffffffu);
    finish("disabled with never", [](UINT x, UINT y) { return texel(x, y); });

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
    D3DCAPS9 caps = {};
    if (CALL(device->GetDeviceCaps(&caps)))
        printf("AlphaCmpCaps=0x%08lx\n", caps.AlphaCmpCaps);
    if (CALL(device->CreateRenderTarget(extent, extent, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE,
            0, FALSE, &target, nullptr)) &&
        CALL(device->CreateOffscreenPlainSurface(extent, extent, D3DFMT_A8R8G8B8,
            D3DPOOL_SYSTEMMEM, &readback, nullptr)) &&
        CALL(device->SetRenderTarget(0, target))) {
        CALL(device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE));
        CALL(device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE));
        CALL(device->SetRenderState(D3DRS_LIGHTING, FALSE));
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
