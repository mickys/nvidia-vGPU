// SPDX-License-Identifier: MIT
// D3D9 surface operations that need no draws, on video-memory offscreen plain
// surfaces and 2D textures with and without mips: UpdateSurface, UpdateTexture, StretchRect
// (copies and point stretches), locks of dynamic textures,
// ColorFill, LockRect for reading and writing, and GetRenderTargetData. Every
// step compares every pixel.
//
// Usage: test_d3d9_surface_ops [--convert] [--warp-reference]
// --warp-reference uses adapter 0 instead of the NVIDIA one, to check the test
// itself against another implementation.
// --convert runs only the StretchRect cases between A8R8G8B8 and X8R8G8B8. With
// a trace build of the driver and the directory C:\ProgramData\osvgpu\trace,
// each case also prints the Blt calls the driver saw.
// Exit 0: every call succeeded with exact pixels. 1: a call failed or a pixel
// differed. 2: no device.
#include <windows.h>
#include <d3d9.h>
#include <cstdio>
#include <cstring>
#include <string>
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
                    DWORD mask, UINT size = extent, UINT tolerance = 0)
{
    D3DLOCKED_RECT lock = {};
    if (!call("  LockRect(read)", surface->LockRect(&lock, nullptr, D3DLOCK_READONLY))) return;
    unsigned wrong = 0, largest = 0;
    for (UINT y = 0; y < size; ++y) {
        const DWORD *row = reinterpret_cast<const DWORD *>(
            static_cast<const BYTE *>(lock.pBits) + y * lock.Pitch);
        for (UINT x = 0; x < size; ++x) {
            const DWORD got = row[x] & mask, want = expected[y * size + x] & mask;
            UINT difference = 0;
            for (UINT shift = 0; shift < 32; shift += 8) {
                const int d = static_cast<int>((got >> shift) & 255u) -
                    static_cast<int>((want >> shift) & 255u);
                if (static_cast<UINT>(d < 0 ? -d : d) > difference)
                    difference = static_cast<UINT>(d < 0 ? -d : d);
            }
            if (difference > largest) largest = difference;
            if (difference > tolerance) {
                if (!wrong)
                    printf("  first wrong x=%u y=%u got=%08lx want=%08lx\n", x, y, row[x],
                           expected[y * size + x]);
                ++wrong;
            }
        }
    }
    call("  UnlockRect", surface->UnlockRect());
    printf("check %s wrong=%u of %u", what, wrong, size * size);
    if (tolerance) printf(" tolerance=%u largest=%u", tolerance, largest);
    printf("\n");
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

static const UINT levels = 7; // 64x64 down to 1x1

// Every level differs from the others, and `salt` from one write to the next.
static image level_pattern(UINT level, UINT salt)
{
    const UINT size = extent >> level;
    image pixels(size * size);
    for (UINT y = 0; y < size; ++y)
        for (UINT x = 0; x < size; ++x)
            pixels[y * size + x] = (((x + 2u * y + level * 29u + salt) & 255u) << 24) |
                (((x * 4u + level * 37u) & 255u) << 16) | (((y * 4u + salt) & 255u) << 8) |
                (((x ^ y) * 3u + level * 11u + 1u) & 255u);
    return pixels;
}

static void write_rows(const D3DLOCKED_RECT &lock, const image &pixels, UINT size)
{
    for (UINT y = 0; y < size; ++y)
        memcpy(static_cast<BYTE *>(lock.pBits) + y * lock.Pitch, &pixels[y * size], size * 4);
}

// Reads one level of a video texture back through a render target of its size.
static void read_level(IDirect3DDevice9 *device, IDirect3DTexture9 *video, UINT level,
                       D3DFORMAT format, const char *what, const image &expected, DWORD mask)
{
    const UINT size = extent >> level;
    IDirect3DSurface9 *surface = nullptr, *target = nullptr, *readback = nullptr;
    char label[64];
    snprintf(label, sizeof(label), "%s level %u", what, level);
    if (call("GetSurfaceLevel", video->GetSurfaceLevel(level, &surface)) &&
        call("CreateRenderTarget", device->CreateRenderTarget(size, size, format,
            D3DMULTISAMPLE_NONE, 0, FALSE, &target, nullptr)) &&
        call("CreateOffscreenPlainSurface(system)", device->CreateOffscreenPlainSurface(
            size, size, format, D3DPOOL_SYSTEMMEM, &readback, nullptr)) &&
        call("StretchRect(level -> render target)",
            device->StretchRect(surface, nullptr, target, nullptr, D3DTEXF_NONE)) &&
        call("GetRenderTargetData", device->GetRenderTargetData(target, readback)))
        compare(label, readback, expected, mask, size);
    if (readback) readback->Release();
    if (target) target->Release();
    if (surface) surface->Release();
}

// A full mip chain in video memory: UpdateTexture fills every level, a second
// UpdateTexture copies only the dirty area of each, and UpdateSurface writes one
// level. Nothing is sampled.
static void run_mips(IDirect3DDevice9 *device, D3DFORMAT format, const char *name)
{
    const DWORD mask = format == D3DFMT_X8R8G8B8 ? 0x00ffffffu : 0xffffffffu;
    printf("=== mips %s\n", name);
    IDirect3DTexture9 *system = nullptr, *video = nullptr;
    if (!call("CreateTexture(system, all levels)", device->CreateTexture(extent, extent, 0, 0,
            format, D3DPOOL_SYSTEMMEM, &system, nullptr)) ||
        !call("CreateTexture(default, all levels)", device->CreateTexture(extent, extent, 0, 0,
            format, D3DPOOL_DEFAULT, &video, nullptr)))
        return;
    printf("level counts system=%lu default=%lu\n", system->GetLevelCount(),
           video->GetLevelCount());
    if (system->GetLevelCount() != levels || video->GetLevelCount() != levels) {
        ++failures;
        return;
    }
    std::vector<image> expected;
    D3DLOCKED_RECT lock = {};
    for (UINT i = 0; i < levels; ++i) {
        expected.push_back(level_pattern(i, 0));
        if (!call("LockRect(system level)", system->LockRect(i, &lock, nullptr, 0))) return;
        write_rows(lock, expected[i], extent >> i);
        call("UnlockRect(system level)", system->UnlockRect(i));
    }
    if (!call("UpdateTexture", device->UpdateTexture(system, video))) return;
    for (UINT i = 0; i < levels; ++i)
        read_level(device, video, i, format, "full UpdateTexture", expected[i], mask);

    // New contents everywhere without marking anything dirty, then one dirty
    // area. Its edges stay whole numbers down to level 3.
    for (UINT i = 0; i < levels; ++i) {
        if (!call("LockRect(system level, no dirty update)",
                system->LockRect(i, &lock, nullptr, D3DLOCK_NO_DIRTY_UPDATE))) return;
        write_rows(lock, level_pattern(i, 101), extent >> i);
        call("UnlockRect(system level)", system->UnlockRect(i));
    }
    const RECT dirty = {8, 16, 32, 40};
    call("AddDirtyRect", system->AddDirtyRect(&dirty));
    if (!call("UpdateTexture(dirty area)", device->UpdateTexture(system, video))) return;
    for (UINT i = 0; i < 4; ++i) {
        const UINT size = extent >> i;
        const image next = level_pattern(i, 101);
        for (LONG y = dirty.top >> i; y < dirty.bottom >> i; ++y)
            for (LONG x = dirty.left >> i; x < dirty.right >> i; ++x)
                expected[i][y * size + x] = next[y * size + x];
        read_level(device, video, i, format, "dirty UpdateTexture", expected[i], mask);
    }

    IDirect3DSurface9 *source = nullptr, *level = nullptr;
    if (call("CreateOffscreenPlainSurface(system, 16x16)", device->CreateOffscreenPlainSurface(
            extent >> 2, extent >> 2, format, D3DPOOL_SYSTEMMEM, &source, nullptr)) &&
        call("LockRect(source)", source->LockRect(&lock, nullptr, 0))) {
        expected[2] = level_pattern(2, 202);
        write_rows(lock, expected[2], extent >> 2);
        call("UnlockRect(source)", source->UnlockRect());
        if (call("GetSurfaceLevel", video->GetSurfaceLevel(2, &level)) &&
            call("UpdateSurface(level 2)",
                device->UpdateSurface(source, nullptr, level, nullptr))) {
            read_level(device, video, 2, format, "UpdateSurface", expected[2], mask);
            read_level(device, video, 1, format, "neighbour of UpdateSurface", expected[1], mask);
        }
    }
    if (level) level->Release();
    if (source) source->Release();
    video->Release();
    system->Release();
}

// The same with the linear filter: each pixel centre is mapped into the source
// rectangle and blends the four texels around it, texels just outside the
// rectangle included, as adapter 0 does; the edge texel is taken only beyond the
// surface's outermost texel centres. Implementations weigh with different
// precision, so each channel may differ by 2.
static void stretch_linear(IDirect3DDevice9 *device, const char *what,
                           IDirect3DSurface9 *from, const RECT &source,
                           IDirect3DSurface9 *target, const RECT &area,
                           IDirect3DSurface9 *readback, DWORD mask)
{
    const DWORD background = 0xff336699u;
    const RECT all = {0, 0, extent, extent};
    image expected(extent * extent);
    paint(expected, all, background);
    const image texels = pattern();
    const int from_width = source.right - source.left, from_height = source.bottom - source.top;
    const UINT width = area.right - area.left, height = area.bottom - area.top;
    const auto place = [](UINT i, int origin, int size, UINT to, int &first, int &second,
                          double &weight) {
        const int limit = static_cast<int>(extent);
        double at = origin + (i + 0.5) * size / to - 0.5;
        at = at < 0 ? 0 : at > limit - 1 ? limit - 1 : at;
        first = static_cast<int>(at);
        second = first + 1 < limit ? first + 1 : first;
        weight = at - first;
    };
    for (UINT y = 0; y < height; ++y)
        for (UINT x = 0; x < width; ++x) {
            int left, right, upper, lower;
            double across, down;
            place(x, source.left, from_width, width, left, right, across);
            place(y, source.top, from_height, height, upper, lower, down);
            const auto at = [&](int u, int v) { return texels[v * extent + u]; };
            DWORD out = 0;
            for (UINT shift = 0; shift < 32; shift += 8) {
                const auto channel = [&](DWORD t) {
                    return static_cast<double>((t >> shift) & 255u);
                };
                const double value =
                    (channel(at(left, upper)) * (1 - across) +
                     channel(at(right, upper)) * across) * (1 - down) +
                    (channel(at(left, lower)) * (1 - across) +
                     channel(at(right, lower)) * across) * down;
                out |= static_cast<DWORD>(value + 0.5) << shift;
            }
            expected[(area.top + y) * extent + area.left + x] = out;
        }
    char label[64];
    snprintf(label, sizeof(label), "StretchRect(%s, linear)", what);
    if (call("ColorFill(render target)", device->ColorFill(target, nullptr, background)) &&
        call(label, device->StretchRect(from, &source, target, &area, D3DTEXF_LINEAR)) &&
        call("GetRenderTargetData", device->GetRenderTargetData(target, readback)))
        compare(label, readback, expected, mask, extent, 2);
}

// StretchRect with a point filter into part of a render target: each pixel takes
// the source texel under its centre, and the pixels around keep their colour.
// None of the three ratios puts a centre on a texel edge.
static void stretch(IDirect3DDevice9 *device, const char *what, IDirect3DSurface9 *from,
                    const RECT &source, IDirect3DSurface9 *target, const RECT &area,
                    IDirect3DSurface9 *readback, DWORD mask)
{
    const DWORD background = 0xff336699u;
    const RECT all = {0, 0, extent, extent};
    image expected(extent * extent);
    paint(expected, all, background);
    const image texels = pattern();
    const UINT from_width = source.right - source.left, from_height = source.bottom - source.top;
    const UINT width = area.right - area.left, height = area.bottom - area.top;
    for (UINT y = 0; y < height; ++y)
        for (UINT x = 0; x < width; ++x)
            expected[(area.top + y) * extent + area.left + x] =
                texels[(source.top + (2 * y + 1) * from_height / (2 * height)) * extent +
                       source.left + (2 * x + 1) * from_width / (2 * width)];
    char label[64];
    snprintf(label, sizeof(label), "StretchRect(%s, point)", what);
    if (call("ColorFill(render target)", device->ColorFill(target, nullptr, background)) &&
        call(label, device->StretchRect(from, &source, target, &area, D3DTEXF_POINT)) &&
        call("GetRenderTargetData", device->GetRenderTargetData(target, readback)))
        compare(label, readback, expected, mask);
}

static void run_stretch(IDirect3DDevice9 *device, D3DFORMAT format, const char *name)
{
    const DWORD mask = format == D3DFMT_X8R8G8B8 ? 0x00ffffffu : 0xffffffffu;
    printf("=== stretch %s\n", name);
    D3DCAPS9 caps = {};
    if (call("GetDeviceCaps", device->GetDeviceCaps(&caps)))
        printf("StretchRectFilterCaps=0x%08lx\n", caps.StretchRectFilterCaps);
    IDirect3DSurface9 *source = nullptr, *readback = nullptr, *plain = nullptr,
                      *other = nullptr, *target = nullptr, *level = nullptr;
    IDirect3DTexture9 *system = nullptr, *video = nullptr;
    if (!call("CreateOffscreenPlainSurface(system, source)",
            device->CreateOffscreenPlainSurface(extent, extent, format, D3DPOOL_SYSTEMMEM,
                &source, nullptr)) ||
        !call("CreateOffscreenPlainSurface(system, readback)",
            device->CreateOffscreenPlainSurface(extent, extent, format, D3DPOOL_SYSTEMMEM,
                &readback, nullptr)) ||
        !call("CreateOffscreenPlainSurface(default)",
            device->CreateOffscreenPlainSurface(extent, extent, format, D3DPOOL_DEFAULT,
                &plain, nullptr)) ||
        !call("CreateRenderTarget(source)", device->CreateRenderTarget(extent, extent, format,
            D3DMULTISAMPLE_NONE, 0, FALSE, &other, nullptr)) ||
        !call("CreateRenderTarget", device->CreateRenderTarget(extent, extent, format,
            D3DMULTISAMPLE_NONE, 0, FALSE, &target, nullptr)) ||
        !call("CreateTexture(system)", device->CreateTexture(extent, extent, 1, 0, format,
            D3DPOOL_SYSTEMMEM, &system, nullptr)) ||
        !call("CreateTexture(default)", device->CreateTexture(extent, extent, 1, 0, format,
            D3DPOOL_DEFAULT, &video, nullptr)))
        return;
    const image texels = pattern();
    D3DLOCKED_RECT lock = {};
    if (!call("LockRect(source)", source->LockRect(&lock, nullptr, 0))) return;
    write_rows(lock, texels, extent);
    call("UnlockRect(source)", source->UnlockRect());
    if (!call("LockRect(system texture)", system->LockRect(0, &lock, nullptr, 0))) return;
    write_rows(lock, texels, extent);
    call("UnlockRect(system texture)", system->UnlockRect(0));
    if (!call("UpdateSurface", device->UpdateSurface(source, nullptr, plain, nullptr)) ||
        !call("StretchRect(video -> render target)",
            device->StretchRect(plain, nullptr, other, nullptr, D3DTEXF_NONE)) ||
        !call("UpdateTexture", device->UpdateTexture(system, video)) ||
        !call("GetSurfaceLevel", video->GetSurfaceLevel(0, &level)))
        return;
    const RECT small = {4, 8, 20, 24}, large = {8, 8, 56, 56};
    stretch(device, "offscreen plain, 16 to 48", plain, small, target, large, readback, mask);
    const RECT wide = {0, 0, 48, 48}, narrow = {2, 3, 18, 19};
    stretch(device, "render target, 48 to 16", other, wide, target, narrow, readback, mask);
    const RECT middle = {10, 12, 50, 52}, whole = {0, 0, extent, extent};
    stretch(device, "texture, 40 to 64", level, middle, target, whole, readback, mask);
    stretch_linear(device, "offscreen plain, 16 to 48", plain, small, target, large, readback,
                   mask);
    stretch_linear(device, "render target, 48 to 16", other, wide, target, narrow, readback,
                   mask);
    stretch_linear(device, "texture, 40 to 64", level, middle, target, whole, readback, mask);
    level->Release();
    video->Release();
    system->Release();
    target->Release();
    other->Release();
    plain->Release();
    readback->Release();
    source->Release();
}

// A dynamic default-pool texture: written through a discard lock, copied to a
// render target, rewritten through another discard lock once that copy has used
// it, and read through a lock. Then a dynamic chain, one level at a time.
static void run_dynamic(IDirect3DDevice9 *device, D3DFORMAT format, const char *name)
{
    const DWORD mask = format == D3DFMT_X8R8G8B8 ? 0x00ffffffu : 0xffffffffu;
    printf("=== dynamic %s\n", name);
    D3DCAPS9 caps = {};
    if (call("GetDeviceCaps", device->GetDeviceCaps(&caps)))
        printf("D3DCAPS2_DYNAMICTEXTURES=%u\n",
               (caps.Caps2 & D3DCAPS2_DYNAMICTEXTURES) != 0);
    IDirect3DTexture9 *texture = nullptr, *chain = nullptr;
    IDirect3DSurface9 *level = nullptr, *target = nullptr, *readback = nullptr;
    if (!call("CreateTexture(default, dynamic)", device->CreateTexture(extent, extent, 1,
            D3DUSAGE_DYNAMIC, format, D3DPOOL_DEFAULT, &texture, nullptr)) ||
        !call("GetSurfaceLevel", texture->GetSurfaceLevel(0, &level)) ||
        !call("CreateRenderTarget", device->CreateRenderTarget(extent, extent, format,
            D3DMULTISAMPLE_NONE, 0, FALSE, &target, nullptr)) ||
        !call("CreateOffscreenPlainSurface(system)", device->CreateOffscreenPlainSurface(
            extent, extent, format, D3DPOOL_SYSTEMMEM, &readback, nullptr)))
        return;
    D3DLOCKED_RECT lock = {};
    for (UINT round = 0; round < 3; ++round) {
        const image expected = level_pattern(0, 61u * round + 5u);
        char label[64];
        if (!call("LockRect(dynamic, discard)",
                texture->LockRect(0, &lock, nullptr, D3DLOCK_DISCARD))) return;
        write_rows(lock, expected, extent);
        call("UnlockRect(dynamic)", texture->UnlockRect(0));
        snprintf(label, sizeof(label), "discard lock %u, through the render target", round);
        if (call("StretchRect(dynamic -> render target)",
                device->StretchRect(level, nullptr, target, nullptr, D3DTEXF_NONE)) &&
            call("GetRenderTargetData", device->GetRenderTargetData(target, readback)))
            compare(label, readback, expected, mask);
        snprintf(label, sizeof(label), "discard lock %u, read lock", round);
        compare(label, level, expected, mask);
    }
    level->Release();
    level = nullptr;
    texture->Release();

    if (call("CreateTexture(default, dynamic, all levels)", device->CreateTexture(extent,
            extent, 0, D3DUSAGE_DYNAMIC, format, D3DPOOL_DEFAULT, &chain, nullptr))) {
        std::vector<image> expected;
        for (UINT i = 0; i < chain->GetLevelCount(); ++i) {
            expected.push_back(level_pattern(i, 150));
            if (!call("LockRect(dynamic level)", chain->LockRect(i, &lock, nullptr, 0)))
                return;
            write_rows(lock, expected[i], extent >> i);
            call("UnlockRect(dynamic level)", chain->UnlockRect(i));
        }
        for (UINT i = 0; i < chain->GetLevelCount(); ++i)
            read_level(device, chain, i, format, "dynamic chain", expected[i], mask);
        chain->Release();
    }
    readback->Release();
    target->Release();
}

// The driver's own trace of this process, written by a trace build when the
// directory exists. Empty when there is none.
static std::string driver_trace()
{
    char exe[MAX_PATH] = "", path[MAX_PATH * 2];
    GetModuleFileNameA(nullptr, exe, sizeof(exe) - 1);
    const char *name = strrchr(exe, '\\');
    snprintf(path, sizeof(path), "C:\\ProgramData\\osvgpu\\trace\\%s-%lu.log",
             name ? name + 1 : exe, GetCurrentProcessId());
    std::string text;
    if (FILE *file = fopen(path, "rb")) {
        char chunk[4096];
        for (size_t got; (got = fread(chunk, 1, sizeof(chunk), file)) != 0;)
            text.append(chunk, got);
        fclose(file);
    }
    return text;
}

// Prints the Blt calls traced since `mark` and says whether one has this case's
// source width and destination size. The readback after the case is a Blt too,
// so no case uses its 64x64 to 64x64.
static void report_blts(size_t mark, UINT source_width, UINT width, UINT height)
{
    const std::string text = driver_trace();
    if (text.empty()) {
        puts("  no driver trace");
        return;
    }
    bool reached = false;
    for (size_t at = mark; at < text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(at, end - at);
        at = end + 1;
        unsigned flags, source, across, down;
        if (sscanf(line.c_str(), "D3D9Blt flags srcw dstw dsth %x %x %x %x",
                   &flags, &source, &across, &down) != 4)
            continue;
        printf("  ddi Blt flags=0x%08x srcw=%u dstw=%u dsth=%u\n", flags, source, across,
               down);
        if (source == source_width && across == width && down == height) reached = true;
    }
    printf("  reached_driver=%u\n", reached);
}

// StretchRect from a video surface of one of A8R8G8B8 and X8R8G8B8 into part of
// a render target of the other. An X8R8G8B8 source has no alpha, so an A8R8G8B8
// destination gets 0xFF; the fourth byte of an X8R8G8B8 destination is
// undefined. Equal sizes and point stretches are exact; a linear stretch may
// differ by 2, as in stretch_linear. Every case compares the whole target, so a
// write outside the destination rectangle is a wrong pixel.
static void run_convert(IDirect3D9 *d3d, UINT ordinal, IDirect3DDevice9 *device,
                        D3DFORMAT from, D3DFORMAT to, const char *name)
{
    printf("=== convert %s\n", name);
    printf("CheckDeviceFormatConversion=0x%08lx\n", static_cast<unsigned long>(
        d3d->CheckDeviceFormatConversion(ordinal, D3DDEVTYPE_HAL, from, to)));
    const bool opaque = from == D3DFMT_X8R8G8B8 && to == D3DFMT_A8R8G8B8;
    const DWORD mask = to == D3DFMT_X8R8G8B8 ? 0x00ffffffu : 0xffffffffu;
    IDirect3DSurface9 *source = nullptr, *plain = nullptr, *rendered = nullptr,
                      *target = nullptr, *readback = nullptr;
    if (!call("CreateOffscreenPlainSurface(system, source)",
            device->CreateOffscreenPlainSurface(extent, extent, from, D3DPOOL_SYSTEMMEM,
                &source, nullptr)) ||
        !call("CreateOffscreenPlainSurface(default, source)",
            device->CreateOffscreenPlainSurface(extent, extent, from, D3DPOOL_DEFAULT,
                &plain, nullptr)) ||
        !call("CreateRenderTarget(source)", device->CreateRenderTarget(extent, extent, from,
            D3DMULTISAMPLE_NONE, 0, FALSE, &rendered, nullptr)) ||
        !call("CreateRenderTarget(destination)", device->CreateRenderTarget(extent, extent, to,
            D3DMULTISAMPLE_NONE, 0, FALSE, &target, nullptr)) ||
        !call("CreateOffscreenPlainSurface(system, readback)",
            device->CreateOffscreenPlainSurface(extent, extent, to, D3DPOOL_SYSTEMMEM,
                &readback, nullptr)))
        return;
    const image texels = pattern();
    D3DLOCKED_RECT lock = {};
    if (!call("LockRect(source)", source->LockRect(&lock, nullptr, 0))) return;
    write_rows(lock, texels, extent);
    call("UnlockRect(source)", source->UnlockRect());
    if (!call("UpdateSurface", device->UpdateSurface(source, nullptr, plain, nullptr)) ||
        !call("StretchRect(video -> render target, same format)",
            device->StretchRect(plain, nullptr, rendered, nullptr, D3DTEXF_NONE)))
        return;

    struct shape {
        const char *what;
        bool from_target;
        RECT source, area;
    };
    static const shape shapes[] = {
        {"equal sizes, offscreen plain", false, {4, 8, 44, 32}, {12, 20, 52, 44}},
        {"equal sizes, render target", true, {1, 2, 38, 31}, {20, 30, 57, 59}},
        {"16 to 48, offscreen plain", false, {4, 8, 20, 24}, {8, 8, 56, 56}},
        {"48 to 16, render target", true, {0, 0, 48, 48}, {2, 3, 18, 19}},
        {"40 to 64, offscreen plain", false, {10, 12, 50, 52}, {0, 0, 64, 64}},
    };
    static const struct { D3DTEXTUREFILTERTYPE value; const char *name; } filters[] = {
        {D3DTEXF_NONE, "none"}, {D3DTEXF_POINT, "point"}, {D3DTEXF_LINEAR, "linear"},
    };
    const DWORD background = 0x5a336699u;
    for (const shape &s : shapes) {
        const UINT from_width = s.source.right - s.source.left;
        const UINT from_height = s.source.bottom - s.source.top;
        const UINT width = s.area.right - s.area.left, height = s.area.bottom - s.area.top;
        const bool equal = width == from_width && height == from_height;
        for (const auto &filter : filters) {
            if (!equal && filter.value == D3DTEXF_NONE) continue;
            const bool blend = !equal && filter.value == D3DTEXF_LINEAR;
            image expected(extent * extent, background);
            for (UINT y = 0; y < height; ++y)
                for (UINT x = 0; x < width; ++x) {
                    DWORD value;
                    if (blend) {
                        const auto place = [](UINT i, int origin, int size, UINT count,
                                              int &first, int &second, double &weight) {
                            const int limit = static_cast<int>(extent);
                            double at = origin + (i + 0.5) * size / count - 0.5;
                            at = at < 0 ? 0 : at > limit - 1 ? limit - 1 : at;
                            first = static_cast<int>(at);
                            second = first + 1 < limit ? first + 1 : first;
                            weight = at - first;
                        };
                        int left, right, upper, lower;
                        double across, down;
                        place(x, s.source.left, from_width, width, left, right, across);
                        place(y, s.source.top, from_height, height, upper, lower, down);
                        value = 0;
                        for (UINT shift = 0; shift < 32; shift += 8) {
                            const auto channel = [&](int u, int v) {
                                return static_cast<double>(
                                    (texels[v * extent + u] >> shift) & 255u);
                            };
                            const double mixed =
                                (channel(left, upper) * (1 - across) +
                                 channel(right, upper) * across) * (1 - down) +
                                (channel(left, lower) * (1 - across) +
                                 channel(right, lower) * across) * down;
                            value |= static_cast<DWORD>(mixed + 0.5) << shift;
                        }
                    } else {
                        value = texels[(s.source.top + (2 * y + 1) * from_height /
                                        (2 * height)) * extent +
                                       s.source.left + (2 * x + 1) * from_width / (2 * width)];
                    }
                    if (opaque) value |= 0xff000000u;
                    expected[(s.area.top + y) * extent + s.area.left + x] = value;
                }
            char label[96];
            snprintf(label, sizeof(label), "%s, %s", s.what, filter.name);
            printf("--- %s\n", label);
            if (!call("ColorFill(destination)",
                    device->ColorFill(target, nullptr, background)))
                continue;
            const size_t mark = driver_trace().size();
            call("StretchRect", device->StretchRect(s.from_target ? rendered : plain,
                &s.source, target, &s.area, filter.value));
            if (!call("GetRenderTargetData", device->GetRenderTargetData(target, readback)))
                continue;
            report_blts(mark, from_width, width, height);
            compare(label, readback, expected, mask, extent, blend ? 2 : 0);
            if (opaque) {
                /* Colour alone, so that a difference in alpha does not hide one. */
                char colour[112];
                snprintf(colour, sizeof(colour), "%s, colour only", label);
                compare(colour, readback, expected, 0x00ffffffu, extent, blend ? 2 : 0);
            }
            if (opaque && SUCCEEDED(readback->LockRect(&lock, &s.area, D3DLOCK_READONLY))) {
                unsigned clear = 0;
                for (UINT y = 0; y < height; ++y) {
                    const DWORD *row = reinterpret_cast<const DWORD *>(
                        static_cast<const BYTE *>(lock.pBits) + y * lock.Pitch);
                    for (UINT x = 0; x < width; ++x) clear += (row[x] >> 24) != 0xffu;
                }
                readback->UnlockRect();
                printf("check %s alpha_not_ff=%u of %u\n", label, clear, width * height);
                if (clear) ++failures;
            }
        }
    }
    readback->Release();
    target->Release();
    rendered->Release();
    plain->Release();
    source->Release();
}

int main(int argc, char **argv)
{
    bool reference = false, convert = false;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--warp-reference")) reference = true;
        else if (!strcmp(argv[i], "--convert")) convert = true;
        else { printf("unknown argument %s\n", argv[i]); return 2; }
    }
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
    if (reference) {
        D3DADAPTER_IDENTIFIER9 id = {};
        if (SUCCEEDED(d3d->GetAdapterIdentifier(ordinal, 0, &id)))
            printf("reference adapter %u \"%s\" driver %s\n", ordinal, id.Description, id.Driver);
    }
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
    if (convert) {
        run_convert(d3d, ordinal, device, D3DFMT_A8R8G8B8, D3DFMT_X8R8G8B8, "A8R8G8B8 to X8R8G8B8");
        run_convert(d3d, ordinal, device, D3DFMT_X8R8G8B8, D3DFMT_A8R8G8B8, "X8R8G8B8 to A8R8G8B8");
    } else {
        run(device, D3DFMT_A8R8G8B8, "A8R8G8B8");
        run(device, D3DFMT_X8R8G8B8, "X8R8G8B8");
        run_texture(device, D3DFMT_A8R8G8B8, "A8R8G8B8");
        run_texture(device, D3DFMT_X8R8G8B8, "X8R8G8B8");
        run_mips(device, D3DFMT_A8R8G8B8, "A8R8G8B8");
        run_mips(device, D3DFMT_X8R8G8B8, "X8R8G8B8");
        run_stretch(device, D3DFMT_A8R8G8B8, "A8R8G8B8");
        run_stretch(device, D3DFMT_X8R8G8B8, "X8R8G8B8");
        run_dynamic(device, D3DFMT_A8R8G8B8, "A8R8G8B8");
        run_dynamic(device, D3DFMT_X8R8G8B8, "X8R8G8B8");
    }
    const ULONG left = device->Release();
    printf("device references left=%lu\n", left);
    d3d->Release();
    DestroyWindow(window);
    printf("%s failures=%u\n", failures || left ? "FAIL" : "PASS", failures);
    return failures || left ? 1 : 0;
}
