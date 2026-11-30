// SPDX-License-Identifier: MIT
// D3D9 surface operations that need no draws, on video-memory offscreen plain
// surfaces and one-level textures: UpdateSurface, UpdateTexture, StretchRect,
// ColorFill, LockRect for reading and writing, and GetRenderTargetData. Every
// step compares every pixel.
//
// Usage: test_d3d9_surface_ops [--warp-reference]
// --warp-reference uses adapter 0 instead of the NVIDIA one, to check the test
// itself against another implementation.
// Exit 0: every call succeeded with exact pixels. 1: a call failed or a pixel
// differed. 2: no device.
#include <windows.h>
#include <d3d9.h>
#include <cstdio>
#include <cstring>
#include <vector>

static const UINT extent = 64;
static unsigned failures;

static bool call(const char *what, HRESULT status)
{
    printf("%s=0x%08lx\n", what, static_cast<unsigned long>(status));
    fflush(stdout);
    if (FAILED(status)) ++failures;
    return SUCCEEDED(status);
}

typedef std::vector<DWORD> image;

// Every texel differs from its neighbours, and the alpha varies too.
static image pattern()
{
    image pixels(extent * extent);
    for (UINT y = 0; y < extent; ++y)
        for (UINT x = 0; x < extent; ++x)
            pixels[y * extent + x] = ((x + 2u * y) << 24) | ((x * 4u) << 16) |
                ((y * 4u) << 8) | ((x ^ y) * 3u);
    return pixels;
}

static void paint(image &pixels, const RECT &rect, DWORD colour)
{
    for (LONG y = rect.top; y < rect.bottom; ++y)
        for (LONG x = rect.left; x < rect.right; ++x) pixels[y * extent + x] = colour;
}

static void compare(const char *what, IDirect3DSurface9 *surface, const image &expected,
                    DWORD mask)
{
    D3DLOCKED_RECT lock = {};
    if (!call("  LockRect(read)", surface->LockRect(&lock, nullptr, D3DLOCK_READONLY))) return;
    unsigned wrong = 0;
    for (UINT y = 0; y < extent; ++y) {
        const DWORD *row = reinterpret_cast<const DWORD *>(
            static_cast<const BYTE *>(lock.pBits) + y * lock.Pitch);
        for (UINT x = 0; x < extent; ++x)
            if ((row[x] & mask) != (expected[y * extent + x] & mask)) {
                if (!wrong)
                    printf("  first wrong x=%u y=%u got=%08lx want=%08lx\n", x, y, row[x],
                           expected[y * extent + x]);
                ++wrong;
            }
    }
    call("  UnlockRect", surface->UnlockRect());
    printf("check %s wrong=%u of %u\n", what, wrong, extent * extent);
    if (wrong) ++failures;
}

static void run(IDirect3DDevice9 *device, D3DFORMAT format, const char *name)
{
    // The X byte of an X8R8G8B8 surface is undefined.
    const DWORD mask = format == D3DFMT_X8R8G8B8 ? 0x00ffffffu : 0xffffffffu;
    printf("=== %s\n", name);
    IDirect3DSurface9 *source = nullptr, *readback = nullptr, *first = nullptr,
                      *second = nullptr, *target = nullptr;
    if (!call("CreateOffscreenPlainSurface(system, source)",
            device->CreateOffscreenPlainSurface(extent, extent, format, D3DPOOL_SYSTEMMEM,
                &source, nullptr)) ||
        !call("CreateOffscreenPlainSurface(system, readback)",
            device->CreateOffscreenPlainSurface(extent, extent, format, D3DPOOL_SYSTEMMEM,
                &readback, nullptr)) ||
        !call("CreateOffscreenPlainSurface(default, first)",
            device->CreateOffscreenPlainSurface(extent, extent, format, D3DPOOL_DEFAULT,
                &first, nullptr)) ||
        !call("CreateOffscreenPlainSurface(default, second)",
            device->CreateOffscreenPlainSurface(extent, extent, format, D3DPOOL_DEFAULT,
                &second, nullptr)) ||
        !call("CreateRenderTarget",
            device->CreateRenderTarget(extent, extent, format, D3DMULTISAMPLE_NONE, 0, FALSE,
                &target, nullptr)))
        return;

    image expected = pattern();
    D3DLOCKED_RECT lock = {};
    if (!call("LockRect(source)", source->LockRect(&lock, nullptr, 0))) return;
    for (UINT y = 0; y < extent; ++y)
        memcpy(static_cast<BYTE *>(lock.pBits) + y * lock.Pitch, &expected[y * extent],
               extent * 4);
    call("UnlockRect(source)", source->UnlockRect());

    // Video surfaces are read back through the render target.
    const auto through_target = [&](const char *what, IDirect3DSurface9 *from) {
        if (call("StretchRect(video -> render target)",
                device->StretchRect(from, nullptr, target, nullptr, D3DTEXF_NONE)) &&
            call("GetRenderTargetData", device->GetRenderTargetData(target, readback)))
            compare(what, readback, expected, mask);
    };

    if (!call("UpdateSurface(system -> video)",
            device->UpdateSurface(source, nullptr, first, nullptr))) return;
    if (!call("StretchRect(video -> video)",
            device->StretchRect(first, nullptr, second, nullptr, D3DTEXF_NONE))) return;
    through_target("upload then two copies", second);

    const RECT filled = {8, 8, 40, 24};
    const DWORD fill = 0x80c04020u;
    if (call("ColorFill(video)", device->ColorFill(first, &filled, fill))) {
        paint(expected, filled, fill);
        through_target("colour fill", first);
        compare("read lock of the video surface", first, expected, mask);
    }

    const RECT written = {4, 40, 20, 52};
    if (call("LockRect(video, write part)", first->LockRect(&lock, &written, 0))) {
        for (LONG y = written.top; y < written.bottom; ++y) {
            DWORD *row = reinterpret_cast<DWORD *>(
                static_cast<BYTE *>(lock.pBits) + (y - written.top) * lock.Pitch);
            for (LONG x = written.left; x < written.right; ++x)
                row[x - written.left] = 0xff000000u | (x << 8) | y;
        }
        call("UnlockRect(video)", first->UnlockRect());
        for (LONG y = written.top; y < written.bottom; ++y)
            for (LONG x = written.left; x < written.right; ++x)
                expected[y * extent + x] = 0xff000000u | (x << 8) | y;
        through_target("write lock", first);
    }

    const RECT part = {0, 0, 16, 16};
    const POINT at = {44, 20};
    if (call("UpdateSurface(part)", device->UpdateSurface(source, &part, first, &at))) {
        const image original = pattern();
        for (UINT y = 0; y < 16; ++y)
            for (UINT x = 0; x < 16; ++x)
                expected[(at.y + y) * extent + at.x + x] = original[y * extent + x];
        through_target("partial UpdateSurface", first);
    }
    target->Release();
    second->Release();
    first->Release();
    readback->Release();
    source->Release();
}

// A one-level texture in video memory, filled by UpdateTexture and read back
// through StretchRect into a render target. Nothing is sampled.
static void run_texture(IDirect3DDevice9 *device, D3DFORMAT format, const char *name)
{
    const DWORD mask = format == D3DFMT_X8R8G8B8 ? 0x00ffffffu : 0xffffffffu;
    printf("=== texture %s\n", name);
    IDirect3DTexture9 *system = nullptr, *video = nullptr;
    IDirect3DSurface9 *level = nullptr, *target = nullptr, *readback = nullptr;
    if (!call("CreateTexture(system)", device->CreateTexture(extent, extent, 1, 0, format,
            D3DPOOL_SYSTEMMEM, &system, nullptr)) ||
        !call("CreateTexture(default)", device->CreateTexture(extent, extent, 1, 0, format,
            D3DPOOL_DEFAULT, &video, nullptr)) ||
        !call("CreateRenderTarget", device->CreateRenderTarget(extent, extent, format,
            D3DMULTISAMPLE_NONE, 0, FALSE, &target, nullptr)) ||
        !call("CreateOffscreenPlainSurface(system)", device->CreateOffscreenPlainSurface(
            extent, extent, format, D3DPOOL_SYSTEMMEM, &readback, nullptr)))
        return;
    const image expected = pattern();
    D3DLOCKED_RECT lock = {};
    if (!call("LockRect(system texture)", system->LockRect(0, &lock, nullptr, 0))) return;
    for (UINT y = 0; y < extent; ++y)
        memcpy(static_cast<BYTE *>(lock.pBits) + y * lock.Pitch, &expected[y * extent],
               extent * 4);
    call("UnlockRect(system texture)", system->UnlockRect(0));
    if (call("UpdateTexture", device->UpdateTexture(system, video)) &&
        call("GetSurfaceLevel", video->GetSurfaceLevel(0, &level)) &&
        call("StretchRect(texture -> render target)",
            device->StretchRect(level, nullptr, target, nullptr, D3DTEXF_NONE)) &&
        call("GetRenderTargetData", device->GetRenderTargetData(target, readback)))
        compare("UpdateTexture", readback, expected, mask);
    if (level) level->Release();
    if (readback) readback->Release();
    if (target) target->Release();
    video->Release();
    system->Release();
}

int main(int argc, char **argv)
{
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
    IDirect3DDevice9 *device = nullptr;
    if (!call("CreateDevice(HAL, software VP)", d3d->CreateDevice(ordinal, D3DDEVTYPE_HAL,
            window, D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &device)))
        return 2;
    if (!reference) {
        const bool ours = GetModuleHandleA("osvgpu-wddm-umd.dll") != nullptr;
        printf("osvgpu-wddm-umd.dll loaded=%u\n", ours);
        if (!ours) ++failures;
    }
    run(device, D3DFMT_A8R8G8B8, "A8R8G8B8");
    run(device, D3DFMT_X8R8G8B8, "X8R8G8B8");
    run_texture(device, D3DFMT_A8R8G8B8, "A8R8G8B8");
    run_texture(device, D3DFMT_X8R8G8B8, "X8R8G8B8");
    const ULONG left = device->Release();
    printf("device references left=%lu\n", left);
    d3d->Release();
    DestroyWindow(window);
    printf("%s failures=%u\n", failures || left ? "FAIL" : "PASS", failures);
    return failures || left ? 1 : 0;
}
