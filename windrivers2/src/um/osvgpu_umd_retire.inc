/* SPDX-License-Identifier: MIT */
/* Destroying an allocation and freeing its backing pages.
 *
 * The pages are the driver's own memory, given to the kernel as pSystemMem.
 * DeallocateCb may return while DxgKrnl still holds the destruction back for
 * queued work that names the allocation (AssumeNotInUse clear), so the pages
 * must outlive that work. An event queued on the context behind everything
 * submitted so far tells when it has retired; until then the pages wait here,
 * in submission order. The device has one context, so the events complete in
 * order.
 *
 * The test for outstanding work is per device, not per allocation: pages are
 * freed at once only if no submission is outstanding. This covers every path
 * that names an allocation (draws, copies, presents, renamed backings,
 * internal buffers) without any of them recording the use.
 *
 * If no event can be queued, or the list is full, the destruction is
 * synchronous: DeallocateCb2 with SynchronousDestroy returns once the kernel
 * has reclaimed the surface, after the queued work. If even that cannot be
 * done, the pages are never freed: a leak, not a use after free. */
#define OSVGPU_DEFERRED_MAX_ENTRIES 128u
#define OSVGPU_DEFERRED_MAX_BYTES ((SIZE_T)64u << 20)
/* DestroyDevice: longer than the two second GPU timeout and its recovery. A
 * device whose signals already fail is not expected to retire anything. */
#define OSVGPU_DEFERRED_DRAIN_MS 10000u
#define OSVGPU_DEFERRED_LOST_DRAIN_MS 100u

#if OSVGPU_DDI_TRACE
#define OSVGPU_RETIRE_TRACE(label, value) osvgpu_trace_status(label, (HRESULT)(value))
#else
#define OSVGPU_RETIRE_TRACE(label, value) ((void)0)
#endif

struct osvgpu_umd_deferred {
    struct osvgpu_umd_deferred *next;
    void *pixels;
    SIZE_T bytes;
    HANDLE retired;
    UINT64 serial; /* Submissions made before the event was queued. */
};

static void osvgpu_pop_deferred(osvgpu_umd_device *device, BOOL retired)
{
    struct osvgpu_umd_deferred *entry = device->deferred_head;
    device->deferred_head = entry->next;
    if (!device->deferred_head) device->deferred_tail = NULL;
    --device->deferred_count;
    device->deferred_bytes -= entry->bytes;
    if (!retired)
        OSVGPU_RETIRE_TRACE("RetirePagesKeptAtDeviceDestroy", entry->bytes);
    if (retired) {
        device->retired_serial = entry->serial;
        VirtualFree(entry->pixels, 0, MEM_RELEASE);
    }
    CloseHandle(entry->retired);
    HeapFree(GetProcessHeap(), 0, entry);
}

/* Frees what has retired. Never waits. */
static void osvgpu_drain_retired(osvgpu_umd_device *device)
{
    while (device->deferred_head &&
           WaitForSingleObject(device->deferred_head->retired, 0) == WAIT_OBJECT_0)
        osvgpu_pop_deferred(device, TRUE);
}

/* For DestroyDevice, while the context still exists. Pages whose work has not
 * retired in time stay allocated. */
static void osvgpu_drain_at_device_destroy(osvgpu_umd_device *device)
{
    const DWORD budget = device->deferred_drain_ms ? device->deferred_drain_ms :
        device->retirement_lost ? OSVGPU_DEFERRED_LOST_DRAIN_MS : OSVGPU_DEFERRED_DRAIN_MS;
    const ULONGLONG end = GetTickCount64() + budget;
    while (device->deferred_head) {
        const ULONGLONG now = GetTickCount64();
        const DWORD wait = WaitForSingleObject(device->deferred_head->retired,
            now < end ? (DWORD)(end - now) : 0);
        osvgpu_pop_deferred(device, wait == WAIT_OBJECT_0);
    }
}

/* An event that is set once all work submitted so far has retired. */
static HANDLE osvgpu_queue_retirement(osvgpu_umd_device *device)
{
    if (!device->context_created ||
        !device->callbacks->pfnSignalSynchronizationObject2Cb)
        return NULL;
    HANDLE event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!event) return NULL;
    D3DDDICB_SIGNALSYNCHRONIZATIONOBJECT2 signal = {0};
    signal.hContext = device->context;
    signal.Flags.EnqueueCpuEvent = TRUE;
    signal.CpuEventHandle = event;
    if (FAILED(device->callbacks->pfnSignalSynchronizationObject2Cb(
            device->runtime_device.handle, &signal))) {
        CloseHandle(event);
        device->retirement_lost = TRUE;
        return NULL;
    }
    return event;
}

/* Destroys the runtime resource's allocations, or the one named by handle, and
 * frees pixels (bytes long, NULL if the driver owns none) when that is safe.
 * On failure the kernel may still own the pages, so they are kept. The caller
 * must not use pixels afterwards. */
static HRESULT osvgpu_destroy_allocation(osvgpu_umd_device *device,
    HANDLE runtime_resource, const D3DKMT_HANDLE *handle, void *pixels, SIZE_T bytes)
{
    osvgpu_drain_retired(device);
    const BOOL outstanding = pixels && device->submitted_serial != device->retired_serial;
    struct osvgpu_umd_deferred *entry = NULL;
    if (outstanding && device->deferred_count < OSVGPU_DEFERRED_MAX_ENTRIES &&
        bytes <= OSVGPU_DEFERRED_MAX_BYTES - device->deferred_bytes) {
        entry = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*entry));
        if (entry && !(entry->retired = osvgpu_queue_retirement(device))) {
            HeapFree(GetProcessHeap(), 0, entry);
            entry = NULL;
        }
    }
    if (outstanding && !entry && device->callbacks->pfnDeallocate2Cb) {
        D3DDDICB_DEALLOCATE2 synchronous;
        memset(&synchronous, 0, sizeof(synchronous));
        synchronous.hResource = runtime_resource;
        synchronous.NumAllocations = handle ? 1u : 0u;
        synchronous.HandleList = handle;
        synchronous.Flags.SynchronousDestroy = 1;
        const HRESULT status = device->callbacks->pfnDeallocate2Cb(
            device->runtime_device.handle, &synchronous);
        if (SUCCEEDED(status)) VirtualFree(pixels, 0, MEM_RELEASE);
        OSVGPU_RETIRE_TRACE("RetireSynchronousDestroy", status);
        return status;
    }
    D3DDDICB_DEALLOCATE deallocate;
    memset(&deallocate, 0, sizeof(deallocate));
    deallocate.hResource = runtime_resource;
    deallocate.NumAllocations = handle ? 1u : 0u;
    deallocate.HandleList = handle;
    const HRESULT status = device->callbacks->pfnDeallocateCb(
        device->runtime_device.handle, &deallocate);
    if (entry && SUCCEEDED(status)) {
        entry->pixels = pixels;
        entry->bytes = bytes;
        entry->serial = device->submitted_serial;
        if (device->deferred_tail) device->deferred_tail->next = entry;
        else device->deferred_head = entry;
        device->deferred_tail = entry;
        ++device->deferred_count;
        device->deferred_bytes += bytes;
        OSVGPU_RETIRE_TRACE("RetireDeferred waiting", device->deferred_count);
        osvgpu_drain_retired(device); /* The work may be done already. */
        return status;
    }
    if (entry) {
        CloseHandle(entry->retired);
        HeapFree(GetProcessHeap(), 0, entry);
    }
    if (SUCCEEDED(status) && pixels && !outstanding)
        VirtualFree(pixels, 0, MEM_RELEASE);
    else if (pixels)
        OSVGPU_RETIRE_TRACE("RetirePagesKept", status);
    return status;
}
