// SPDX-License-Identifier: MIT
/* CPU-only: the OpenedWrite trace lines (cards #199, #233 and #262), which the
 * other replays cannot see because they build the UMD with the trace off. Built
 * with OSVGPU_DDI_TRACE=1; the ETW calls are taken over, so nothing is written
 * outside the program. Each route that logs a line is run into a surface from
 * OpenResource and must give exactly that line; into a private surface, none.
 *
 * It also pins down what a Resolve|Present Blt into an opened surface does (card
 * #262): with the 4x qualification it is allowed for all three origins, as the
 * plain DXGI Blt is, and is refused before any lock when the surface does not
 * match or the device has no qualification. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <evntprov.h>
#include <wchar.h>

static ULONG WINAPI test_event_register(LPCGUID, PENABLECALLBACK, PVOID, PREGHANDLE);
static BOOLEAN WINAPI test_provider_enabled(REGHANDLE, UCHAR, ULONGLONG);
static ULONG WINAPI test_event(REGHANDLE, UCHAR, ULONGLONG, PCWSTR);
#define EventRegister test_event_register
#define EventProviderEnabled test_provider_enabled
#define EventWriteString test_event
#include "../src/um/osvgpu_umd_stub.c"
#undef EventWriteString
#undef EventProviderEnabled
#undef EventRegister
#include <assert.h>
#include <stdio.h>

#if !OSVGPU_DDI_TRACE
#error "build with -DOSVGPU_DDI_TRACE=1"
#endif

enum { WIDTH = 16, HEIGHT = 8, PITCH = 256, BYTES = 4096, ALLOCATIONS = 16 };
enum { OP_COPY = 1, OP_UPDATE = 2, OP_BLT = 3 };

static unsigned lines;
static unsigned line[6];

static ULONG WINAPI test_event_register(LPCGUID id, PENABLECALLBACK callback,
    PVOID context, PREGHANDLE handle)
{
    (void)id;
    (void)callback;
    (void)context;
    *handle = 7;
    return ERROR_SUCCESS;
}

static BOOLEAN WINAPI test_provider_enabled(REGHANDLE handle, UCHAR level,
    ULONGLONG keyword)
{
    (void)handle;
    (void)level;
    return keyword == 0;
}

static ULONG WINAPI test_event(REGHANDLE handle, UCHAR level, ULONGLONG keyword,
    PCWSTR message)
{
    (void)handle;
    (void)level;
    (void)keyword;
    if (!wcsncmp(message, L"OpenedWrite ", 12)) {
        assert(swscanf(message + 12, L"%x %x %x %x %x %x", &line[0], &line[1],
            &line[2], &line[3], &line[4], &line[5]) == 6);
        ++lines;
    }
    return ERROR_SUCCESS;
}

/* The allocations the mock kernel holds, by handle 500 + index, and the 4x one,
 * which is larger than the others. */
enum { MULTISAMPLED = 600 };
static BYTE pages[ALLOCATIONS][BYTES];
static BYTE multisampled[65536];
static unsigned locks;

static HRESULT APIENTRY test_lock(HANDLE device, D3DDDICB_LOCK *lock)
{
    (void)device;
    if (lock->hAllocation == MULTISAMPLED) {
        lock->pData = multisampled;
    } else {
        assert(lock->hAllocation >= 500 && lock->hAllocation < 500 + ALLOCATIONS);
        lock->pData = pages[lock->hAllocation - 500];
    }
    ++locks;
    return S_OK;
}

static HRESULT APIENTRY test_unlock(HANDLE device, const D3DDDICB_UNLOCK *unlock)
{
    (void)device;
    (void)unlock;
    return S_OK;
}

static osvgpu_umd_adapter adapter;
static osvgpu_umd_device device;
static D3DDDI_DEVICECALLBACKS callbacks;

/* The one line since `before`: operation, origin, allocation, extent, and no
 * copy packet (this device has no 2D engine to queue one on). */
static void expect_line(unsigned before, unsigned operation,
    const osvgpu_umd_resource *resource, unsigned width, unsigned height)
{
    if (lines != before + 1 || line[0] != operation ||
        line[1] != (unsigned)resource->pitch_origin ||
        line[2] != (unsigned)resource->allocation || line[3] != width ||
        line[4] != height || line[5] != 0) {
        fprintf(stderr, "operation %u into allocation %u: %u lines, last %u %u %u %u %u %u\n",
            operation, (unsigned)resource->allocation, lines - before, line[0], line[1],
            line[2], line[3], line[4], line[5]);
        assert(!"OpenedWrite line");
    }
}

/* A surface from OpenResource: another UMD's, or one of the miniport's two
 * standard allocations. */
static void open_surface(osvgpu_umd_resource *resource, enum osvgpu_pitch_origin origin,
    unsigned allocation, unsigned width, DXGI_FORMAT format)
{
    osvgpu_umd_resource_desc desc = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(desc), .width = width, .height = HEIGHT, .pitch = PITCH,
        .format = format, .allocation_bytes = BYTES};
    osvgpu_umd_standard_desc standard = {
        .magic = origin == OSVGPU_PITCH_OPEN_PRIMARY ? OSVGPU_WDDM_PRIMARY_MAGIC :
            OSVGPU_WDDM_STANDARD_MAGIC,
        .version = OSVGPU_WDDM_PRIMARY_VERSION, .size = sizeof(standard), .width = width,
        .height = HEIGHT, .pitch = PITCH, .format = format, .allocation_bytes = BYTES};
    D3DDDI_OPENALLOCATIONINFO info = {.hAllocation = allocation};
    if (origin == OSVGPU_PITCH_OPEN_UMD) {
        info.pPrivateDriverData = &desc;
        info.PrivateDriverDataSize = sizeof(desc);
    } else {
        info.pPrivateDriverData = &standard;
        info.PrivateDriverDataSize = sizeof(standard);
    }
    const D3D10DDIARG_OPENRESOURCE open = {.NumAllocations = 1, .pOpenAllocationInfo = &info};
    device.last_error = S_OK;
    osvgpu_open_resource((D3D10DDI_HDEVICE){&device}, &open,
        (D3D10DDI_HRESOURCE){resource}, (D3D10DDI_HRTRESOURCE){(HANDLE)16});
    assert(device.last_error == S_OK && resource->allocated && !resource->pixels &&
        resource->pitch_origin == origin);
}

/* A linear colour surface of the device's own. */
static void private_surface(osvgpu_umd_resource *resource, unsigned allocation,
    unsigned width)
{
    memset(resource, 0, sizeof(*resource));
    resource->magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
    resource->device = &device;
    resource->allocated = TRUE;
    resource->allocation = allocation;
    resource->pixels = pages[allocation - 500];
    resource->usage = D3D10_DDI_USAGE_DEFAULT;
    resource->format = DXGI_FORMAT_R8G8B8A8_UNORM;
    resource->desc.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    resource->desc.width = width;
    resource->desc.height = HEIGHT;
    resource->desc.pitch = PITCH;
    resource->desc.allocation_bytes = BYTES;
}

static void pattern(BYTE *bytes, unsigned salt)
{
    for (unsigned i = 0; i < BYTES; ++i) bytes[i] = (BYTE)(i * 7u + i / 251u + salt);
}

static int rows_equal(const BYTE *got, const BYTE *want, unsigned row_bytes, unsigned rows)
{
    for (unsigned y = 0; y < rows; ++y)
        if (memcmp(got + y * PITCH, want + y * PITCH, row_bytes)) return 0;
    return 1;
}

static HRESULT blt(osvgpu_umd_resource *source, osvgpu_umd_resource *destination,
    int resolve, int convert)
{
    DXGI_DDI_ARG_BLT args = {
        .hDevice = (DXGI_DDI_HDEVICE)(uintptr_t)&device,
        .hSrcResource = (DXGI_DDI_HRESOURCE)(uintptr_t)source,
        .hDstResource = (DXGI_DDI_HRESOURCE)(uintptr_t)destination,
        .DstRight = destination->desc.width, .DstBottom = destination->desc.height,
        .Rotate = DXGI_DDI_MODE_ROTATION_IDENTITY};
    args.Flags.Present = TRUE;
    args.Flags.Resolve = resolve;
    args.Flags.Convert = convert;
    return osvgpu_dxgi_blt_impl(&args);
}

int main(void)
{
    callbacks.pfnLockCb = test_lock;
    callbacks.pfnUnlockCb = test_unlock;
    device.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    device.callbacks = &callbacks;
    device.adapter = &adapter;
    const D3D10DDI_HDEVICE handle = {&device};

    osvgpu_umd_resource shared, standard, primary, own, source;
    open_surface(&shared, OSVGPU_PITCH_OPEN_UMD, 501, WIDTH, DXGI_FORMAT_R8G8B8A8_UNORM);
    open_surface(&standard, OSVGPU_PITCH_OPEN_STANDARD, 502, WIDTH, DXGI_FORMAT_R8G8B8A8_UNORM);
    open_surface(&primary, OSVGPU_PITCH_OPEN_PRIMARY, 503, WIDTH, DXGI_FORMAT_R8G8B8A8_UNORM);
    private_surface(&own, 504, WIDTH);
    private_surface(&source, 505, WIDTH);
    pattern(pages[5], 31);
    assert(lines == 0); /* Opening writes nothing. */

    /* Update: an 8x4 rectangle of an opened surface, and of a private one. */
    static BYTE data[BYTES], expected[BYTES];
    pattern(data, 90);
    const D3D10_DDI_BOX box = {0, 0, 0, 8, 4, 1};
    unsigned before = lines;
    device.last_error = S_OK;
    osvgpu_update_buffer(handle, (D3D10DDI_HRESOURCE){&shared}, 0, &box, data, PITCH, 0);
    assert(device.last_error == S_OK && rows_equal(pages[1], data, 8 * 4, 4));
    expect_line(before, OP_UPDATE, &shared, 8, 4);
    before = lines;
    osvgpu_update_buffer(handle, (D3D10DDI_HRESOURCE){&own}, 0, &box, data, PITCH, 0);
    assert(device.last_error == S_OK && rows_equal(pages[4], data, 8 * 4, 4) && lines == before);
    puts("OpenedWrite: an update of an opened surface is logged, of a private one not PASS");

    /* Copy: the whole of a private surface. */
    before = lines;
    osvgpu_copy_resource(handle, (D3D10DDI_HRESOURCE){&standard},
        (D3D10DDI_HRESOURCE){&source});
    assert(device.last_error == S_OK && rows_equal(pages[2], pages[5], WIDTH * 4, HEIGHT));
    expect_line(before, OP_COPY, &standard, WIDTH, HEIGHT);
    before = lines;
    osvgpu_copy_resource(handle, (D3D10DDI_HRESOURCE){&own}, (D3D10DDI_HRESOURCE){&source});
    assert(device.last_error == S_OK && rows_equal(pages[4], pages[5], WIDTH * 4, HEIGHT) &&
        lines == before);
    puts("OpenedWrite: a copy into an opened surface is logged, into a private one not PASS");

    /* A plain DXGI Blt. */
    before = lines;
    assert(blt(&source, &primary, FALSE, FALSE) == S_OK &&
        rows_equal(pages[3], pages[5], WIDTH * 4, HEIGHT));
    expect_line(before, OP_BLT, &primary, WIDTH, HEIGHT);
    before = lines;
    memset(pages[4], 0, BYTES);
    assert(blt(&source, &own, FALSE, FALSE) == S_OK &&
        rows_equal(pages[4], pages[5], WIDTH * 4, HEIGHT) && lines == before);
    puts("OpenedWrite: a DXGI Blt into an opened surface is logged, into a private one not PASS");

    /* Resolve|Present Blts. All four samples of every pixel are one colour, so
     * the resolve of it is that colour. */
    struct osvgpu_mip_layout samples;
    assert(!osvgpu_rgba8_4x_layout_make(WIDTH, HEIGHT, &samples));
    const UINT sample_bytes = (samples.bytes + 4095u) & ~4095u;
    assert(sample_bytes <= sizeof(multisampled));
    const BYTE colour[4] = {200, 100, 40, 255}, swapped[4] = {40, 100, 200, 255};
    for (UINT i = 0; i < sample_bytes; ++i) multisampled[i] = colour[i % 4];
    osvgpu_umd_resource four;
    private_surface(&four, 506, WIDTH);
    four.allocation = MULTISAMPLED;
    four.pixels = multisampled;
    four.presentable = TRUE;
    four.format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    four.desc.flags = OSVGPU_UMD_RESOURCE_RGBA8_4X;
    four.desc.pitch = samples.levels[0].row_bytes;
    four.desc.allocation_bytes = sample_bytes;

    osvgpu_umd_resource bgra;
    open_surface(&bgra, OSVGPU_PITCH_OPEN_STANDARD, 507, WIDTH, DXGI_FORMAT_B8G8R8A8_UNORM);
    const struct {
        osvgpu_umd_resource *surface;
        const BYTE *want;
        int convert;
    } resolves[] = {{&shared, colour, FALSE}, {&standard, colour, FALSE},
        {&primary, colour, FALSE}, {&bgra, swapped, TRUE}};

    /* Without the qualification: refused before any lock, but logged on entry. */
    for (unsigned i = 0; i < ARRAYSIZE(resolves); ++i) {
        before = lines;
        const unsigned locked = locks;
        assert(blt(&four, resolves[i].surface, TRUE, resolves[i].convert) ==
            DXGI_ERROR_UNSUPPORTED && locks == locked);
        expect_line(before, OP_BLT, resolves[i].surface, WIDTH, HEIGHT);
    }
    device.qualify_rgba8_4x = TRUE;
    for (unsigned i = 0; i < ARRAYSIZE(resolves); ++i) {
        BYTE *written = pages[resolves[i].surface->allocation - 500];
        memset(written, 0xcd, BYTES);
        before = lines;
        assert(blt(&four, resolves[i].surface, TRUE, resolves[i].convert) == S_OK);
        expect_line(before, OP_BLT, resolves[i].surface, WIDTH, HEIGHT);
        memset(expected, 0xcd, BYTES);
        for (UINT y = 0; y < HEIGHT; ++y)
            for (UINT x = 0; x < WIDTH; ++x)
                memcpy(expected + y * PITCH + x * 4, resolves[i].want, 4);
        assert(!memcmp(written, expected, BYTES));
    }
    puts("Resolve|Present Blt into opened UMD, standard and primary surfaces: allowed with 4x, "
         "exact bytes, padding untouched, logged PASS");

    /* A surface of another width is not the one to resolve into. */
    osvgpu_umd_resource narrow;
    open_surface(&narrow, OSVGPU_PITCH_OPEN_STANDARD, 508, WIDTH - 1,
        DXGI_FORMAT_R8G8B8A8_UNORM);
    memset(pages[8], 0xcd, BYTES);
    before = lines;
    const unsigned locked = locks;
    assert(blt(&four, &narrow, TRUE, FALSE) == DXGI_ERROR_UNSUPPORTED && locks == locked);
    expect_line(before, OP_BLT, &narrow, WIDTH - 1, HEIGHT);
    for (unsigned i = 0; i < BYTES; ++i) assert(pages[8][i] == 0xcd);
    /* A private destination of a resolve is not logged. */
    private_surface(&own, 504, WIDTH);
    own.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    before = lines;
    assert(blt(&four, &own, TRUE, FALSE) == S_OK && lines == before);
    puts("Resolve|Present Blt: a mismatched opened surface is refused before any lock PASS");
    puts("UMD OpenedWrite trace CPU tests passed");
    return 0;
}
