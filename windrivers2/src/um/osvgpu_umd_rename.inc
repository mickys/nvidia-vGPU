/* SPDX-License-Identifier: MIT */
/* Dynamic buffer renaming.
 *
 * The miniport backs each allocation with pinned system pages at a fixed GPU
 * address, so the video memory manager cannot rename one. A buffer that the GPU
 * only reads gets more backings on demand instead. A Map with discard moves the
 * resource to a backing the GPU has finished with. Draw packets name
 * allocations when they are built, so submitted work keeps reading the backing
 * it was recorded with.
 *
 * LockCb does not serve here: on this adapter it waits for submitted work even
 * with IgnoreSync, and DonotWait probes did not find idle backings. The pages
 * are the driver's own and stay pinned, so it writes through its own pointer and
 * learns that a retired backing is idle from an event queued on the context
 * behind the work that read it. */
/* Each backing is a host allocation, about 0.1 s to create today, so the set
 * stays small: eight cover seven discards of a buffer in flight. A caller that
 * discards faster than the GPU retires draws then waits for the oldest. */
#define OSVGPU_RENAME_MAX_BACKINGS 8u
#define OSVGPU_RENAME_BUDGET_BYTES (4u << 20)
/* UpdateSubresource of part of a larger buffer waits instead: renaming would
 * copy the whole buffer for each update. Constant buffers fit this bound. */
#define OSVGPU_RENAME_PARTIAL_BYTES 65536u
/* Longer than the two second GPU timeout and its recovery. */
#define OSVGPU_RENAME_WAIT_MS 10000u

typedef struct osvgpu_umd_backing {
    D3DKMT_HANDLE allocation;
    void *pixels;
    UINT64 gpu_virtual_address;
    UINT64 pending_paging_fence;
    BOOL resident, residency_reference;
    BOOL internal;  /* FALSE for the runtime resource's own allocation. */
    HANDLE retired; /* Set once the work queued before retirement is done. */
    BOOL waiting;   /* An enqueued signal of that event has not been seen. */
} osvgpu_umd_backing;

struct osvgpu_umd_rename {
    UINT spares, limit;
    /* Only internal, retired and waiting are kept here for the current one;
     * the resource record holds the rest. */
    osvgpu_umd_backing current;
    osvgpu_umd_backing spare[OSVGPU_RENAME_MAX_BACKINGS - 1u]; /* Oldest first. */
};

/* Only the CPU may write such a buffer, so the current backing always holds its
 * contents and nothing outside the device names its allocation. */
static BOOL osvgpu_buffer_renamable(const osvgpu_umd_resource *resource)
{
    const UINT binds = D3D10_DDI_BIND_VERTEX_BUFFER | D3D10_DDI_BIND_INDEX_BUFFER |
        D3D10_DDI_BIND_CONSTANT_BUFFER | D3D10_DDI_BIND_SHADER_RESOURCE;
    return resource->desc.flags == OSVGPU_UMD_RESOURCE_BUFFER &&
        resource->allocated && resource->allocation && resource->pixels &&
        !resource->misc_flags && !resource->linear_mip_count &&
        !(resource->bind_flags & ~binds) && !resource->gpu_copy_written;
}

static void osvgpu_backing_store(const osvgpu_umd_resource *resource,
    osvgpu_umd_backing *backing)
{
    *backing = resource->rename->current;
    backing->allocation = resource->allocation;
    backing->pixels = resource->pixels;
    backing->gpu_virtual_address = resource->desc.gpu_virtual_address;
    backing->pending_paging_fence = resource->pending_paging_fence;
    backing->resident = resource->resident;
    backing->residency_reference = resource->residency_reference;
}

static void osvgpu_backing_fields(osvgpu_umd_resource *resource,
    const osvgpu_umd_backing *backing)
{
    resource->allocation = backing->allocation;
    resource->pixels = backing->pixels;
    resource->desc.user_address = (UINT64)(ULONG_PTR)backing->pixels;
    resource->desc.gpu_virtual_address = backing->gpu_virtual_address;
    resource->pending_paging_fence = backing->pending_paging_fence;
    resource->resident = backing->resident;
    resource->residency_reference = backing->residency_reference;
}

/* Makes a backing the GPU has finished with, or never used, current. */
static void osvgpu_backing_load(osvgpu_umd_resource *resource,
    const osvgpu_umd_backing *backing)
{
    osvgpu_backing_fields(resource, backing);
    resource->rename->current = *backing;
    resource->rename->current.waiting = FALSE;
    resource->gpu_referenced = FALSE;
}

/* The internal-buffer helpers work on a resource record. */
static void osvgpu_backing_record(const osvgpu_umd_resource *resource,
    osvgpu_umd_resource *record)
{
    memset(record, 0, sizeof(*record));
    record->magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
    record->device = resource->device;
    record->desc = resource->desc;
}

static HRESULT osvgpu_backing_create(const osvgpu_umd_resource *resource,
    osvgpu_umd_backing *backing)
{
    const osvgpu_umd_device *device = resource->device;
    if (!device->callbacks->pfnAllocateCb || !device->callbacks->pfnDeallocateCb ||
        !device->callbacks->pfnEvictCb)
        return DXGI_ERROR_UNSUPPORTED;
    osvgpu_umd_resource record;
    osvgpu_backing_record(resource, &record);
    record.pixels = VirtualAlloc(NULL, resource->desc.allocation_bytes,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!record.pixels) return E_OUTOFMEMORY;
    record.desc.user_address = (UINT64)(ULONG_PTR)record.pixels;
    record.desc.gpu_virtual_address = 0;
    const HRESULT status = osvgpu_allocate_internal_buffer(&record);
    if (FAILED(status)) {
        /* An allocation that failed to become resident still has an owner. */
        if (record.allocated) osvgpu_release_internal_buffer(&record);
        return status;
    }
    *backing = (osvgpu_umd_backing){
        .allocation = record.allocation, .pixels = record.pixels,
        .gpu_virtual_address = record.desc.gpu_virtual_address,
        .pending_paging_fence = record.pending_paging_fence,
        .resident = record.resident,
        .residency_reference = record.residency_reference,
        .internal = TRUE,
    };
    return S_OK;
}

/* Queues the backing's event behind all work submitted so far. */
static HRESULT osvgpu_backing_retire(osvgpu_umd_device *device,
    osvgpu_umd_backing *backing)
{
    if (!device->context_created ||
        !device->callbacks->pfnSignalSynchronizationObject2Cb)
        return DXGI_ERROR_UNSUPPORTED;
    /* An earlier signal still on its way must not satisfy this retirement. */
    if (backing->retired && backing->waiting) {
        CloseHandle(backing->retired);
        backing->retired = NULL;
    }
    if (backing->retired) {
        if (!ResetEvent(backing->retired)) return E_FAIL;
    } else {
        backing->retired = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (!backing->retired) return E_OUTOFMEMORY;
    }
    D3DDDICB_SIGNALSYNCHRONIZATIONOBJECT2 signal = {0};
    signal.hContext = device->context;
    signal.Flags.EnqueueCpuEvent = TRUE;
    signal.CpuEventHandle = backing->retired;
    const HRESULT status = device->callbacks->pfnSignalSynchronizationObject2Cb(
        device->runtime_device.handle, &signal);
    backing->waiting = SUCCEEDED(status);
    return status;
}

static HRESULT osvgpu_backing_wait(osvgpu_umd_backing *backing, DWORD milliseconds)
{
    if (!backing->waiting) return S_OK;
    const DWORD result = WaitForSingleObject(backing->retired, milliseconds);
    if (result == WAIT_OBJECT_0) {
        backing->waiting = FALSE;
        return S_OK;
    }
    return result == WAIT_TIMEOUT && !milliseconds ?
        D3DDDIERR_WASSTILLDRAWING : D3DDDIERR_DEVICEREMOVED;
}

/* The blocking runtime lock, for when no event can be queued. It waits for the
 * GPU and the lock itself is not needed. */
static HRESULT osvgpu_wait_by_lock(osvgpu_umd_resource *resource)
{
    osvgpu_umd_device *device = resource->device;
    D3DDDICB_LOCK lock = {0};
    lock.hAllocation = resource->allocation;
    lock.Flags.LockEntire = TRUE;
    lock.Flags.WriteOnly = TRUE;
    HRESULT status = device->callbacks->pfnLockCb(device->runtime_device.handle, &lock);
    if (FAILED(status)) return status;
    D3DDDICB_UNLOCK unlock = {0};
    unlock.NumAllocations = 1;
    unlock.phAllocations = &lock.hAllocation;
    status = device->callbacks->pfnUnlockCb(device->runtime_device.handle, &unlock);
    if (SUCCEEDED(status)) resource->gpu_referenced = FALSE;
    return status;
}

static struct osvgpu_umd_rename *osvgpu_rename_state(osvgpu_umd_resource *resource)
{
    struct osvgpu_umd_rename *rename = resource->rename;
    if (rename) return rename;
    rename = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*rename));
    if (!rename) return NULL;
    const UINT64 pages = ((UINT64)resource->desc.allocation_bytes + 4095u) & ~(UINT64)4095u;
    const UINT64 fit = OSVGPU_RENAME_BUDGET_BYTES / (pages ? pages : 4096u);
    rename->limit = fit < 2u ? 2u : fit > OSVGPU_RENAME_MAX_BACKINGS ?
        OSVGPU_RENAME_MAX_BACKINGS : (UINT)fit;
    resource->rename = rename;
    return rename;
}

/* Leaves resource->pixels safe to overwrite; its old contents may be lost. The
 * work that reads them must already be submitted. WASSTILLDRAWING is possible
 * only when the caller cannot wait. */
static HRESULT osvgpu_rename(osvgpu_umd_resource *resource, BOOL wait)
{
    osvgpu_umd_device *device = resource->device;
    if (!resource->gpu_referenced) return S_OK;
    struct osvgpu_umd_rename *rename = osvgpu_rename_state(resource);
    if (!rename)
        return wait ? osvgpu_wait_by_lock(resource) : D3DDDIERR_WASSTILLDRAWING;

    /* Backings retire in order. If the oldest is busy, every newer one is. */
    osvgpu_umd_backing next = {0};
    BOOL have_next = rename->spares &&
        osvgpu_backing_wait(&rename->spare[0], 0) == S_OK;
    BOOL take_oldest = have_next;
    if (!have_next && rename->spares + 1u < rename->limit) {
        have_next = SUCCEEDED(osvgpu_backing_create(resource, &next));
        /* Do not retry a failing allocation on each later Map. */
        if (!have_next) rename->limit = rename->spares + 1u;
    }
    if (!have_next && rename->spares) {
        if (!wait) return D3DDDIERR_WASSTILLDRAWING;
        const HRESULT status = osvgpu_backing_wait(&rename->spare[0],
            OSVGPU_RENAME_WAIT_MS);
        if (FAILED(status)) return status;
        have_next = take_oldest = TRUE;
    }

    HRESULT status = osvgpu_backing_retire(device, &rename->current);
    if (FAILED(status)) {
        if (have_next && !take_oldest) {
            osvgpu_umd_resource record;
            osvgpu_backing_record(resource, &record);
            osvgpu_backing_fields(&record, &next);
            record.allocated = TRUE;
            osvgpu_release_internal_buffer(&record);
        }
        return wait ? osvgpu_wait_by_lock(resource) : D3DDDIERR_WASSTILLDRAWING;
    }
    if (!have_next) {
        /* A single backing: wait for it where it is. */
        status = osvgpu_backing_wait(&rename->current,
            wait ? OSVGPU_RENAME_WAIT_MS : 0);
        if (SUCCEEDED(status)) resource->gpu_referenced = FALSE;
        return status;
    }
    if (take_oldest) {
        next = rename->spare[0];
        memmove(rename->spare, rename->spare + 1,
            (rename->spares - 1u) * sizeof(rename->spare[0]));
        --rename->spares;
    }
    osvgpu_backing_store(resource, &rename->spare[rename->spares++]);
    osvgpu_backing_load(resource, &next);
    return S_OK;
}

/* Leaves the runtime's own allocation current for the ordinary destroy path and
 * releases every other backing. */
static void osvgpu_rename_release(osvgpu_umd_resource *resource)
{
    struct osvgpu_umd_rename *rename = resource->rename;
    if (!rename) return;
    if (rename->current.internal)
        for (UINT i = 0; i < rename->spares; ++i) {
            if (rename->spare[i].internal) continue;
            const osvgpu_umd_backing original = rename->spare[i];
            osvgpu_backing_store(resource, &rename->spare[i]);
            osvgpu_backing_fields(resource, &original);
            rename->current = original;
            break;
        }
    for (UINT i = 0; i < rename->spares; ++i) {
        osvgpu_umd_resource record;
        osvgpu_backing_record(resource, &record);
        osvgpu_backing_fields(&record, &rename->spare[i]);
        record.allocated = TRUE;
        if (rename->spare[i].retired) CloseHandle(rename->spare[i].retired);
        osvgpu_release_internal_buffer(&record);
    }
    if (rename->current.retired) CloseHandle(rename->current.retired);
    HeapFree(GetProcessHeap(), 0, rename);
    resource->rename = NULL;
    osvgpu_cancel_render_for_allocation(resource->device, resource->allocation);
}
