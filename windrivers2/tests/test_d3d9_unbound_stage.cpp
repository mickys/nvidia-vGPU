// SPDX-License-Identifier: MIT
// What Wine's own Direct3D 9 (wined3d) draws when a texture stage names
// D3DTA_TEXTURE but no texture is bound: the pixel of one quad per case,
// printed, not judged. Card #242 asks whether the driver's answer (the diffuse
// colour, the specular colour added when D3DRS_SPECULARENABLE is on, stage 1
// ignored) is correct; this probe records what wined3d does. wined3d is not
// Microsoft's Direct3D 9, so what Microsoft's implementation does stays open.
// Run it on Wine's own d3d9 (wined3d) over a software OpenGL; adapter 0 is
// used, and the run refuses when it is our own driver.
// Exit 0: every call succeeded. 1: a call failed. 2: no device, or adapter 0
// is our driver (there is nothing to compare it with).
#include <windows.h>
#include <d3d9.h>
#include <cstdio>
#include <cstring>

static const UINT extent = 64;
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
    DWORD specular;
    float u, v;
};
static const DWORD fvf = D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_SPECULAR | D3DFVF_TEX1;

/* A=0x80 R=0x40 G=0x20 B=0x10; specular R=0x0a G=0x0b B=0x0c with alpha 0xcc. */
static const DWORD diffuse_colour = 0x80402010u;
static const DWORD specular_colour = 0xcc0a0b0cu;
/* A=0x7f R=0x10 G=0x30 B=0x50, set only where a case names it. */
static const DWORD factor_colour = 0x7f103050u;
/* A factor whose channels plus the specular colour's go over 0xff. */
static const DWORD overflow_factor = 0x40fefdfcu;
/* The bound texture of the last case: a single colour, alpha 0xff. */
static const DWORD bound_texel = 0xff304050u;

static IDirect3DDevice9 *device;
static IDirect3DSurface9 *target, *readback;

/* A quad over the whole target; Direct3D 9 puts pixel centres on integers. */
static void quad(DWORD specular)
{
    const float a = -0.5f, b = extent - 0.5f;
    const vertex corners[4] = {
        {a, a, 0.5f, 1, diffuse_colour, specular, 0, 0},
        {b, a, 0.5f, 1, diffuse_colour, specular, 1, 0},
        {a, b, 0.5f, 1, diffuse_colour, specular, 0, 1},
        {b, b, 0.5f, 1, diffuse_colour, specular, 1, 1},
    };
    CALL(device->SetFVF(fvf));
    CALL(device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, corners, sizeof(vertex)));
}

/* Stage 0 again as d3d9.dll leaves it at device creation: the operations and
 * the arguments this probe sets nowhere else. */
static void reset_stages()
{
    static const struct {
        UINT stage;
        D3DTEXTURESTAGESTATETYPE state;
        DWORD value;
    } defaults[] = {
        {0, D3DTSS_COLOROP, D3DTOP_DISABLE}, {0, D3DTSS_ALPHAOP, D3DTOP_DISABLE},
        {0, D3DTSS_COLORARG1, D3DTA_TEXTURE}, {0, D3DTSS_COLORARG2, D3DTA_CURRENT},
        {0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE}, {0, D3DTSS_ALPHAARG2, D3DTA_CURRENT},
        {1, D3DTSS_COLOROP, D3DTOP_DISABLE}, {1, D3DTSS_ALPHAOP, D3DTOP_DISABLE},
        {1, D3DTSS_COLORARG1, D3DTA_TEXTURE}, {1, D3DTSS_COLORARG2, D3DTA_CURRENT},
        {1, D3DTSS_ALPHAARG1, D3DTA_TEXTURE}, {1, D3DTSS_ALPHAARG2, D3DTA_CURRENT},
    };
    for (UINT i = 0; i < sizeof(defaults) / sizeof(defaults[0]); ++i)
        CALL(device->SetTextureStageState(defaults[i].stage, defaults[i].state,
                                          defaults[i].value));
    CALL(device->SetTexture(0, nullptr));
    CALL(device->SetRenderState(D3DRS_SPECULARENABLE, FALSE));
    CALL(device->SetRenderState(D3DRS_TEXTUREFACTOR, 0xffffffffu));
}

static void stage0(D3DTEXTUREOP colour, DWORD colour1, DWORD colour2,
                   D3DTEXTUREOP alpha, DWORD alpha1, DWORD alpha2)
{
    CALL(device->SetTextureStageState(0, D3DTSS_COLOROP, colour));
    CALL(device->SetTextureStageState(0, D3DTSS_COLORARG1, colour1));
    CALL(device->SetTextureStageState(0, D3DTSS_COLORARG2, colour2));
    CALL(device->SetTextureStageState(0, D3DTSS_ALPHAOP, alpha));
    CALL(device->SetTextureStageState(0, D3DTSS_ALPHAARG1, alpha1));
    CALL(device->SetTextureStageState(0, D3DTSS_ALPHAARG2, alpha2));
}

static void stage1(D3DTEXTUREOP colour, DWORD colour1, DWORD colour2)
{
    CALL(device->SetTextureStageState(1, D3DTSS_COLOROP, colour));
    CALL(device->SetTextureStageState(1, D3DTSS_COLORARG1, colour1));
    CALL(device->SetTextureStageState(1, D3DTSS_COLORARG2, colour2));
    CALL(device->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE));
}

/* Draws one quad with the current states and prints the middle pixel and
 * whether every pixel of the target is the same colour. */
static void probe(const char *name, DWORD specular)
{
    CALL(device->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff000000u, 1.0f, 0));
    CALL(device->BeginScene());
    quad(specular);
    CALL(device->EndScene());
    D3DLOCKED_RECT lock = {};
    if (!CALL(device->GetRenderTargetData(target, readback)) ||
        !CALL(readback->LockRect(&lock, nullptr, D3DLOCK_READONLY)))
        return;
    const DWORD *pixels = static_cast<const DWORD *>(lock.pBits);
    const UINT pitch = lock.Pitch / sizeof(DWORD);
    const DWORD middle = pixels[extent / 2 * pitch + extent / 2];
    bool uniform = true;
    for (UINT y = 0; y < extent && uniform; ++y)
        for (UINT x = 0; x < extent; ++x)
            if (pixels[y * pitch + x] != middle) {
                uniform = false;
                break;
            }
    printf("case %s pixel=0x%08lx uniform=%u\n", name,
           static_cast<unsigned long>(middle), uniform);
    fflush(stdout);
    CALL(readback->UnlockRect());
}

int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0); /* keep what came before a crash */
    IDirect3D9 *d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (!d3d) return 2;
    HWND window = CreateWindowA("STATIC", "osvgpu", WS_OVERLAPPEDWINDOW, 0, 0, 128, 128,
                                nullptr, nullptr, nullptr, nullptr);
    D3DPRESENT_PARAMETERS pp = {};
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferWidth = pp.BackBufferHeight = extent;
    pp.hDeviceWindow = window;
    if (FAILED(d3d->CreateDevice(0, D3DDEVTYPE_HAL, window,
            D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &device))) {
        puts("no device");
        return 2;
    }
    const bool ours = GetModuleHandleA("osvgpu-wddm-umd.dll") != nullptr;
    D3DADAPTER_IDENTIFIER9 id = {};
    if (SUCCEEDED(d3d->GetAdapterIdentifier(0, 0, &id)))
        printf("adapter 0 \"%s\" driver %s, osvgpu-wddm-umd.dll loaded=%u\n",
               id.Description, id.Driver, ours);
    if (ours) {
        puts("NO REFERENCE: adapter 0 is our own driver, so there is nothing to compare it with");
        return 2;
    }
    if (!CALL(device->CreateRenderTarget(extent, extent, D3DFMT_A8R8G8B8,
            D3DMULTISAMPLE_NONE, 0, FALSE, &target, nullptr)) ||
        !CALL(device->CreateOffscreenPlainSurface(extent, extent, D3DFMT_A8R8G8B8,
            D3DPOOL_SYSTEMMEM, &readback, nullptr)) ||
        !CALL(device->SetRenderTarget(0, target)))
        return 1;
    CALL(device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE));
    CALL(device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE));
    CALL(device->SetRenderState(D3DRS_LIGHTING, FALSE));
    CALL(device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT));
    CALL(device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT));

    /* The diffuse colour alone, so every other case has something to differ
     * from. */
    reset_stages();
    stage0(D3DTOP_SELECTARG1, D3DTA_DIFFUSE, D3DTA_CURRENT,
           D3DTOP_SELECTARG1, D3DTA_DIFFUSE, D3DTA_CURRENT);
    probe("control-diffuse", specular_colour);

    /* Stage 0 names the texture and none is bound. */
    reset_stages();
    stage0(D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT,
           D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT);
    probe("unbound-selectarg1", specular_colour);

    /* The same, as the modulate of the default stage. */
    reset_stages();
    stage0(D3DTOP_MODULATE, D3DTA_TEXTURE, D3DTA_DIFFUSE,
           D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT);
    probe("unbound-modulate", specular_colour);

    /* Stage 1 asks for the texture factor: does it run at all? */
    reset_stages();
    stage0(D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT,
           D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT);
    stage1(D3DTOP_SELECTARG1, D3DTA_TFACTOR, D3DTA_CURRENT);
    CALL(device->SetRenderState(D3DRS_TEXTUREFACTOR, factor_colour));
    probe("unbound-stage1-tfactor", specular_colour);

    /* Stage 1 modulates the colour it gets with the diffuse colour. */
    reset_stages();
    stage0(D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT,
           D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT);
    stage1(D3DTOP_MODULATE, D3DTA_CURRENT, D3DTA_DIFFUSE);
    probe("unbound-stage1-modulate-current", specular_colour);

    /* D3DRS_SPECULARENABLE on: is the second vertex colour added, and does its
     * alpha take part? */
    reset_stages();
    stage0(D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT,
           D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT);
    CALL(device->SetRenderState(D3DRS_SPECULARENABLE, TRUE));
    probe("unbound-specular", specular_colour);

    /* The same with stage 1 on: the driver draws the diffuse colour plus the
     * specular one and leaves stage 1 out; this is what card #242 asks about. */
    reset_stages();
    stage0(D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT,
           D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT);
    stage1(D3DTOP_SELECTARG1, D3DTA_TFACTOR, D3DTA_CURRENT);
    CALL(device->SetRenderState(D3DRS_TEXTUREFACTOR, factor_colour));
    CALL(device->SetRenderState(D3DRS_SPECULARENABLE, TRUE));
    probe("unbound-stage1-tfactor-specular", specular_colour);

    /* The same, with a factor whose channels plus the specular colour's go
     * over 0xff: clamping, or its absence, is shown. */
    reset_stages();
    stage0(D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT,
           D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT);
    stage1(D3DTOP_SELECTARG1, D3DTA_TFACTOR, D3DTA_CURRENT);
    CALL(device->SetRenderState(D3DRS_TEXTUREFACTOR, overflow_factor));
    CALL(device->SetRenderState(D3DRS_SPECULARENABLE, TRUE));
    probe("unbound-stage1-overflow-specular", specular_colour);

    /* A texture bound: the texel comes through, so the probe itself is shown
     * to work. */
    IDirect3DTexture9 *texture = nullptr;
    if (!CALL(device->CreateTexture(extent, extent, 1, 0, D3DFMT_A8R8G8B8,
            D3DPOOL_MANAGED, &texture, nullptr)))
        return 1;
    D3DLOCKED_RECT fill = {};
    if (!CALL(texture->LockRect(0, &fill, nullptr, 0)))
        return 1;
    for (UINT y = 0; y < extent; ++y) {
        DWORD *row = reinterpret_cast<DWORD *>(static_cast<BYTE *>(fill.pBits) +
                                               y * fill.Pitch);
        for (UINT x = 0; x < extent; ++x) row[x] = bound_texel;
    }
    CALL(texture->UnlockRect(0));
    reset_stages();
    stage0(D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT,
           D3DTOP_SELECTARG1, D3DTA_TEXTURE, D3DTA_CURRENT);
    CALL(device->SetTexture(0, texture));
    probe("bound-selectarg1", specular_colour);
    texture->Release();

    printf("constants diffuse=0x%08lx specular=0x%08lx tfactor=0x%08lx overflow=0x%08lx texel=0x%08lx\n",
           static_cast<unsigned long>(diffuse_colour),
           static_cast<unsigned long>(specular_colour),
           static_cast<unsigned long>(factor_colour),
           static_cast<unsigned long>(overflow_factor),
           static_cast<unsigned long>(bound_texel));
    puts(failures ? "unbound-stage probe: calls failed" : "unbound-stage probe: done");
    return failures ? 1 : 0;
}
