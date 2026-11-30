// SPDX-License-Identifier: MIT
// Ordinary Direct3D 9 calls against the HAL driver. A null entry in the driver's
// device table makes d3d9.dll call address 0, so each group of calls runs in its
// own process: a crash names its group and does not hide the others.
//
// Usage: test_d3d9_app_calls <group> [--warp-reference]
// The group "indexed-up" draws with DrawIndexedPrimitiveUP and compares every
// pixel. The other groups only report each call's result and then draw once,
// since a driver's refusal can surface on a later call.
// --warp-reference uses adapter 0 instead of the NVIDIA one.
// Exit 0: no call failed unexpectedly and no pixel differed. 1: a pixel
// differed or the final draw failed. 2: no device. A crash gives its own code.
#include <windows.h>
#include <d3d9.h>
#include <cstdio>
#include <cstring>
#include <string>

static const UINT extent = 64;
static const DWORD background = 0xff336699u;
static unsigned failures;
static IDirect3D9 *d3d;
static IDirect3DDevice9 *device;
static IDirect3DSurface9 *target, *readback;

static HRESULT show(const char *what, HRESULT status)
{
    printf("  %s=0x%08lx\n", what, static_cast<unsigned long>(status));
    return status;
}
#define SHOW(expression) show(#expression, (expression))
static void must(const char *what, HRESULT status)
{
    if (FAILED(status)) {
        show(what, status);
        ++failures;
    }
}
#define MUST(expression) must(#expression, (expression))

struct vertex {
    float x, y, z, rhw;
    DWORD diffuse;
};
static const DWORD fvf = D3DFVF_XYZRHW | D3DFVF_DIFFUSE;

// The target has to be the background except [left, right) x [top, bottom).
static void compare(const char *name, UINT left, UINT top, UINT right, UINT bottom,
                    DWORD colour)
{
    D3DLOCKED_RECT lock = {};
    if (FAILED(device->GetRenderTargetData(target, readback)) ||
        FAILED(readback->LockRect(&lock, nullptr, D3DLOCK_READONLY))) {
        printf("check %s: no readback\n", name);
        ++failures;
        return;
    }
    unsigned wrong = 0;
    for (UINT y = 0; y < extent; ++y) {
        const DWORD *row = reinterpret_cast<const DWORD *>(
            static_cast<const BYTE *>(lock.pBits) + y * lock.Pitch);
        for (UINT x = 0; x < extent; ++x) {
            const bool inside = x >= left && x < right && y >= top && y < bottom;
            const DWORD want = inside ? colour : background;
            if (row[x] != want) {
                if (!wrong)
                    printf("  first wrong x=%u y=%u got=%08lx want=%08lx\n", x, y, row[x], want);
                ++wrong;
            }
        }
    }
    readback->UnlockRect();
    printf("check %s wrong=%u of %u\n", name, wrong, extent * extent);
    if (wrong) ++failures;
}

// Corners of [left, right) x [top, bottom); pixel centres are on integers.
static void rectangle(vertex out[4], float left, float top, float right, float bottom,
                      DWORD colour)
{
    const float l = left - 0.5f, t = top - 0.5f, r = right - 0.5f, b = bottom - 0.5f;
    out[0] = {l, t, 0.5f, 1, colour};
    out[1] = {r, t, 0.5f, 1, colour};
    out[2] = {l, b, 0.5f, 1, colour};
    out[3] = {r, b, 0.5f, 1, colour};
}

static void clear_and_begin()
{
    MUST(device->Clear(0, nullptr, D3DCLEAR_TARGET, background, 1.0f, 0));
    MUST(device->BeginScene());
}

static void final_draw(const char *name)
{
    vertex quad[4];
    rectangle(quad, 8, 8, 40, 24, 0xff10c030u);
    device->SetTexture(0, nullptr);
    device->SetRenderState(D3DRS_LIGHTING, FALSE);
    device->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
    clear_and_begin();
    MUST(device->SetFVF(fvf));
    MUST(device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(vertex)));
    MUST(device->EndScene());
    compare(name, 8, 8, 40, 24, 0xff10c030u);
}

static void indexed_up()
{
    // Vertices the indices skip hold a rectangle that would show if read.
    vertex vertices[10];
    vertex quad[4];
    for (auto &v : vertices) v = {-0.5f, -0.5f, 0.5f, 1, 0xffff00ffu};
    rectangle(quad, 4, 6, 36, 30, 0xffc08040u);
    const UINT where[4] = {7, 2, 9, 4};
    for (UINT i = 0; i < 4; ++i) vertices[where[i]] = quad[i];
    const WORD list16[] = {7, 2, 9, 9, 2, 4};
    clear_and_begin();
    MUST(device->SetFVF(fvf));
    MUST(device->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 2, 8, 2, list16, D3DFMT_INDEX16,
                                        vertices, sizeof(vertex)));
    MUST(device->EndScene());
    compare("indexed UP, 16-bit list", 4, 6, 36, 30, 0xffc08040u);

    const DWORD strip32[] = {7, 2, 9, 4};
    clear_and_begin();
    MUST(device->DrawIndexedPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, 8, 2, strip32,
                                        D3DFMT_INDEX32, vertices, sizeof(vertex)));
    MUST(device->EndScene());
    compare("indexed UP, 32-bit strip", 4, 6, 36, 30, 0xffc08040u);

    const WORD fan16[] = {7, 2, 4, 9};
    clear_and_begin();
    MUST(device->DrawIndexedPrimitiveUP(D3DPT_TRIANGLEFAN, 2, 8, 2, fan16, D3DFMT_INDEX16,
                                        vertices, sizeof(vertex)));
    MUST(device->EndScene());
    compare("indexed UP, 16-bit fan", 4, 6, 36, 30, 0xffc08040u);

    // After a draw from application memory, one from buffers.
    IDirect3DVertexBuffer9 *vb = nullptr;
    IDirect3DIndexBuffer9 *ib = nullptr;
    void *bytes = nullptr;
    MUST(device->CreateVertexBuffer(sizeof(vertices), D3DUSAGE_WRITEONLY, fvf,
                                    D3DPOOL_DEFAULT, &vb, nullptr));
    MUST(device->CreateIndexBuffer(sizeof(list16), D3DUSAGE_WRITEONLY, D3DFMT_INDEX16,
                                   D3DPOOL_DEFAULT, &ib, nullptr));
    if (vb && ib) {
        MUST(vb->Lock(0, 0, &bytes, 0));
        memcpy(bytes, vertices, sizeof(vertices));
        MUST(vb->Unlock());
        MUST(ib->Lock(0, 0, &bytes, 0));
        memcpy(bytes, list16, sizeof(list16));
        MUST(ib->Unlock());
        clear_and_begin();
        MUST(device->SetStreamSource(0, vb, 0, sizeof(vertex)));
        MUST(device->SetIndices(ib));
        MUST(device->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 2, 8, 0, 2));
        MUST(device->EndScene());
        compare("indexed from buffers", 4, 6, 36, 30, 0xffc08040u);
        device->SetStreamSource(0, nullptr, 0, 0);
        device->SetIndices(nullptr);
    }
    if (ib) ib->Release();
    if (vb) vb->Release();
}

static void validate()
{
    DWORD passes = 0;
    SHOW(device->ValidateDevice(&passes));
    printf("  passes=%lu\n", passes);
}

static void transforms()
{
    D3DMATRIX identity = {};
    identity._11 = identity._22 = identity._33 = identity._44 = 1;
    SHOW(device->SetTransform(D3DTS_WORLD, &identity));
    SHOW(device->SetTransform(D3DTS_VIEW, &identity));
    SHOW(device->SetTransform(D3DTS_PROJECTION, &identity));
    SHOW(device->MultiplyTransform(D3DTS_WORLD, &identity));
    SHOW(device->SetTransform(D3DTS_TEXTURE0, &identity));
}

static void lighting()
{
    D3DMATERIAL9 material = {};
    material.Diffuse.r = material.Diffuse.a = 1;
    D3DLIGHT9 light = {};
    light.Type = D3DLIGHT_DIRECTIONAL;
    light.Diffuse.r = light.Diffuse.g = light.Diffuse.b = 1;
    light.Direction.z = 1;
    SHOW(device->SetMaterial(&material));
    SHOW(device->SetLight(0, &light));
    SHOW(device->LightEnable(0, TRUE));
    SHOW(device->SetRenderState(D3DRS_AMBIENT, 0x00202020));
}

// Untransformed vertices: the runtime transforms and lights them itself.
static void untransformed()
{
    struct { float x, y, z, nx, ny, nz; DWORD diffuse; } corners[4] = {
        {-0.5f, 0.5f, 0.5f, 0, 0, -1, 0xff80ff80u}, {0.5f, 0.5f, 0.5f, 0, 0, -1, 0xff80ff80u},
        {-0.5f, -0.5f, 0.5f, 0, 0, -1, 0xff80ff80u}, {0.5f, -0.5f, 0.5f, 0, 0, -1, 0xff80ff80u},
    };
    transforms();
    lighting();
    SHOW(device->SetRenderState(D3DRS_LIGHTING, TRUE));
    SHOW(device->BeginScene());
    SHOW(device->SetFVF(D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_DIFFUSE));
    SHOW(device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, corners, sizeof(corners[0])));
    SHOW(device->EndScene());
}

static void clip_plane()
{
    const float plane[4] = {1, 0, 0, 0};
    SHOW(device->SetClipPlane(0, plane));
    SHOW(device->SetRenderState(D3DRS_CLIPPLANEENABLE, 1));
}

static void state_blocks()
{
    IDirect3DStateBlock9 *all = nullptr, *recorded = nullptr;
    if (SUCCEEDED(SHOW(device->CreateStateBlock(D3DSBT_ALL, &all)))) {
        SHOW(all->Capture());
        SHOW(all->Apply());
        all->Release();
    }
    SHOW(device->BeginStateBlock());
    device->SetRenderState(D3DRS_ZENABLE, FALSE);
    if (SUCCEEDED(SHOW(device->EndStateBlock(&recorded)))) {
        SHOW(recorded->Apply());
        recorded->Release();
    }
}

static void queries()
{
    const struct { D3DQUERYTYPE type; const char *name; } kinds[] = {
        {D3DQUERYTYPE_EVENT, "event"}, {D3DQUERYTYPE_OCCLUSION, "occlusion"},
        {D3DQUERYTYPE_TIMESTAMP, "timestamp"}, {D3DQUERYTYPE_VCACHE, "vcache"},
    };
    for (const auto &kind : kinds) {
        IDirect3DQuery9 *query = nullptr;
        const HRESULT status = device->CreateQuery(kind.type, &query);
        printf("  CreateQuery(%s)=0x%08lx\n", kind.name, static_cast<unsigned long>(status));
        if (FAILED(status) || !query) continue;
        if (kind.type == D3DQUERYTYPE_OCCLUSION) SHOW(query->Issue(D3DISSUE_BEGIN));
        SHOW(query->Issue(D3DISSUE_END));
        DWORD data[4] = {};
        HRESULT got = S_FALSE;
        for (int i = 0; i < 200 && got == S_FALSE; ++i) {
            got = query->GetData(data, query->GetDataSize(), D3DGETDATA_FLUSH);
            if (got == S_FALSE) Sleep(5);
        }
        SHOW(got);
        query->Release();
    }
}

static void palettes()
{
    // Without D3DPTEXTURECAPS_ALPHAPALETTE every alpha (peFlags) has to be 0xff.
    PALETTEENTRY entries[256] = {};
    for (PALETTEENTRY &entry : entries) entry.peFlags = 0xff;
    SHOW(device->SetPaletteEntries(0, entries));
    SHOW(device->SetCurrentTexturePalette(0));
}

static void shaders_off()
{
    SHOW(device->SetPixelShader(nullptr));
    SHOW(device->SetVertexShader(nullptr));
}

static void miscellaneous()
{
    SHOW(device->SetNPatchMode(0));
    D3DCLIPSTATUS9 clip = {};
    SHOW(device->SetClipStatus(&clip));
    SHOW(device->SetSoftwareVertexProcessing(TRUE));
    SHOW(device->SetStreamSourceFreq(0, 1));
    D3DGAMMARAMP ramp = {};
    for (UINT i = 0; i < 256; ++i)
        ramp.red[i] = ramp.green[i] = ramp.blue[i] = static_cast<WORD>(i * 257);
    device->SetGammaRamp(0, D3DSGR_NO_CALIBRATION, &ramp);
    SHOW(device->EvictManagedResources());
    printf("  GetAvailableTextureMem=%u\n", device->GetAvailableTextureMem());
    SHOW(device->SetDepthStencilSurface(nullptr));
    RECT scissor = {0, 0, 64, 64};
    SHOW(device->SetScissorRect(&scissor));
}

static void automatic_mips()
{
    IDirect3DTexture9 *texture = nullptr;
    if (SUCCEEDED(SHOW(device->CreateTexture(64, 64, 0, D3DUSAGE_AUTOGENMIPMAP,
            D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &texture, nullptr)))) {
        texture->GenerateMipSubLevels();
        puts("  GenerateMipSubLevels returned");
        texture->Release();
    }
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0); /* keep what came before a crash */
    if (argc < 2) return 2;
    const std::string group = argv[1];
    const bool reference = argc == 3 && !strcmp(argv[2], "--warp-reference");
    d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (!d3d) return 2;
    UINT ordinal = reference ? 0 : D3DADAPTER_DEFAULT;
    bool found = reference;
    for (UINT i = 0; !reference && i < d3d->GetAdapterCount(); ++i) {
        D3DADAPTER_IDENTIFIER9 id = {};
        if (SUCCEEDED(d3d->GetAdapterIdentifier(i, 0, &id)) && id.VendorId == 0x10de) {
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
    if (!reference && !GetModuleHandleA("osvgpu-wddm-umd.dll")) {
        puts("osvgpu-wddm-umd.dll is not loaded");
        return 2;
    }
    printf("group %s\n", group.c_str());
    MUST(device->CreateRenderTarget(extent, extent, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0,
                                    FALSE, &target, nullptr));
    MUST(device->CreateOffscreenPlainSurface(extent, extent, D3DFMT_A8R8G8B8,
                                             D3DPOOL_SYSTEMMEM, &readback, nullptr));
    MUST(device->SetRenderTarget(0, target));
    MUST(device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE));
    MUST(device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE));
    MUST(device->SetRenderState(D3DRS_LIGHTING, FALSE));

    if (group == "indexed-up") indexed_up();
    else if (group == "validate") validate();
    else if (group == "transforms") transforms();
    else if (group == "lighting") lighting();
    else if (group == "untransformed") untransformed();
    else if (group == "clip-plane") clip_plane();
    else if (group == "state-blocks") state_blocks();
    else if (group == "queries") queries();
    else if (group == "palettes") palettes();
    else if (group == "shaders-off") shaders_off();
    else if (group == "miscellaneous") miscellaneous();
    else if (group == "automatic-mips") automatic_mips();
    else { puts("unknown group"); return 2; }

    final_draw("draw afterwards");
    IDirect3DSurface9 *back = nullptr;
    if (SUCCEEDED(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back))) {
        device->SetRenderTarget(0, back);
        back->Release();
    }
    if (readback) readback->Release();
    if (target) target->Release();
    const ULONG left = device->Release();
    d3d->Release();
    DestroyWindow(window);
    printf("%s %s failures=%u references=%lu\n", failures || left ? "FAIL" : "PASS",
           group.c_str(), failures, left);
    return failures || left ? 1 : 0;
}
