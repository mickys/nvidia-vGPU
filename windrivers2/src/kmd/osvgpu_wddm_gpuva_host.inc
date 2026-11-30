/* SPDX-License-Identifier: MIT */
/* The miniport's side of the mapping layer (card #99): the host calls behind
 * osvgpu_wddm_gpuva.inc's operations, and the paths that reach them. It uses
 * the adapter, the RPC channel and the handle allocators of wddm.c, which
 * includes it where GPU-MMU is claimed; tests/test_wddm_gpuva_host.c supplies
 * stand-ins for them. */
/* The mapping layer's host calls (osvgpu_wddm_gpuva.inc). Handles are resource
 * suffixes, as every allocation's are: 0xc1d3 for a memory object, 0xc1d9 for
 * a reservation. All of this runs under escape_mutex. */
/* Keeps the first host call of a space that failed. For STATUS_UNSUCCESSFUL
 * the host's reply is in the message page, and its fifth header word is the
 * host's result. Later calls reuse the page, and the exchange's own traces are
 * overwritten by every RPC. */
static void osvgpu_wddm_gpuva_note(osvgpu_wddm_adapter *adapter,
    ULONG function, NTSTATUS status)
{
    if (NT_SUCCESS(status) || adapter->gpuva_refused_function != 0)
        return;
    adapter->gpuva_refused_function = function;
    adapter->gpuva_refused_result = status == STATUS_UNSUCCESSFUL ?
        ((volatile ULONG *)adapter->message_page)[4] : 0;
}

/* The layer's frees go through wddm.c's, which sends them itself. */
static NTSTATUS osvgpu_wddm_gpuva_free(osvgpu_wddm_adapter *adapter,
    ULONG handle)
{
    const NTSTATUS status =
        osvgpu_wddm_free_rm_object(adapter, 0xc1d10001u, handle);
    osvgpu_wddm_gpuva_note(adapter, OSVGPU_FN_FREE, status);
    return status;
}

static NTSTATUS osvgpu_wddm_gpuva_rpc(osvgpu_wddm_adapter *adapter,
    int encoded, ULONG function, ULONG length, ULONG sequence)
{
    if (encoded != OSVGPU_OK)
        return STATUS_DATA_ERROR;
    KeMemoryBarrier();
    const NTSTATUS status =
        osvgpu_wddm_rpc_exchange(adapter, function, length, sequence);
    osvgpu_wddm_gpuva_note(adapter, function, status);
    return status;
}

/* A system-memory entry names a frame. An aperture entry is taken to name a
 * page of the segment, counted from its start; the native check has to confirm
 * that (GpuVaFirstPtePageTrace). A page outside the aperture is refused. */
static NTSTATUS osvgpu_wddm_gpuva_resolve(void *context, UINT segment,
    ULONGLONG page, ULONGLONG *frame)
{
    osvgpu_wddm_adapter *adapter = context;
    KIRQL old_irql;

    if (segment == 0) {
        *frame = page;
        return STATUS_SUCCESS;
    }
    if (segment != OSVGPU_APERTURE_SEGMENT_ID ||
        page >= OSVGPU_APERTURE_PAGE_COUNT)
        return STATUS_NOT_SUPPORTED;
    KeAcquireSpinLock(&adapter->aperture_lock, &old_irql);
    *frame = adapter->aperture_pfns[page];
    KeReleaseSpinLock(&adapter->aperture_lock, old_irql);
    return *frame != 0 ? STATUS_SUCCESS : STATUS_INVALID_ADDRESS;
}

static NTSTATUS osvgpu_wddm_gpuva_reserve(void *context, ULONGLONG address,
    ULONGLONG bytes, ULONG *reservation)
{
    osvgpu_wddm_adapter *adapter = context;
    const ULONG suffix =
        osvgpu_wddm_reserve_resource_handle(&adapter->resource_handles);
    if (suffix == 0)
        return STATUS_INSUFFICIENT_RESOURCES;
    const osvgpu_alloc_virtmem memory = {
        .h_client = 0xc1d00001u, .h_device = 0xc1d10001u,
        .h_vaspace = adapter->gpuva_vas, .h_memory = 0xc1d90000u | suffix,
        .flags = OSVGPU_VIRT_FLAGS | OSVGPU_VIRT_FIXED_ADDRESS,
        .attr = OSVGPU_VIRT_ATTR, .size = bytes,
    };
    const ULONG sequence = osvgpu_wddm_next_rpc_sequence(adapter);
    NTSTATUS status = osvgpu_wddm_gpuva_rpc(adapter,
        osvgpu_encode_alloc_virtmem_fixed_isolated(adapter->message_page,
            PAGE_SIZE, &memory, address, sequence),
        OSVGPU_FN_ALLOC_VIRTMEM, OSVGPU_VIRTMEM_MESSAGE, sequence);
    if (NT_SUCCESS(status) && *(volatile ULONGLONG *)
            ((PUCHAR)adapter->message_page + OSVGPU_RPC_HEADER_BYTES + 0x40) !=
            address) {
        status = STATUS_CONFLICTING_ADDRESSES;
        if (NT_SUCCESS(osvgpu_wddm_gpuva_free(adapter, memory.h_memory)))
            osvgpu_wddm_release_resource_handle(&adapter->resource_handles,
                                                suffix);
        return status;
    }
    if (!NT_SUCCESS(status)) {
        /* Reused only when the host said no; after silence it may hold it. */
        if (status == STATUS_UNSUCCESSFUL)
            osvgpu_wddm_release_resource_handle(&adapter->resource_handles,
                                                suffix);
        return status;
    }
    *reservation = memory.h_memory;
    return STATUS_SUCCESS;
}

static NTSTATUS osvgpu_wddm_gpuva_register(void *context,
    const ULONGLONG *frames, ULONG count, ULONG *memory)
{
    osvgpu_wddm_adapter *adapter = context;
    uint64_t pfns[OSVGPU_GPUVA_UNIT_PAGES];
    ULONG i;

    if (count == 0 || count > OSVGPU_GPUVA_UNIT_PAGES)
        return STATUS_INVALID_PARAMETER;
    const ULONG suffix =
        osvgpu_wddm_reserve_resource_handle(&adapter->resource_handles);
    if (suffix == 0)
        return STATUS_INSUFFICIENT_RESOURCES;
    for (i = 0; i < count; ++i)
        pfns[i] = frames[i];
    const osvgpu_alloc_memory object = {
        .h_client = 0xc1d00001u, .h_device = 0xc1d10001u,
        .h_memory = 0xc1d30000u | suffix, .h_class = OSVGPU_NV01_MEMORY_SYSTEM,
        .length = (ULONGLONG)count * OSVGPU_PAGE_BYTES,
        .page_count = count, .page_pfn = pfns[0],
    };
    const ULONG sequence = osvgpu_wddm_next_rpc_sequence(adapter);
    const NTSTATUS status = osvgpu_wddm_gpuva_rpc(adapter,
        osvgpu_encode_alloc_memory_pages(adapter->message_page, PAGE_SIZE,
            &object, pfns, count, sequence),
        OSVGPU_FN_ALLOC_MEMORY, OSVGPU_ALLOC_MEMORY_MESSAGE, sequence);
    if (!NT_SUCCESS(status)) {
        if (status == STATUS_UNSUCCESSFUL)
            osvgpu_wddm_release_resource_handle(&adapter->resource_handles,
                                                suffix);
        return status;
    }
    *memory = object.h_memory;
    return STATUS_SUCCESS;
}

static NTSTATUS osvgpu_wddm_gpuva_map(void *context, ULONG reservation,
    ULONG memory, ULONGLONG address, ULONGLONG bytes)
{
    osvgpu_wddm_adapter *adapter = context;
    const osvgpu_map_dma map = {
        .h_client = 0xc1d00001u, .h_device = 0xc1d10001u,
        .h_dma = reservation, .h_memory = memory,
        .length = bytes, .flags = OSVGPU_MAP_DMA_FLAGS, .dma_offset = address,
    };
    const ULONG sequence = osvgpu_wddm_next_rpc_sequence(adapter);
    NTSTATUS status = osvgpu_wddm_gpuva_rpc(adapter,
        osvgpu_encode_map_dma_range(adapter->message_page, PAGE_SIZE, &map,
                                    sequence),
        OSVGPU_FN_MAP_MEMORY_DMA, OSVGPU_MAP_DMA_MESSAGE, sequence);
    if (NT_SUCCESS(status) && *(volatile ULONGLONG *)
            ((PUCHAR)adapter->message_page + OSVGPU_RPC_HEADER_BYTES + 0x28) !=
            address)
        status = STATUS_DEVICE_PROTOCOL_ERROR;
    return status;
}

static NTSTATUS osvgpu_wddm_gpuva_unmap(void *context, ULONG reservation,
    ULONG memory, ULONGLONG address)
{
    osvgpu_wddm_adapter *adapter = context;
    const struct osvgpu_unmap_dma unmap = {
        .h_client = 0xc1d00001u, .h_device = 0xc1d10001u,
        .h_dma = reservation, .h_memory = memory, .dma_offset = address,
    };
    const ULONG sequence = osvgpu_wddm_next_rpc_sequence(adapter);
    return osvgpu_wddm_gpuva_rpc(adapter,
        osvgpu_encode_unmap_dma(adapter->message_page, PAGE_SIZE, &unmap,
                                sequence),
        OSVGPU_FN_UNMAP_MEMORY_DMA, OSVGPU_UNMAP_DMA_MESSAGE, sequence);
}

static NTSTATUS osvgpu_wddm_gpuva_release(void *context, ULONG handle)
{
    osvgpu_wddm_adapter *adapter = context;
    const NTSTATUS status = osvgpu_wddm_gpuva_free(adapter, handle);
    if (NT_SUCCESS(status))
        osvgpu_wddm_release_resource_handle(&adapter->resource_handles,
                                            handle & 0xffffu);
    return status;
}

static void *osvgpu_wddm_gpuva_allocate(void *context, SIZE_T bytes)
{
    UNREFERENCED_PARAMETER(context);
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, bytes, OSVGPU_WDDM_TAG);
}

static void osvgpu_wddm_gpuva_deallocate(void *context, void *memory)
{
    UNREFERENCED_PARAMETER(context);
    ExFreePoolWithTag(memory, OSVGPU_WDDM_TAG);
}

static const osvgpu_gpuva_ops osvgpu_wddm_gpuva_ops = {
    .resolve = osvgpu_wddm_gpuva_resolve,
    .reserve = osvgpu_wddm_gpuva_reserve,
    .register_pages = osvgpu_wddm_gpuva_register,
    .map = osvgpu_wddm_gpuva_map,
    .unmap = osvgpu_wddm_gpuva_unmap,
    .release = osvgpu_wddm_gpuva_release,
    .allocate = osvgpu_wddm_gpuva_allocate,
    .deallocate = osvgpu_wddm_gpuva_deallocate,
};

static BOOLEAN osvgpu_wddm_gpuva_has_valid(
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update)
{
    UINT i;
    for (i = 0; i < update->NumPageTableEntries; ++i)
        if (update->pPageTableEntries[update->Flags.Repeat ? 0 : i].Valid)
            return TRUE;
    return FALSE;
}

/* The paging process, whose updates the layer leaves alone. */
static void osvgpu_wddm_gpuva_system(osvgpu_wddm_adapter *adapter,
    const osvgpu_wddm_process *process)
{
    ExAcquireFastMutex(&adapter->escape_mutex);
    adapter->gpuva_system[0] = (HANDLE)process;
    adapter->gpuva_system[1] = process->dxgk_process;
    ExReleaseFastMutex(&adapter->escape_mutex);
}

/* What a leaf update leaves to be recorded. escape_mutex raises the IRQL to
 * APC_LEVEL, where the registry traces are dropped, so the values are taken
 * under the mutex and written after it. */
typedef struct osvgpu_wddm_gpuva_trace {
    BOOLEAN space;   /* the address space was asked for */
    BOOLEAN applied; /* the update reached the layer */
    BOOLEAN detail;  /* the first mapping, or a failure */
    ULONG space_status, status;
    ULONG refused_function, refused_result;
    ULONGLONG maps, unmaps;
    ULONGLONG address, start, entries, flags, page;
} osvgpu_wddm_gpuva_trace;

static void osvgpu_wddm_gpuva_leaf_locked(osvgpu_wddm_adapter *adapter,
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update,
    osvgpu_wddm_gpuva_trace *trace)
{
    if (adapter->rpc_poisoned || adapter->message_page == NULL ||
        update->hProcess == NULL ||
        update->hProcess == adapter->gpuva_system[0] ||
        update->hProcess == adapter->gpuva_system[1])
        return;
    if (adapter->gpuva_owner == NULL) {
        if (!osvgpu_wddm_gpuva_has_valid(update))
            return;
        const ULONG handle = osvgpu_wddm_compute_handle(adapter);
        if (handle == 0)
            return;
        adapter->gpuva_refused_function = 0;
        adapter->gpuva_refused_result = 0;
        const osvgpu_alloc_vas vas = {
            .h_client = 0xc1d00001u, .h_parent = 0xc1d10001u,
            .h_object = handle, .h_class = OSVGPU_FERMI_VASPACE_A,
        };
        const ULONG sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        const NTSTATUS status = osvgpu_wddm_gpuva_rpc(adapter,
            osvgpu_encode_alloc_vas(adapter->message_page, PAGE_SIZE, &vas,
                                    sequence),
            OSVGPU_FN_ALLOC_OBJECT, OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
        trace->space = TRUE;
        trace->space_status = (ULONG)status;
        if (!NT_SUCCESS(status)) {
            trace->refused_function = adapter->gpuva_refused_function;
            trace->refused_result = adapter->gpuva_refused_result;
            return;
        }
        adapter->gpuva_vas = handle;
        adapter->gpuva_owner = update->hProcess;
        osvgpu_gpuva_init(&adapter->gpuva, &osvgpu_wddm_gpuva_ops, adapter);
    }
    if (update->hProcess != adapter->gpuva_owner ||
        !NT_SUCCESS(adapter->gpuva.failure))
        return;
    const BOOLEAN first = adapter->gpuva.maps == 0;
    const NTSTATUS status = osvgpu_gpuva_update(&adapter->gpuva,
        update->FirstPteVirtualAddress, update->pPageTableEntries,
        update->NumPageTableEntries, update->Flags.Repeat != 0);
    trace->applied = TRUE;
    trace->maps = adapter->gpuva.maps;
    trace->unmaps = adapter->gpuva.unmaps;
    trace->status = (ULONG)adapter->gpuva.failure;
    if (!NT_SUCCESS(status)) {
        trace->refused_function = adapter->gpuva_refused_function;
        trace->refused_result = adapter->gpuva_refused_result;
    }
    if ((first && adapter->gpuva.maps != 0) || !NT_SUCCESS(status)) {
        trace->detail = TRUE;
        trace->address = update->FirstPteVirtualAddress;
        trace->start = update->StartIndex;
        trace->entries = update->NumPageTableEntries;
        if (update->NumPageTableEntries != 0) {
            trace->flags = update->pPageTableEntries[0].Flags;
            trace->page = update->pPageTableEntries[0].PageAddress;
        }
    }
}

/* A leaf update that VidMm's table now holds. The layer follows one process:
 * the first, apart from the paging process, whose update maps something.
 * PASSIVE_LEVEL. */
static void osvgpu_wddm_gpuva_leaf(osvgpu_wddm_adapter *adapter,
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update)
{
    osvgpu_wddm_gpuva_trace trace = {0};

    ExAcquireFastMutex(&adapter->escape_mutex);
    osvgpu_wddm_gpuva_leaf_locked(adapter, update, &trace);
    ExReleaseFastMutex(&adapter->escape_mutex);

    if (trace.space)
        osvgpu_wddm_record_qword(L"GpuVaSpaceStatusTrace", trace.space_status);
    /* A new space writes zeros too: the registry keeps an earlier boot's. */
    if (trace.space || trace.refused_function) {
        osvgpu_wddm_record_qword(L"GpuVaRefusedFunctionTrace",
                                 trace.refused_function);
        osvgpu_wddm_record_qword(L"GpuVaHostResultTrace",
                                 trace.refused_result);
    }
    if (trace.detail) {
        /* What the first mapping, or the failing update, was given. */
        osvgpu_wddm_record_qword(L"GpuVaAddressTrace", trace.address);
        osvgpu_wddm_record_qword(L"GpuVaStartIndexTrace", trace.start);
        osvgpu_wddm_record_qword(L"GpuVaEntriesTrace", trace.entries);
        osvgpu_wddm_record_qword(L"GpuVaFirstPteFlagsTrace", trace.flags);
        osvgpu_wddm_record_qword(L"GpuVaFirstPtePageTrace", trace.page);
    }
    if (trace.applied) {
        osvgpu_wddm_record_qword(L"GpuVaMapCountTrace", trace.maps);
        osvgpu_wddm_record_qword(L"GpuVaUnmapCountTrace", trace.unmaps);
        osvgpu_wddm_record_qword(L"GpuVaStatusTrace", trace.status);
    }
}

/* The followed process is going: unmap what it had and free its space. */
static void osvgpu_wddm_gpuva_process_gone(osvgpu_wddm_adapter *adapter,
    const osvgpu_wddm_process *process)
{
    BOOLEAN gone = FALSE;
    NTSTATUS status = STATUS_SUCCESS;
    ULONG refused_function = 0, refused_result = 0;

    ExAcquireFastMutex(&adapter->escape_mutex);
    if (adapter->gpuva_owner != NULL &&
        (adapter->gpuva_owner == (HANDLE)process ||
         adapter->gpuva_owner == process->dxgk_process)) {
        gone = TRUE;
        status = osvgpu_gpuva_destroy(&adapter->gpuva);
        if (NT_SUCCESS(status))
            status = osvgpu_wddm_gpuva_free(adapter, adapter->gpuva_vas);
        refused_function = adapter->gpuva_refused_function;
        refused_result = adapter->gpuva_refused_result;
        adapter->gpuva_vas = 0;
        adapter->gpuva_owner = NULL;
    }
    ExReleaseFastMutex(&adapter->escape_mutex);
    if (gone) {
        osvgpu_wddm_record_qword(L"GpuVaDestroyStatusTrace", (ULONG)status);
        osvgpu_wddm_record_qword(L"GpuVaRefusedFunctionTrace",
                                 refused_function);
        osvgpu_wddm_record_qword(L"GpuVaHostResultTrace", refused_result);
    }
}

/* The device is going: forget the record. The host channel's teardown, not a
 * call from here, ends what it holds. */
static void osvgpu_wddm_gpuva_forget(osvgpu_wddm_adapter *adapter)
{
    if (adapter->gpuva.ops != NULL)
        osvgpu_gpuva_discard(&adapter->gpuva);
    adapter->gpuva_owner = NULL;
    adapter->gpuva_vas = 0;
}
