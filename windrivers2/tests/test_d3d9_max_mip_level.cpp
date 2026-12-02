// SPDX-License-Identifier: MIT
// Which level of a mip chain a Direct3D 9 draw samples when there is no mip
// filter (cards #246 and #273). Every texel of every level of a chain says which
// level it is in and where, so a wrong level, pitch or offset shows. Each case
// draws one quad over a 64x64 target, reads the whole target back and compares
// it with the values computed here.
//
// Cases: D3DSAMP_MAXMIPLEVEL 0 to 6 on a 65x9 and a 64x16 chain (point, clamp);
// levels 0, 1, 2 and 6 with wrap, mirror and clamp coordinates from -0.5 to 1.5;
// levels 0, 1 and 3 with linear filtering; a managed chain; a managed chain under
// SetLOD(2). Then two states card #246 refuses, MAXMIPLEVEL 7 and a point mip
// filter: what the draw returns is printed and not judged, and a level 0 draw
// after each must still be right.
//
// A pixel whose coordinate is within 1/64 of a texel of a point-sampled texel
// edge is not compared; the line says how many were.
//
// Usage: test_d3d9_max_mip_level [--adapter0 | --warp-on12] [--setlod-only]
// --setlod-only changes the LOD of one bound managed texture and reads each draw.
// By default the NVIDIA adapter is used, and our driver must be loaded.
// --adapter0 uses adapter 0 as a reference: where it loads our driver, as on a
// guest whose only display is the vGPU, it says so and exits 2.
// --warp-on12 makes the Direct3D 9 object through Direct3DCreate9On12 over a
// Direct3D 12 WARP device.
// Exit 0: every judged case was right. 1: one was not. 2: no device.
#include <windows.h>
#include <d3d9.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <cmath>
#include <cstdio>
#include <cstring>

static const UINT extent = 64;
static const DWORD background = 0xff336699u;
static unsigned failures, judged;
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

static UINT side(UINT base, UINT level) { return base >> level ? base >> level : 1; }

// Red names the level, green the column and blue the row.
static DWORD texel(UINT level, UINT x, UINT y)
{
    return 0xff000000u | ((level * 36u + 10u) << 16) | ((x * 3u + 1u) << 8) | (y * 15u + 2u);
}

struct chain {
    UINT width, height, levels;
    IDirect3DTexture9 *texture;
};

static bool fill_levels(IDirect3DTexture9 *texture, const chain &c)
{
    for (UINT level = 0; level < c.levels; ++level) {
        D3DLOCKED_RECT lock = {};
        if (!CALL(texture->LockRect(level, &lock, nullptr, 0))) return false;
        for (UINT y = 0; y < side(c.height, level); ++y) {
            DWORD *row = reinterpret_cast<DWORD *>(static_cast<BYTE *>(lock.pBits) + y * lock.Pitch);
            for (UINT x = 0; x < side(c.width, level); ++x) row[x] = texel(level, x, y);
        }
        if (!CALL(texture->UnlockRect(level))) return false;
    }
    return true;
}

// A full chain: managed, or in the default pool filled through a system one.
static bool make_chain(chain &c, D3DPOOL pool)
{
    c.texture = nullptr;
    if (!CALL(device->CreateTexture(c.width, c.height, 0, 0, D3DFMT_A8R8G8B8, pool, &c.texture,
            nullptr)))
        return false;
    c.levels = c.texture->GetLevelCount();
    printf("chain %ux%u pool=%d levels=%lu\n", c.width, c.height, static_cast<int>(pool),
           static_cast<unsigned long>(c.levels));
    if (pool == D3DPOOL_MANAGED) return fill_levels(c.texture, c);
    IDirect3DTexture9 *system = nullptr;
    if (!CALL(device->CreateTexture(c.width, c.height, 0, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM,
            &system, nullptr)))
        return false;
    const bool filled = fill_levels(system, c) && CALL(device->UpdateTexture(system, c.texture));
    system->Release();
    return filled;
}

static int address(int index, int size, D3DTEXTUREADDRESS mode)
{
    if (mode == D3DTADDRESS_CLAMP) return index < 0 ? 0 : index >= size ? size - 1 : index;
    if (mode == D3DTADDRESS_WRAP) return ((index % size) + size) % size;
    const int period = ((index % (2 * size)) + 2 * size) % (2 * size);
    return period < size ? period : 2 * size - 1 - period;
}

static UINT channel(DWORD colour, UINT index) { return (colour >> (8u * index)) & 255u; }

struct view {
    float low, high; // texture coordinates at the quad's two edges, both axes
    D3DTEXTUREADDRESS mode;
    D3DTEXTUREFILTERTYPE filter;
};
static const view inside = {0.0f, 1.0f, D3DTADDRESS_CLAMP, D3DTEXF_POINT};

// The expected pixel, or false where a point sample is too close to a texel edge.
static bool expected(const chain &c, UINT level, const view &v, UINT px, UINT py, DWORD *out)
{
    const int w = static_cast<int>(side(c.width, level));
    const int h = static_cast<int>(side(c.height, level));
    const double u = v.low + (px + 0.5) * (v.high - v.low) / extent;
    const double t = v.low + (py + 0.5) * (v.high - v.low) / extent;
    if (v.filter == D3DTEXF_POINT) {
        const double x = u * w, y = t * h;
        if (fabs(x - floor(x + 0.5)) < 1.0 / 64 || fabs(y - floor(y + 0.5)) < 1.0 / 64)
            return false;
        *out = texel(level, address(static_cast<int>(floor(x)), w, v.mode),
                     address(static_cast<int>(floor(y)), h, v.mode));
        return true;
    }
    const double x = u * w - 0.5, y = t * h - 0.5;
    const int x0 = static_cast<int>(floor(x)), y0 = static_cast<int>(floor(y));
    const double fx = x - x0, fy = y - y0;
    DWORD result = 0;
    for (UINT i = 0; i < 4; ++i) {
        double sum = 0;
        for (UINT corner = 0; corner < 4; ++corner) {
            const int cx = address(x0 + static_cast<int>(corner & 1), w, v.mode);
            const int cy = address(y0 + static_cast<int>(corner >> 1), h, v.mode);
            sum += channel(texel(level, cx, cy), i) * ((corner & 1) ? fx : 1 - fx) *
                   ((corner >> 1) ? fy : 1 - fy);
        }
        result |= static_cast<DWORD>(sum + 0.5) << (8u * i);
    }
    *out = result;
    return true;
}

struct vertex { float x, y, z, rhw, u, v; };

// Draws the quad and returns what DrawPrimitiveUP said.
static HRESULT draw(IDirect3DTexture9 *texture, const view &v, bool bind = true)
{
    const float a = -0.5f, b = extent - 0.5f;
    const vertex corners[4] = {{a, a, 0.5f, 1, v.low, v.low}, {b, a, 0.5f, 1, v.high, v.low},
                               {a, b, 0.5f, 1, v.low, v.high}, {b, b, 0.5f, 1, v.high, v.high}};
    CALL(device->Clear(0, nullptr, D3DCLEAR_TARGET, background, 1.0f, 0));
    if (bind) CALL(device->SetTexture(0, texture));
    CALL(device->SetSamplerState(0, D3DSAMP_MINFILTER, v.filter));
    CALL(device->SetSamplerState(0, D3DSAMP_MAGFILTER, v.filter));
    CALL(device->SetSamplerState(0, D3DSAMP_ADDRESSU, v.mode));
    CALL(device->SetSamplerState(0, D3DSAMP_ADDRESSV, v.mode));
    CALL(device->BeginScene());
    CALL(device->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1));
    const HRESULT drawn = device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, corners, sizeof(vertex));
    CALL(device->EndScene());
    return drawn;
}

// Reads the target and compares it with level `level` of the chain.
static void compare(const char *name, const chain &c, UINT level, const view &v)
{
    D3DLOCKED_RECT lock = {};
    ++judged;
    if (!CALL(device->GetRenderTargetData(target, readback)) ||
        !CALL(readback->LockRect(&lock, nullptr, D3DLOCK_READONLY)))
        return;
    // Point samples copy a texel; the hardware's linear weights may differ a little.
    const UINT tolerance = v.filter == D3DTEXF_POINT ? 0 : 2;
    unsigned wrong = 0, skipped = 0, largest = 0, untouched = 0;
    for (UINT y = 0; y < extent; ++y) {
        const DWORD *row = reinterpret_cast<const DWORD *>(
            static_cast<const BYTE *>(lock.pBits) + y * lock.Pitch);
        for (UINT x = 0; x < extent; ++x) {
            DWORD want = 0;
            untouched += row[x] == background;
            if (!expected(c, level, v, x, y, &want)) { ++skipped; continue; }
            UINT difference = 0;
            for (UINT i = 0; i < 4; ++i) {
                const int d = static_cast<int>(channel(row[x], i)) - static_cast<int>(channel(want, i));
                if (static_cast<UINT>(d < 0 ? -d : d) > difference) difference = d < 0 ? -d : d;
            }
            if (difference > largest) largest = difference;
            if (difference > tolerance && !wrong++)
                printf("  first wrong x=%u y=%u got=%08lx want=%08lx\n", x, y,
                       static_cast<unsigned long>(row[x]), static_cast<unsigned long>(want));
        }
    }
    CALL(readback->UnlockRect());
    const bool ok = !wrong && skipped < extent * extent / 4;
    printf("%s %s: wrong=%u skipped=%u untouched=%u tolerance=%u largest=%u\n",
           ok ? "ok  " : "FAIL", name, wrong, skipped, untouched, tolerance, largest);
    if (!ok) ++failures;
}

static void level_case(const chain &c, UINT level, const view &v, const char *what)
{
    char name[96];
    snprintf(name, sizeof(name), "%ux%u level %u %s", c.width, c.height, level, what);
    CALL(device->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, level));
    const HRESULT drawn = draw(c.texture, v);
    if (FAILED(drawn)) {
        printf("FAIL %s: DrawPrimitiveUP=0x%08lx\n", name, static_cast<unsigned long>(drawn));
        ++failures;
        ++judged;
        return;
    }
    compare(name, c, level, v);
}

// Keep the texture bound so the runtime must apply SetLOD without another
// application SetTexture or MAXMIPLEVEL call between draws.
static void run_setlod_cases()
{
    chain managed = {65, 9, 0, nullptr};
    if (make_chain(managed, D3DPOOL_MANAGED) &&
        CALL(device->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, 0)) &&
        CALL(device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE)) &&
        CALL(device->SetTexture(0, managed.texture))) {
        const DWORD requested[] = {0, 2, MAXDWORD, 0};
        for (DWORD lod : requested) {
            const DWORD level = lod < managed.levels ? lod : managed.levels - 1;
            const DWORD returned = managed.texture->SetLOD(lod);
            const DWORD actual = managed.texture->GetLOD();
            printf("SetLOD(%lu) returned %lu, GetLOD=%lu, expected=%lu\n",
                   static_cast<unsigned long>(lod), static_cast<unsigned long>(returned),
                   static_cast<unsigned long>(actual), static_cast<unsigned long>(level));
            if (actual != level) ++failures;
            char name[96];
            snprintf(name, sizeof(name), "managed SetLOD(%lu) shows level %lu",
                     static_cast<unsigned long>(lod), static_cast<unsigned long>(level));
            if (CALL(draw(managed.texture, inside, false)))
                compare(name, managed, level, inside);
        }
        CALL(device->SetTexture(0, nullptr));
    }
    if (managed.texture) managed.texture->Release();
}

static void run_cases()
{
    chain plain[2] = {{65, 9, 0, nullptr}, {64, 16, 0, nullptr}};
    for (chain &c : plain) {
        if (!make_chain(c, D3DPOOL_DEFAULT)) continue;
        for (UINT level = 0; level < c.levels; ++level) level_case(c, level, inside, "point");
        // The coordinates are shifted by 1/256 so that fewer fall on texel edges.
        const struct { D3DTEXTUREADDRESS mode; const char *name; } modes[] = {
            {D3DTADDRESS_WRAP, "wrap"}, {D3DTADDRESS_MIRROR, "mirror"},
            {D3DTADDRESS_CLAMP, "clamp, outside"}};
        const UINT some[] = {0, 1, 2, 6};
        for (UINT level : some)
            for (const auto &m : modes) {
                const view v = {-0.5f + 1.0f / 256, 1.5f + 1.0f / 256, m.mode, D3DTEXF_POINT};
                level_case(c, level, v, m.name);
            }
        const view linear = {0.0f, 1.0f, D3DTADDRESS_CLAMP, D3DTEXF_LINEAR};
        level_case(c, 0, linear, "linear");
        level_case(c, 1, linear, "linear");
        level_case(c, 3, linear, "linear");
    }

    chain managed = {65, 9, 0, nullptr};
    if (make_chain(managed, D3DPOOL_MANAGED)) {
        level_case(managed, 0, inside, "managed");
        level_case(managed, 3, inside, "managed");
        level_case(managed, 5, inside, "managed");
        CALL(device->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, 0));
        const DWORD before = managed.texture->SetLOD(2);
        printf("SetLOD(2) returned %lu, GetLOD=%lu\n", static_cast<unsigned long>(before),
               static_cast<unsigned long>(managed.texture->GetLOD()));
        const HRESULT drawn = draw(managed.texture, inside);
        printf("managed SetLOD(2) DrawPrimitiveUP=0x%08lx\n", static_cast<unsigned long>(drawn));
        if (SUCCEEDED(drawn)) compare("65x9 managed SetLOD(2) shows level 2", managed, 2, inside);
        else { ++failures; ++judged; }
        managed.texture->SetLOD(0);
    }

    // What card #246 refuses. The result is printed, not judged.
    if (plain[0].texture) {
        CALL(device->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, plain[0].levels));
        HRESULT drawn = draw(plain[0].texture, inside);
        printf("probe MAXMIPLEVEL=%u: DrawPrimitiveUP=0x%08lx\n", plain[0].levels,
               static_cast<unsigned long>(drawn));
        level_case(plain[0], 0, inside, "after the refused level");
        CALL(device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_POINT));
        drawn = draw(plain[0].texture, inside);
        printf("probe MIPFILTER=POINT: DrawPrimitiveUP=0x%08lx\n", static_cast<unsigned long>(drawn));
        CALL(device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE));
        level_case(plain[0], 2, inside, "after the mip filter");
    }
    CALL(device->SetTexture(0, nullptr));
    for (chain &c : plain) if (c.texture) c.texture->Release();
    if (managed.texture) managed.texture->Release();
}

// A Direct3D 9 object on Direct3D 12 WARP, through D3D9On12 (d3d9on12.h).
static IDirect3D9 *create_on_warp()
{
    struct arguments {
        BOOL enable;
        IUnknown *device;
        IUnknown *queues[2];
        UINT queue_count;
        UINT node_mask;
    } args = {TRUE, nullptr, {nullptr, nullptr}, 0, 0};
    typedef IDirect3D9 *(WINAPI *create_9on12)(UINT, arguments *, UINT);
    typedef HRESULT (WINAPI *create_12)(IUnknown *, D3D_FEATURE_LEVEL, REFIID, void **);
    const HMODULE d3d9 = LoadLibraryA("d3d9.dll"), d3d12 = LoadLibraryA("d3d12.dll");
    if (!d3d9 || !d3d12) return nullptr;
    create_9on12 make9 = nullptr;
    create_12 make12 = nullptr;
    const FARPROC p9 = GetProcAddress(d3d9, "Direct3DCreate9On12");
    const FARPROC p12 = GetProcAddress(d3d12, "D3D12CreateDevice");
    memcpy(&make9, &p9, sizeof(make9));
    memcpy(&make12, &p12, sizeof(make12));
    IDXGIFactory4 *factory = nullptr;
    IDXGIAdapter *warp = nullptr;
    ID3D12Device *twelve = nullptr;
    HRESULT status = CreateDXGIFactory1(__uuidof(IDXGIFactory4), reinterpret_cast<void **>(&factory));
    if (SUCCEEDED(status)) status = factory->EnumWarpAdapter(__uuidof(IDXGIAdapter),
                                                             reinterpret_cast<void **>(&warp));
    if (SUCCEEDED(status) && make12)
        status = make12(warp, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device),
                        reinterpret_cast<void **>(&twelve));
    printf("D3D12 WARP device=0x%08lx, Direct3DCreate9On12 %s\n",
           static_cast<unsigned long>(status), make9 ? "present" : "absent");
    if (FAILED(status) || !make9 || !twelve) return nullptr;
    args.device = twelve;
    return make9(D3D_SDK_VERSION, &args, 1);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    bool adapter0 = false, on12 = false, setlod_only = false;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--adapter0") && !adapter0 && !on12) adapter0 = true;
        else if (!strcmp(argv[i], "--warp-on12") && !adapter0 && !on12) on12 = true;
        else if (!strcmp(argv[i], "--setlod-only") && !setlod_only) setlod_only = true;
        else return 2;
    }
    IDirect3D9 *d3d = on12 ? create_on_warp() : Direct3DCreate9(D3D_SDK_VERSION);
    if (!d3d) { puts("no Direct3D 9 object"); return 2; }
    UINT ordinal = D3DADAPTER_DEFAULT;
    if (!adapter0 && !on12) {
        bool found = false;
        for (UINT i = 0; i < d3d->GetAdapterCount() && !found; ++i) {
            D3DADAPTER_IDENTIFIER9 id = {};
            if (SUCCEEDED(d3d->GetAdapterIdentifier(i, 0, &id)) && id.VendorId == 0x10de) {
                ordinal = i;
                found = true;
            }
        }
        if (!found) { puts("no NVIDIA Direct3D 9 adapter"); return 2; }
    }
    const HWND window = CreateWindowA("STATIC", "osvgpu", WS_OVERLAPPEDWINDOW, 0, 0, 128, 128,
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
    D3DADAPTER_IDENTIFIER9 id = {};
    const bool ours = GetModuleHandleA("osvgpu-wddm-umd.dll") != nullptr;
    if (SUCCEEDED(d3d->GetAdapterIdentifier(ordinal, 0, &id)))
        printf("adapter %u \"%s\" driver %s vendor=0x%04lx, osvgpu-wddm-umd.dll loaded=%u\n",
               ordinal, id.Description, id.Driver, static_cast<unsigned long>(id.VendorId), ours);
    if (on12) printf("d3d9on12.dll loaded=%u\n", GetModuleHandleA("d3d9on12.dll") != nullptr);
    if (adapter0 && ours) {
        puts("NO REFERENCE: adapter 0 is our own driver");
        return 2;
    }
    if (on12 && !GetModuleHandleA("d3d9on12.dll")) {
        puts("NO REFERENCE: the device is not on D3D9On12");
        return 2;
    }
    if (!adapter0 && !on12 && !ours) ++failures;
    D3DCAPS9 caps = {};
    if (CALL(device->GetDeviceCaps(&caps)))
        printf("TextureCaps=0x%08lx TextureFilterCaps=0x%08lx\n",
               static_cast<unsigned long>(caps.TextureCaps),
               static_cast<unsigned long>(caps.TextureFilterCaps));
    if (CALL(device->CreateRenderTarget(extent, extent, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0,
            FALSE, &target, nullptr)) &&
        CALL(device->CreateOffscreenPlainSurface(extent, extent, D3DFMT_A8R8G8B8,
            D3DPOOL_SYSTEMMEM, &readback, nullptr)) &&
        CALL(device->SetRenderTarget(0, target))) {
        CALL(device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE));
        CALL(device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE));
        CALL(device->SetRenderState(D3DRS_LIGHTING, FALSE));
        CALL(device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
        CALL(device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE));
        CALL(device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1));
        CALL(device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE));
        if (setlod_only) run_setlod_cases();
        else run_cases();
    }
    printf("%s: %u judged cases, %u failure(s)\n", failures ? "FAIL" : "PASS", judged, failures);
    return failures ? 1 : 0;
}
