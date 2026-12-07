// SPDX-License-Identifier: MIT
// D3D9 surface upload, fill, copy and readback without drawing. The default
// route checks all defined colour channels of every pixel against the documented
// surface operations. The separate conversion probe retains its own expectations.
//
// Usage: test_d3d9_surface_ops [--convert] [--warp-reference]
// --warp-reference is an alias for --reference basic-render.
// --convert runs only the StretchRect cases between A8R8G8B8 and X8R8G8B8. With
// a trace build of the driver and the directory C:\ProgramData\osvgpu\trace,
// each case also prints the Blt calls the driver saw.
// Exit 0: every call succeeded with exact pixels. 1: a call failed or a pixel
// differed. 2: no device.
#include "d3d9_probe.hpp"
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
    // Microsoft D3DFORMAT: X8R8G8B8 has no alpha channel.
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

    // Microsoft StretchRect: an unfiltered, equal-size DEFAULT plain-to-RT
    // copy preserves the source rectangle. GetRenderTargetData copies that
    // nonmultisampled RT to the same-size, same-format SYSTEMMEM surface.
    const auto through_target = [&](const char *what, IDirect3DSurface9 *from) {
        if (call("StretchRect(video -> render target)",
                device->StretchRect(from, nullptr, target, nullptr, D3DTEXF_NONE)) &&
            call("GetRenderTargetData", device->GetRenderTargetData(target, readback)))
            compare(what, readback, expected, mask);
    };

    // Microsoft UpdateSurface: null rectangle and point copy the whole matching surface.
    if (!call("UpdateSurface(system -> video)",
            device->UpdateSurface(source, nullptr, first, nullptr))) return;
    // Microsoft StretchRect permits an unfiltered DEFAULT plain-to-plain copy.
    if (!call("StretchRect(video -> video)",
            device->StretchRect(first, nullptr, second, nullptr, D3DTEXF_NONE))) return;
    through_target("upload then two copies", second);

    const RECT filled = {8, 8, 40, 24};
    const DWORD fill = 0x80c04020u;
    // Microsoft ColorFill changes only the specified rectangle of a DEFAULT plain surface.
    if (call("ColorFill(video)", device->ColorFill(first, &filled, fill))) {
        paint(expected, filled, fill);
        through_target("colour fill", first);
    }

    const RECT part = {0, 0, 16, 16};
    const POINT at = {44, 20};
    // Microsoft UpdateSurface copies the source rectangle at the destination point.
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

static void write_rows(const D3DLOCKED_RECT &lock, const image &pixels, UINT size)
{
    for (UINT y = 0; y < size; ++y)
        memcpy(static_cast<BYTE *>(lock.pBits) + y * lock.Pitch, &pixels[y * size], size * 4);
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
    struct Args {
        D3D9Options options;
        bool convert = false;
    } args;
    const auto parse = [](int, char *const *argv, void *data) {
        auto &parsed = *static_cast<Args *>(data);
        if (!strcmp(argv[0], "--convert") && !parsed.convert) {
            parsed.convert = true;
            return 1;
        }
        return parsed.options.alias(argv[0], "--warp-reference", PROBE_BASIC_RENDER);
    };
    if (!args.options.parse(argc, argv, parse, &args))
        return d3d9_setup_failure("arguments");
    const auto &options = args.options;
    IDirect3D9 *d3d = Direct3DCreate9(D3D_SDK_VERSION);
    HWND window = CreateWindowA("STATIC", "osvgpu", WS_OVERLAPPEDWINDOW, 0, 0, 128, 128,
                                nullptr, nullptr, nullptr, nullptr);
    D3DPRESENT_PARAMETERS pp = {};
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferWidth = pp.BackBufferHeight = extent;
    pp.hDeviceWindow = window;
    IDirect3DDevice9 *device = nullptr;
    if (FAILED(d3d9_create(d3d, options.common.adapter, pp, &device)))
        return d3d9_setup_failure("device creation");
    if (args.convert) {
        D3DDEVICE_CREATION_PARAMETERS created = {};
        if (FAILED(device->GetCreationParameters(&created)))
            return d3d9_setup_failure("device creation");
        const UINT ordinal = created.AdapterOrdinal;
        run_convert(d3d, ordinal, device, D3DFMT_A8R8G8B8, D3DFMT_X8R8G8B8, "A8R8G8B8 to X8R8G8B8");
        run_convert(d3d, ordinal, device, D3DFMT_X8R8G8B8, D3DFMT_A8R8G8B8, "X8R8G8B8 to A8R8G8B8");
    } else {
        run(device, D3DFMT_A8R8G8B8, "A8R8G8B8");
        run(device, D3DFMT_X8R8G8B8, "X8R8G8B8");
    }
    // GetRenderTargetData has already copied the judged results to system memory.
    if (args.convert && !d3d9_drain(device)) return d3d9_setup_failure("device drain");
    const ULONG left = device->Release();
    printf("device references left=%lu\n", left);
    d3d->Release();
    DestroyWindow(window);
    const bool passed = !failures && (!args.convert || !left);
    printf("%s failures=%u\n", passed ? "PASS" : "FAIL", failures);
    return d3d9_verdict("surface ops", passed);
}
