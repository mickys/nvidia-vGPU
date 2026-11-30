/* SPDX-License-Identifier: MIT */
/* Order of a copy into a buffer and the Present that follows at once (cards #72
 * and #77). The mock keeps what WDDM keeps: RenderCb appends a packet to its
 * context's queue, which runs in order, and a lock of an allocation returns
 * only when every queued packet that writes it has completed. Nothing completes
 * by itself, so whatever the driver did not wait for is still pending at
 * PresentCb.
 *
 * Two properties are checked separately:
 *  - order: every write to the presented surface was handed to RenderCb before
 *    PresentCb, on PresentCb's context. A flip is only safe without a CPU wait
 *    while this holds.
 *  - wait: no such write is still pending at PresentCb. A flip of a primary
 *    does not wait (card #72, after the DxgKrnl captures); a Present with a
 *    destination, a flip of another surface, and OSVGPU_FLIP_WAIT=1 do.
 *
 * The test cannot show that Windows holds a flip until the earlier packets of
 * its context have completed, or that the fence the miniport reports covers the
 * 2D engine's writes. Both need a real GPU and the real scheduler. */
enum { ORDER_PACKETS = 8 };
typedef struct {
    HANDLE context;
    D3DKMT_HANDLE written; /* The one allocation these packets write. */
} order_packet;
typedef struct {
    order_packet queue[ORDER_PACKETS];
    UINT queued, completed, locks[2], unlocks, presents;
    BOOL fail_lock;
    osvgpu_umd_device *device;
    HANDLE present_context;
    /* Observed inside PresentCb. */
    UINT pending_writes, foreign_writes, submitted_writes;
    BOOL unsubmitted;
} order_mock_state;
static order_mock_state order_mock;
static _Alignas(16) BYTE order_pixels[2][64 * 1024];

static HRESULT APIENTRY order_render(HANDLE handle, D3DDDICB_RENDER *render)
{
    const osvgpu_umd_device *device = order_mock.device;
    (void)handle;
    assert(order_mock.queued < ORDER_PACKETS);
    order_packet *packet = &order_mock.queue[order_mock.queued++];
    *packet = (order_packet){.context = render->hContext};
    for (UINT i = 0; i < render->NumAllocations; ++i)
        if (device->allocation_list[i].WriteOperation) {
            assert(!packet->written);
            packet->written = device->allocation_list[i].hAllocation;
        }
    return S_OK;
}
static HRESULT APIENTRY order_lock(HANDLE handle, D3DDDICB_LOCK *lock)
{
    (void)handle;
    assert(lock->hAllocation == 1601 || lock->hAllocation == 1602);
    if (order_mock.fail_lock)
        return E_OUTOFMEMORY;
    ++order_mock.locks[lock->hAllocation - 1601];
    /* The queue is first in, first out: waiting for one packet completes
     * every packet before it. */
    for (UINT i = order_mock.completed; i < order_mock.queued; ++i)
        if (order_mock.queue[i].written == lock->hAllocation)
            order_mock.completed = i + 1;
    lock->pData = order_pixels[lock->hAllocation - 1601];
    return S_OK;
}
static HRESULT APIENTRY order_unlock(HANDLE handle, const D3DDDICB_UNLOCK *unlock)
{
    (void)handle;
    order_mock.unlocks += unlock->NumAllocations;
    return S_OK;
}
static HRESULT APIENTRY order_present(HANDLE handle, DXGIDDICB_PRESENT *present)
{
    (void)handle;
    ++order_mock.presents;
    order_mock.present_context = present->hContext;
    order_mock.unsubmitted = order_mock.device->render_pending;
    for (UINT i = 0; i < order_mock.queued; ++i) {
        if (order_mock.queue[i].written != present->hSrcAllocation)
            continue;
        ++order_mock.submitted_writes;
        if (order_mock.queue[i].context != present->hContext)
            ++order_mock.foreign_writes;
        if (i >= order_mock.completed)
            ++order_mock.pending_writes;
    }
    return S_OK;
}

static BOOL order_holds(UINT expected_writes)
{
    return order_mock.presents == 1 && !order_mock.unsubmitted &&
        order_mock.submitted_writes == expected_writes && !order_mock.foreign_writes;
}
static BOOL order_waited(void)
{
    return order_mock.presents == 1 && !order_mock.pending_writes;
}

static void test_present_copy_order(void)
{
    osvgpu_umd_device device = {0};
    D3DDDI_DEVICECALLBACKS callbacks = {0};
    callbacks.pfnRenderCb = order_render;
    callbacks.pfnLockCb = order_lock;
    callbacks.pfnUnlockCb = order_unlock;
    osvgpu_wddm_color_copy command = {0};
    D3DDDI_ALLOCATIONLIST references[2] = {0};
    device.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    device.callbacks = &callbacks;
    device.present_callback = order_present;
    device.context_created = TRUE;
    device.context = (HANDLE)7;
    device.runtime_device.handle = &device;
    device.command_buffer = &command;
    device.command_buffer_size = sizeof(command);
    device.allocation_list = references;
    device.allocation_list_size = 2;
    const D3D10DDI_HDEVICE handle = {&device};

    /* 0: the copy's source. 1: the buffer that is presented. */
    osvgpu_umd_resource surfaces[2] = {0};
    for (UINT i = 0; i < 2; ++i) {
        osvgpu_umd_resource *surface = &surfaces[i];
        surface->magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
        surface->device = &device;
        surface->allocated = surface->resident = TRUE;
        surface->allocation = 1601 + i;
        surface->format = DXGI_FORMAT_B8G8R8A8_UNORM;
        surface->usage = D3D10_DDI_USAGE_DEFAULT;
        surface->desc.width = surface->desc.height = 64;
        surface->desc.pitch = 256;
        surface->desc.format = DXGI_FORMAT_B8G8R8A8_UNORM;
        surface->desc.allocation_bytes = sizeof(order_pixels[i]);
    }
    surfaces[1].scanout_primary = TRUE;
    const D3D10DDI_HRESOURCE source = {&surfaces[0]}, primary = {&surfaces[1]};
    DXGI_DDI_ARG_PRESENT args = {
        .hDevice = (DXGI_DDI_HDEVICE)&device,
        .hSurfaceToPresent = (DXGI_DDI_HRESOURCE)&surfaces[1],
    };
    BOOL runtime_called;
    const UINT tiled = OSVGPU_UMD_RESOURCE_TILED_MIPS |
        (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);

    /* Records need a registered provider; later tests replace or clear it. */
    const REGHANDLE saved_provider = osvgpu_present_trace_handle;
    osvgpu_present_trace_handle = 1;

    /* Present straight after a copy by the 2D engine (tiled to linear). Only a
     * flip (no destination) of a primary skips the wait. With no session
     * listening nothing is recorded; with one, a taken lock is. */
    static const struct { BOOL flip_wait, primary, blt, waits; } cases[] = {
        {FALSE, TRUE, FALSE, FALSE},  /* flip of a primary */
        {TRUE, TRUE, FALSE, TRUE},    /* the same, wait switched back on */
        {FALSE, FALSE, FALSE, TRUE},  /* flip of a surface that is no primary */
        {FALSE, TRUE, TRUE, TRUE},    /* Blt Present of a primary */
    };
    for (UINT n = 0; n < ARRAYSIZE(cases); ++n) {
        for (UINT listening = 0; listening < 2; ++listening) {
            order_mock = (order_mock_state){.device = &device};
            surfaces[0].desc.flags = tiled;
            surfaces[1].scanout_primary = cases[n].primary;
            surfaces[1].gpu_copy_written = FALSE;
            device.gpu_color_copy = TRUE;
            device.flip_wait = cases[n].flip_wait;
            args.hDstResource = cases[n].blt ? (DXGI_DDI_HRESOURCE)&surfaces[0] : 0;
            upload_event_count = 0;
            upload_provider_enabled = listening != 0;
            osvgpu_copy_region(handle, primary, 0, 0, 0, 0, source, 0, NULL);
            assert(device.last_error == S_OK && order_mock.queued == 1 &&
                order_mock.queue[0].written == 1602 && !order_mock.locks[1] &&
                surfaces[1].gpu_copy_written);
            const unsigned after_copy = upload_event_count;
            assert(after_copy == listening);
            assert(osvgpu_dxgi_present_impl(&args, &runtime_called) == S_OK && runtime_called);
            assert(order_mock.present_context == device.context);
            assert(order_holds(1));
            if (cases[n].waits) {
                assert(order_waited() && order_mock.locks[1] == 1 && order_mock.unlocks == 1);
                assert(!surfaces[1].gpu_copy_written && upload_event_count == after_copy + listening);
                if (listening)
                    assert(wcsstr(upload_event, L"op=present-wait ") &&
                        wcsstr(upload_event, L"w=64 h=64 ") && wcsstr(upload_event, L"src_usage=-1 ") &&
                        wcsstr(upload_event, L"dst_flags=0x0 ") &&
                        wcsstr(upload_event, cases[n].primary ? L"dst_primary=1 " : L"dst_primary=0 "));
                /* The next Present of an unwritten buffer neither waits nor records. */
                order_mock.presents = 0;
                assert(osvgpu_dxgi_present_impl(&args, &runtime_called) == S_OK);
                assert(order_waited() && order_mock.locks[1] == 1 &&
                    upload_event_count == after_copy + listening);
            } else {
                /* Still pending, in order: Windows holds the flip. The flag
                 * stays, so a later Blt Present of this buffer still waits. */
                assert(!order_waited() && order_mock.pending_writes == 1 &&
                    !order_mock.locks[1] && surfaces[1].gpu_copy_written &&
                    upload_event_count == after_copy);
                order_mock.presents = order_mock.pending_writes = 0;
                order_mock.submitted_writes = order_mock.foreign_writes = 0;
                args.hDstResource = (DXGI_DDI_HRESOURCE)&surfaces[0];
                assert(osvgpu_dxgi_present_impl(&args, &runtime_called) == S_OK);
                assert(order_waited() && order_mock.locks[1] == 1);
            }
            upload_provider_enabled = FALSE;
        }
    }
    args.hDstResource = 0;
    surfaces[1].scanout_primary = TRUE;
    surfaces[1].gpu_copy_written = FALSE;

    /* A lock that fails stops the Present before the runtime sees it. */
    device.flip_wait = TRUE;
    order_mock = (order_mock_state){.device = &device};
    osvgpu_copy_region(handle, primary, 0, 0, 0, 0, source, 0, NULL);
    order_mock.fail_lock = TRUE;
    runtime_called = FALSE; /* Present only ever sets it. */
    assert(osvgpu_dxgi_present_impl(&args, &runtime_called) == E_OUTOFMEMORY &&
        !runtime_called && !order_mock.presents && surfaces[1].gpu_copy_written);
    surfaces[1].gpu_copy_written = FALSE;

    /* A copy on the CPU (both linear) is complete when the copy returns: no
     * packet writes the buffer and Present takes no lock of its own. */
    order_mock = (order_mock_state){.device = &device};
    surfaces[0].desc.flags = 0;
    memset(order_pixels[0], 0x5a, sizeof(order_pixels[0]));
    memset(order_pixels[1], 0, sizeof(order_pixels[1]));
    osvgpu_copy_region(handle, primary, 0, 0, 0, 0, source, 0, NULL);
    assert(device.last_error == S_OK && !order_mock.queued && order_mock.unlocks == 2 &&
        !surfaces[1].gpu_copy_written &&
        !memcmp(order_pixels[1], order_pixels[0], 64 * 256));
    assert(osvgpu_dxgi_present_impl(&args, &runtime_called) == S_OK);
    assert(order_holds(0) && order_waited() && order_mock.locks[1] == 1);
    device.flip_wait = FALSE;

    /* Control: the checks do see what they are for. A flip that does not wait
     * leaves the write pending, in order. */
    order_mock = (order_mock_state){.device = &device};
    surfaces[0].desc.flags = tiled;
    osvgpu_copy_region(handle, primary, 0, 0, 0, 0, source, 0, NULL);
    assert(osvgpu_dxgi_present_impl(&args, &runtime_called) == S_OK);
    assert(order_holds(1) && !order_waited() && order_mock.pending_writes == 1);
    surfaces[1].gpu_copy_written = FALSE;
    /* A writer on another context breaks the order. */
    order_mock = (order_mock_state){.device = &device};
    device.context = (HANDLE)8;
    osvgpu_copy_region(handle, primary, 0, 0, 0, 0, source, 0, NULL);
    surfaces[1].gpu_copy_written = FALSE;
    device.context = (HANDLE)7;
    assert(osvgpu_dxgi_present_impl(&args, &runtime_called) == S_OK);
    assert(!order_holds(1) && order_mock.foreign_writes == 1);

    osvgpu_present_trace_handle = saved_provider;
    puts("UMD copy then Present: writer queued first on the Present's context; a flip of a primary "
        "does not wait, other presents do; CPU copy complete without a Present lock");
}
