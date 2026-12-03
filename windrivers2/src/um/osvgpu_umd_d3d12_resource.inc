/* Linear, pinned backing for the D3D12 clear and copy bring-up. Heap and
 * resource private storage belong to the runtime. Each live handle owns a
 * reference to the separately allocated backing. */
#define OSVGPU_D3D12_RESOURCE_ALIGNMENT 65536u
#define OSVGPU_D3D12_ROW_ALIGNMENT 256u

struct osvgpu_d3d12_heap_backing {
    struct osvgpu_d3d12_device *device;
    struct osvgpu_d3d12_heap_backing *retained_next;
    volatile LONG references;
    BYTE *memory;
    D3DKMT_HANDLE allocation;
    D3DKMT_HANDLE paging_queue;
    D3DGPU_VIRTUAL_ADDRESS address;
    UINT bytes;
    D3D12DDI_CPU_PAGE_PROPERTY cpu_property;
};

struct osvgpu_d3d12_heap {
    struct osvgpu_d3d12_heap_backing *backing;
};

struct osvgpu_d3d12_resource {
    struct osvgpu_d3d12_heap_backing *backing;
    UINT64 offset;
    UINT bytes;
    UINT width;
    UINT height;
    UINT pitch;
    DXGI_FORMAT format;
    D3D12DDI_RESOURCE_TYPE type;
};

/* The callers bound bytes before narrowing. Widen before rounding. */
static UINT64 osvgpu_d3d12_align_bytes(UINT bytes, UINT64 alignment)
{
    return ((UINT64)bytes + alignment - 1) & ~(alignment - 1);
}

static BOOL osvgpu_d3d12_resource_layout(const D3D12DDIARG_CREATERESOURCE_0003 *args,
    struct osvgpu_d3d12_resource *layout)
{
    if (!args || !args->Width || args->Width > OSVGPU_RESOURCE_MAX_BYTES ||
        args->DepthOrArraySize != 1 || args->MipLevels != 1 ||
        args->SampleDesc.Count != 1 || args->SampleDesc.Quality ||
        (args->Layout != D3D12DDI_TL_ROW_MAJOR && args->Layout != D3D12DDI_TL_UNDEFINED))
        return FALSE;

    *layout = (struct osvgpu_d3d12_resource){
        .height = args->Height,
        .format = args->Format, .type = args->ResourceType,
    };
    if (args->ResourceType == D3D12DDI_RT_BUFFER) {
        if (args->Format != DXGI_FORMAT_UNKNOWN || args->Height != 1 ||
            args->pRowMajorLayout ||
            (args->Flags & ~D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE))
            return FALSE;
        layout->width = (UINT)args->Width;
        layout->bytes = layout->pitch = layout->width;
        return TRUE;
    }

    /* The first clear path consumes an ordinary pitch-linear RGBA8 target. */
    if (args->ResourceType != D3D12DDI_RT_TEXTURE2D ||
        args->Format != DXGI_FORMAT_R8G8B8A8_UNORM ||
        !args->Height || args->Width > 16384 || args->Height > 16384 ||
        (args->Flags & ~(D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
                         D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE)))
        return FALSE;

    const UINT row_bytes = (UINT)args->Width * 4u;
    UINT64 pitch = osvgpu_d3d12_align_bytes(row_bytes, OSVGPU_D3D12_ROW_ALIGNMENT);
    if (args->pRowMajorLayout) {
        if (args->Layout != D3D12DDI_TL_ROW_MAJOR ||
            args->pRowMajorLayout->RowPitch < row_bytes ||
            args->pRowMajorLayout->RowPitch % OSVGPU_D3D12_ROW_ALIGNMENT)
            return FALSE;
        pitch = args->pRowMajorLayout->RowPitch;
    }
    if (pitch > (UINT64)OSVGPU_RESOURCE_MAX_BYTES / args->Height)
        return FALSE;
    const UINT64 bytes = pitch * args->Height;
    /* SlicePitch describes the distance between depth levels in a 3D texture. */
    layout->width = (UINT)args->Width;
    layout->pitch = (UINT)pitch;
    layout->bytes = (UINT)bytes;
    return TRUE;
}

static void osvgpu_d3d12_allocation_info(const struct osvgpu_d3d12_resource *layout,
    D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info)
{
    *info = (D3D12DDI_RESOURCE_ALLOCATION_INFO_0022){
        .ResourceDataSize = layout ? osvgpu_d3d12_align_bytes(
            layout->bytes, OSVGPU_D3D12_RESOURCE_ALIGNMENT) : ~(UINT64)0,
        .ResourceDataAlignment = OSVGPU_D3D12_RESOURCE_ALIGNMENT,
        .Layout = D3D12DDI_TL_ROW_MAJOR,
    };
}

static void APIENTRY osvgpu_d3d12_check_allocation_info(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATERESOURCE_0003 *args, D3D12DDI_RESOURCE_OPTIMIZATION_FLAGS flags,
    UINT32 alignment, UINT nodes, D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info)
{
    (void)flags;
    struct osvgpu_d3d12_resource layout;
    if (info)
        osvgpu_d3d12_allocation_info(osvgpu_d3d12_device_from(device) && nodes <= 1 &&
            (!alignment || alignment == OSVGPU_D3D12_RESOURCE_ALIGNMENT) &&
            osvgpu_d3d12_resource_layout(args, &layout) ? &layout : NULL, info);
}

static struct osvgpu_d3d12_resource *osvgpu_d3d12_resource_from(
    const struct osvgpu_d3d12_device *device, D3D12DDI_HRESOURCE handle)
{
    struct osvgpu_d3d12_resource *resource = handle.pDrvPrivate;
    return device && resource && resource->backing &&
        resource->backing->device == device ? resource : NULL;
}

static void APIENTRY osvgpu_d3d12_check_existing_allocation_info(D3D12DDI_HDEVICE device,
    D3D12DDI_HRESOURCE resource, D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info)
{
    if (info)
        osvgpu_d3d12_allocation_info(
            osvgpu_d3d12_resource_from(osvgpu_d3d12_device_from(device), resource), info);
}

static D3D12DDI_GPU_VIRTUAL_ADDRESS APIENTRY osvgpu_d3d12_resource_address(
    D3D12DDI_HDEVICE device, D3D12DDI_HRESOURCE handle)
{
    const struct osvgpu_d3d12_resource *resource =
        osvgpu_d3d12_resource_from(osvgpu_d3d12_device_from(device), handle);
    return resource ? resource->backing->address + resource->offset : 0;
}

static D3DKMT_HANDLE APIENTRY osvgpu_d3d12_resource_allocation(
    D3D12DDI_HDEVICE device, D3D10DDI_HRESOURCE handle)
{
    const struct osvgpu_d3d12_resource *resource =
        osvgpu_d3d12_resource_from(osvgpu_d3d12_device_from(device),
            (D3D12DDI_HRESOURCE){handle.pDrvPrivate});
    return resource ? resource->backing->allocation : 0;
}

/* CopyBufferRegion's view of a buffer (card #264): its address, size and
 * what of its heap lies mapped from it on. Tests may supply their own. */
#ifndef OSVGPU_D3D12_BUFFER_SPAN_DEFINED
#define OSVGPU_D3D12_BUFFER_SPAN_DEFINED 1
static BOOL osvgpu_d3d12_buffer_span(struct osvgpu_d3d12_device *device,
    D3D12DDI_HRESOURCE handle, struct osvgpu_d3d12_span *span)
{
    const struct osvgpu_d3d12_resource *resource = osvgpu_d3d12_resource_from(device, handle);
    if (!resource || resource->type != D3D12DDI_RT_BUFFER || !resource->backing->address ||
        resource->offset > resource->backing->bytes ||
        resource->bytes > resource->backing->bytes - resource->offset)
        return FALSE;
    *span = (struct osvgpu_d3d12_span){
        .address = resource->backing->address + resource->offset,
        .bytes = resource->bytes,
        .mapped = resource->backing->bytes - resource->offset,
    };
    return TRUE;
}
#endif

/* VidMm owns unresolved handles until teardown. Keep the corresponding
 * process pages and bookkeeping until process exit, when the OS can reclaim
 * both. DestroyDevice is a UMD callback and does not prove VidMm has drained. */
static PVOID volatile osvgpu_d3d12_retained_backings;

static void osvgpu_d3d12_retain_backing(struct osvgpu_d3d12_heap_backing *backing,
    HRESULT reason)
{
    struct osvgpu_d3d12_device *device = backing->device;
    backing->device = NULL;
    PVOID head = InterlockedCompareExchangePointer(&osvgpu_d3d12_retained_backings,
        NULL, NULL);
    PVOID previous;
    do {
        backing->retained_next = head;
        previous = head;
        head = InterlockedCompareExchangePointer(&osvgpu_d3d12_retained_backings,
            backing, previous);
    } while (head != previous);
    osvgpu_d3d12_remove_device(device, reason);
}

static void osvgpu_d3d12_release_backing(struct osvgpu_d3d12_heap_backing *backing)
{
    if (InterlockedDecrement(&backing->references))
        return;
    struct osvgpu_d3d12_device *device = backing->device;
    HRESULT status;
    if (backing->allocation) {
        const D3D12DDICB_DEALLOCATE_0022 deallocate = {
            .NumAllocations = 1, .HandleList = &backing->allocation,
            .Flags = D3D12DDI_DEALLOCATE_FLAGS_0022_SYNCHRONOUS_DESTROY,
        };
        status = device->core->pfnDeallocateCb(
            (D3D12DDI_HRTDEVICE){device->runtime_device}, &deallocate);
        if (FAILED(status))
            goto uncertain;
        backing->allocation = 0;
    }
    /* The reservation can outlive the allocation. Its release result does
     * not affect ownership of the pages after synchronous deallocation. */
    if (backing->memory) {
        VirtualFree(backing->memory, 0, MEM_RELEASE);
        backing->memory = NULL;
    }
    if (backing->address) {
        const D3DDDICB_FREEGPUVIRTUALADDRESS unmap = {
            .BaseAddress = backing->address, .Size = backing->bytes,
        };
        status = device->kernel->pfnFreeGpuVirtualAddressCb(device->runtime_device, &unmap);
        if (FAILED(status))
            goto uncertain;
        backing->address = 0;
    }
    HeapFree(GetProcessHeap(), 0, backing);
    return;

uncertain:
    osvgpu_d3d12_retain_backing(backing, status);
}

static HRESULT osvgpu_d3d12_map_backing(struct osvgpu_d3d12_heap_backing *backing)
{
    struct osvgpu_d3d12_device *device = backing->device;
    const D3DDDI_DEVICECALLBACKS *kernel = device->kernel;
    const HANDLE runtime = device->runtime_device;
    D3DDDICB_CREATEPAGINGQUEUE paging = {.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL};
    HRESULT status = kernel->pfnCreatePagingQueueCb(runtime, &paging);
    backing->paging_queue = paging.hPagingQueue;
    if (status == D3DDDIERR_DEVICEREMOVED)
        return status;
    if (!backing->paging_queue)
        return E_OUTOFMEMORY;
    if (FAILED(status)) {
        status = E_OUTOFMEMORY;
        goto done;
    }

    status = E_OUTOFMEMORY;
    if (!paging.FenceValueCPUVirtualAddress)
        goto done;
    D3DDDI_RESERVEGPUVIRTUALADDRESS reserve = {
        .Size = backing->bytes, .MaximumAddress = OSVGPU_GPFIFO_GPU_VA_LIMIT,
    };
    const HRESULT reserved = kernel->pfnReserveGpuVirtualAddressCb(runtime, &reserve);
    if (reserved == D3DDDIERR_DEVICEREMOVED) {
        status = reserved;
        goto done;
    }
    if (FAILED(reserved))
        goto done;
    backing->address = reserve.VirtualAddress;
    if (!backing->address || backing->address % OSVGPU_D3D12_RESOURCE_ALIGNMENT ||
        backing->address >= OSVGPU_GPFIFO_GPU_VA_LIMIT ||
        backing->bytes > OSVGPU_GPFIFO_GPU_VA_LIMIT - backing->address)
        goto done;

    D3DDDI_MAPGPUVIRTUALADDRESS map = {
        .BaseAddress = backing->address,
        .hPagingQueue = paging.hPagingQueue, .hAllocation = backing->allocation,
        .SizeInPages = backing->bytes / OSVGPU_PAGE_BYTES,
    };
    map.Protection.Write = 1;
    HRESULT result = kernel->pfnMapGpuVirtualAddressCb(runtime, &map);
    if (result == D3DDDIERR_DEVICEREMOVED)
        return result;
    if (FAILED(result) && result != E_PENDING)
        goto done;
    if (result == E_PENDING &&
        !osvgpu_d3d12_paging_done(paging.FenceValueCPUVirtualAddress, map.PagingFenceValue))
        return D3DDDIERR_DEVICEREMOVED;
    if (map.VirtualAddress != backing->address) {
        /* Paging completed. Retire the queue and allocation, and free only
         * the separately reserved range that this backing owns. */
        goto done;
    }

    D3DDDI_MAKERESIDENT resident = {
        .hPagingQueue = paging.hPagingQueue, .NumAllocations = 1,
        .AllocationList = &backing->allocation,
    };
    result = kernel->pfnMakeResidentCb(runtime, &resident);
    if (result == D3DDDIERR_DEVICEREMOVED)
        return result;
    if (result == E_PENDING) {
        if (!osvgpu_d3d12_paging_done(paging.FenceValueCPUVirtualAddress,
                resident.PagingFenceValue))
            return D3DDDIERR_DEVICEREMOVED;
        status = S_OK;
    } else if (SUCCEEDED(result)) {
        status = S_OK;
    }

done:;
    const D3DDDI_DESTROYPAGINGQUEUE destroy = {.hPagingQueue = paging.hPagingQueue};
    if (FAILED(kernel->pfnDestroyPagingQueueCb(runtime, &destroy)))
        return D3DDDIERR_DEVICEREMOVED;
    backing->paging_queue = 0;
    return status;
}

static HRESULT osvgpu_d3d12_new_backing(struct osvgpu_d3d12_device *device,
    const D3D12DDIARG_CREATEHEAP_0001 *args, struct osvgpu_d3d12_heap_backing **out)
{
    const D3DDDI_DEVICECALLBACKS *kernel = device->kernel;
    const D3D12DDI_CORELAYER_DEVICECALLBACKS_0062 *core = device->core;
    if (!kernel || !core || !core->pfnAllocateCb || !core->pfnDeallocateCb ||
        !kernel->pfnReserveGpuVirtualAddressCb ||
        !kernel->pfnCreatePagingQueueCb || !kernel->pfnDestroyPagingQueueCb ||
        !kernel->pfnMapGpuVirtualAddressCb || !kernel->pfnFreeGpuVirtualAddressCb ||
        !kernel->pfnMakeResidentCb)
        return E_OUTOFMEMORY;

    const UINT64 bytes = osvgpu_d3d12_align_bytes((UINT)args->ByteSize,
        OSVGPU_D3D12_RESOURCE_ALIGNMENT);
    if (bytes > OSVGPU_RESOURCE_MAX_BYTES)
        return E_OUTOFMEMORY;

    struct osvgpu_d3d12_heap_backing *backing = HeapAlloc(GetProcessHeap(),
        HEAP_ZERO_MEMORY, sizeof(*backing));
    if (!backing)
        return E_OUTOFMEMORY;
    backing->device = device;
    backing->references = 1;
    backing->cpu_property = args->CPUPageProperty;
    backing->bytes = (UINT)bytes;
    backing->memory = VirtualAlloc(NULL, backing->bytes, MEM_RESERVE | MEM_COMMIT,
        PAGE_READWRITE);
    HRESULT status = E_OUTOFMEMORY;
    if (!backing->memory)
        goto fail;

    /* The KMD sees a flat byte allocation. Views and copy commands consume
     * dimensions and pitch from the resource, including for placed textures. */
    osvgpu_umd_resource_desc desc = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(desc), .width = backing->bytes, .height = 1,
        .pitch = backing->bytes, .flags = OSVGPU_UMD_RESOURCE_BUFFER,
        .allocation_bytes = backing->bytes, .user_address = (UINT64)(ULONG_PTR)backing->memory,
    };
    D3D12DDI_ALLOCATION_INFO_0022 info = {
        .pSystemMem = backing->memory, .pPrivateDriverData = &desc,
        .PrivateDriverDataSize = sizeof(desc),
    };
    D3D12DDICB_ALLOCATE_0022 allocate = {.NumAllocations = 1, .pAllocationInfo = &info};
    const HRESULT allocated = core->pfnAllocateCb(
        (D3D12DDI_HRTDEVICE){device->runtime_device}, &allocate);
    backing->allocation = info.hAllocation;
    if (allocated == D3DDDIERR_DEVICEREMOVED) {
        osvgpu_d3d12_retain_backing(backing, allocated);
        return allocated;
    }
    if (FAILED(allocated) || !backing->allocation)
        goto fail;

    status = osvgpu_d3d12_map_backing(backing);
    if (status == D3DDDIERR_DEVICEREMOVED) {
        /* A pending operation or an undestroyed paging queue is owned by the
         * kernel until teardown. Do not unmap or free its backing here. */
        osvgpu_d3d12_retain_backing(backing, status);
        return status;
    }
    if (FAILED(status))
        goto fail;
    *out = backing;
    return S_OK;

fail:
    osvgpu_d3d12_release_backing(backing);
    return InterlockedCompareExchange(&device->removed, 0, 0) ?
        D3DDDIERR_DEVICEREMOVED : status;
}

static D3D12DDI_HEAP_AND_RESOURCE_SIZES APIENTRY osvgpu_d3d12_heap_sizes(
    D3D12DDI_HDEVICE device, const D3D12DDIARG_CREATEHEAP_0001 *heap,
    const D3D12DDIARG_CREATERESOURCE_0003 *resource,
    D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session)
{
    (void)device;
    (void)session;
    return (D3D12DDI_HEAP_AND_RESOURCE_SIZES){
        .Heap = heap ? sizeof(struct osvgpu_d3d12_heap) : 0,
        .Resource = resource ? sizeof(struct osvgpu_d3d12_resource) : 0,
    };
}

static HRESULT APIENTRY osvgpu_d3d12_create_heap_resource(D3D12DDI_HDEVICE handle,
    const D3D12DDIARG_CREATEHEAP_0001 *heap_args, D3D12DDI_HHEAP heap_handle,
    D3D12DDI_HRTRESOURCE runtime, const D3D12DDIARG_CREATERESOURCE_0003 *args,
    const D3D12DDI_CLEAR_VALUES *clear, D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session,
    D3D12DDI_HRESOURCE resource_handle)
{
    (void)runtime; /* This is an anonymous kernel allocation owned by the backing. */
    struct osvgpu_d3d12_device *device = osvgpu_d3d12_device_from(handle);
    struct osvgpu_d3d12_heap *heap = heap_handle.pDrvPrivate;
    struct osvgpu_d3d12_resource *resource = resource_handle.pDrvPrivate;
    if (heap_args && heap)
        *heap = (struct osvgpu_d3d12_heap){0};
    if (args && resource)
        *resource = (struct osvgpu_d3d12_resource){0};
    if (!device || session.pDrvPrivate || (!heap_args && !args) ||
        (heap_args && !heap) || (args && !resource))
        return E_OUTOFMEMORY;
    if (InterlockedCompareExchange(&device->removed, 0, 0))
        return D3DDDIERR_DEVICEREMOVED;

    struct osvgpu_d3d12_resource layout = {0};
    if (args && !osvgpu_d3d12_resource_layout(args, &layout))
        return E_OUTOFMEMORY;
    if (clear && (!args || layout.type != D3D12DDI_RT_TEXTURE2D ||
            !(args->Flags & D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET) ||
            clear->Format != layout.format))
        return E_OUTOFMEMORY;

    struct osvgpu_d3d12_heap_backing *backing;
    if (heap_args) {
        const UINT supported_flags = D3D12DDI_HEAP_FLAG_BUFFERS |
            D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES | D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES;
        if (!heap_args->ByteSize || heap_args->ByteSize > OSVGPU_RESOURCE_MAX_BYTES ||
            layout.bytes > heap_args->ByteSize ||
            (heap_args->Alignment && heap_args->Alignment != OSVGPU_D3D12_RESOURCE_ALIGNMENT) ||
            heap_args->CreationNodeMask > 1 || heap_args->VisibleNodeMask > 1 ||
            (heap_args->Flags & ~supported_flags) ||
            (heap_args->MemoryPool != D3D12DDI_MEMORY_POOL_L0 &&
             heap_args->MemoryPool != D3D12DDI_MEMORY_POOL_L1) ||
            (heap_args->CPUPageProperty != D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE &&
             (heap_args->MemoryPool != D3D12DDI_MEMORY_POOL_L0 ||
              heap_args->CPUPageProperty != D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK ||
              (args && layout.type != D3D12DDI_RT_BUFFER))) ||
            (args && (args->ReuseBufferGPUVA.BaseAddress.UMD.hResource.pDrvPrivate ||
                      args->ReuseBufferGPUVA.BaseAddress.UMD.Offset)))
            return E_OUTOFMEMORY;

        const HRESULT status = osvgpu_d3d12_new_backing(device, heap_args, &backing);
        if (FAILED(status))
            return status;
        heap->backing = backing;
    } else {
        /* A placed resource names a base buffer and an offset inside it. A
         * resource with no backing (reserved/tiled) requires separate DDI. */
        const D3D12DDIARG_HRESOURCE_PLACEMENT *placement = &args->ReuseBufferGPUVA.BaseAddress.UMD;
        const struct osvgpu_d3d12_resource *base =
            osvgpu_d3d12_resource_from(device, placement->hResource);
        const UINT64 span = osvgpu_d3d12_align_bytes(layout.bytes,
            OSVGPU_D3D12_RESOURCE_ALIGNMENT);
        if (!base || base->type != D3D12DDI_RT_BUFFER ||
            (heap && heap->backing != base->backing) ||
            placement->Offset % OSVGPU_D3D12_RESOURCE_ALIGNMENT ||
            placement->Offset > base->bytes || span > base->bytes - placement->Offset ||
            (layout.type != D3D12DDI_RT_BUFFER &&
             base->backing->cpu_property != D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE))
            return E_OUTOFMEMORY;
        backing = base->backing;
        layout.offset = base->offset + placement->Offset;
    }
    if (args) {
        InterlockedIncrement(&backing->references);
        layout.backing = backing;
        *resource = layout;
    }
    return S_OK;
}

static void APIENTRY osvgpu_d3d12_destroy_heap_resource(D3D12DDI_HDEVICE handle,
    D3D12DDI_HHEAP heap_handle, D3D12DDI_HRESOURCE resource_handle)
{
    struct osvgpu_d3d12_device *device = osvgpu_d3d12_device_from(handle);
    struct osvgpu_d3d12_resource *resource = osvgpu_d3d12_resource_from(device, resource_handle);
    struct osvgpu_d3d12_heap *heap = heap_handle.pDrvPrivate;
    if (resource) {
        struct osvgpu_d3d12_heap_backing *backing = resource->backing;
        *resource = (struct osvgpu_d3d12_resource){0};
        osvgpu_d3d12_release_backing(backing);
    }
    if (device && heap && heap->backing && heap->backing->device == device) {
        struct osvgpu_d3d12_heap_backing *backing = heap->backing;
        heap->backing = NULL;
        osvgpu_d3d12_release_backing(backing);
    }
}

static HRESULT APIENTRY osvgpu_d3d12_map_heap(D3D12DDI_HDEVICE handle,
    D3D12DDI_HHEAP heap_handle, void **out)
{
    const struct osvgpu_d3d12_device *device = osvgpu_d3d12_device_from(handle);
    const struct osvgpu_d3d12_heap *heap = heap_handle.pDrvPrivate;
    if (!out)
        return E_INVALIDARG;
    *out = NULL;
    if (!device || !heap || !heap->backing || heap->backing->device != device ||
        heap->backing->cpu_property == D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE)
        return E_INVALIDARG;
    /* PAGE_READWRITE and the KMD's cached ExistingSysMem backing provide
     * a write-back CPU alias that stays valid across unmaps. */
    *out = heap->backing->memory;
    return S_OK;
}

static void APIENTRY osvgpu_d3d12_unmap_heap(D3D12DDI_HDEVICE handle, D3D12DDI_HHEAP heap)
{
    (void)handle;
    (void)heap;
}

static void APIENTRY osvgpu_d3d12_check_subresource(D3D12DDI_HDEVICE handle,
    D3D12DDI_HRESOURCE resource_handle, UINT subresource, D3D12DDI_SUBRESOURCE_INFO *info)
{
    const struct osvgpu_d3d12_resource *resource =
        osvgpu_d3d12_resource_from(osvgpu_d3d12_device_from(handle), resource_handle);
    if (!info)
        return;
    *info = (D3D12DDI_SUBRESOURCE_INFO){0};
    if (!subresource && resource) {
        info->RowStride = resource->pitch;
        info->DepthStride = resource->bytes;
    }
}
