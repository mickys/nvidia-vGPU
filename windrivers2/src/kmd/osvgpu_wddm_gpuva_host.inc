/* SPDX-License-Identifier: MIT */
/* The miniport's side of the mapping layer (cards #99 and #100): the host
 * calls behind osvgpu_wddm_gpuva.inc's operations, and the paths that reach
 * them. Each process but the paging one has a record and a host address space
 * of its own; the space is the one its virtual channel is bound to
 * (process->virtual_channel). It uses the adapter, the process, the RPC channel
 * and the handle allocators of wddm.c, which includes it where GPU-MMU is
 * claimed; tests/test_wddm_gpuva_host.c supplies stand-ins for them. */

/* The most resource handle suffixes all spaces may hold together: half of
 * what is left for allocations, which draw from the same allocator. A space
 * that needs more fails. */
#ifndef OSVGPU_WDDM_GPUVA_HANDLE_BUDGET
#define OSVGPU_WDDM_GPUVA_HANDLE_BUDGET 32768u
#endif

/* The mapping layer's host calls (osvgpu_wddm_gpuva.inc). Their context is the
 * process. Handles are resource suffixes, as every allocation's are: 0xc1d3
 * for a memory object, 0xc1d9 for a reservation. All of this runs under
 * escape_mutex. */

/* After a lost reply, or once the device is gone, no message may be written:
 * the host may still be reading the page. */
static BOOLEAN osvgpu_wddm_gpuva_can_call(const osvgpu_wddm_adapter *adapter)
{
    return !adapter->rpc_poisoned && adapter->message_page != NULL;
}

/* Keeps the first host call of the layer that failed, in any space. For
 * STATUS_UNSUCCESSFUL the host's reply is in the message page, and its fifth
 * header word is the host's result. Later calls reuse the page, and the
 * exchange's own traces are overwritten by every RPC. */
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
/* Card #607 trace hooks (wddm.c defines them with OSVGPU_INTERNAL_NVUMD_SUBMIT);
 * no-ops otherwise, and their arguments are not evaluated. */
#ifndef OSVGPU_BUSY_EVENT
#define OSVGPU_BUSY_EVENT(adapter, kind, detail, aux) ((void)0)
#define OSVGPU_TRACE_ORIGIN(adapter, origin) ((void)0)
#define OSVGPU_BUSY_EXPORT_FIRST(adapter) ((void)0)
#endif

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
    osvgpu_wddm_adapter *adapter = ((osvgpu_wddm_process *)context)->adapter;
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

#if OSVGPU_INTERNAL_NVUMD_4G_RESERVATION
/* Cover the entire mapping-ledger region. Every run in it must use this
 * reservation as its DMA object, including unmaps during rollback. */
#define OSVGPU_NVUMD_4G_VA 0x100000000ull
#endif

/* The layer's "reservation". The host takes no fixed reservation that covers
 * VidMm's first mapping at 64 KiB (cards #150 and #182), but it takes a fixed
 * map there through an NV01_MEMORY_VIRTUAL object over a space whose base is
 * 64 KiB. So a space has one such object, made at its first need; it serves as
 * every region's reservation, and only the space's close frees it. Nothing
 * holds the rest of a region against a host-placed allocation: the host gives
 * out only what is mapped or reserved. */
static NTSTATUS osvgpu_wddm_gpuva_reserve(void *context, ULONGLONG address,
    ULONGLONG bytes, ULONG *reservation)
{
    osvgpu_wddm_process *process = context;
    osvgpu_wddm_adapter *adapter = process->adapter;
#if OSVGPU_INTERNAL_NVUMD_4G_RESERVATION
    if (address == OSVGPU_NVUMD_4G_VA && bytes == OSVGPU_GPUVA_REGION_BYTES) {
        *reservation = process->gpuva_4g_reservation;
        return *reservation ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY;
    }
#endif
    UNREFERENCED_PARAMETER(address);
    UNREFERENCED_PARAMETER(bytes);
    if (!osvgpu_wddm_gpuva_can_call(adapter))
        return STATUS_DEVICE_NOT_READY;
    if (process->gpuva_virtual == 0) {
        const ULONG handle = osvgpu_wddm_compute_handle(adapter);
        if (handle == 0)
            return STATUS_INSUFFICIENT_RESOURCES;
        const ULONG sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        const NTSTATUS status = osvgpu_wddm_gpuva_rpc(adapter,
            osvgpu_encode_alloc_memory_virtual(adapter->message_page, PAGE_SIZE,
                0xc1d00001u, 0xc1d10001u, handle,
                process->virtual_channel.vas_handle, sequence),
            OSVGPU_FN_ALLOC_OBJECT, OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
        if (!NT_SUCCESS(status)) {
            osvgpu_wddm_put_compute_handle(adapter, handle);
            return status;
        }
        process->gpuva_virtual = handle;
    }
    *reservation = process->gpuva_virtual;
    return STATUS_SUCCESS;
}

static NTSTATUS osvgpu_wddm_gpuva_register(void *context,
    const ULONGLONG *frames, ULONG count, ULONG *memory)
{
    osvgpu_wddm_adapter *adapter = ((osvgpu_wddm_process *)context)->adapter;
    uint64_t pfns[OSVGPU_GPUVA_UNIT_PAGES];
    ULONG i;

    if (count == 0 || count > OSVGPU_GPUVA_UNIT_PAGES)
        return STATUS_INVALID_PARAMETER;
    if (!osvgpu_wddm_gpuva_can_call(adapter))
        return STATUS_DEVICE_NOT_READY;
    if (adapter->gpuva_handles >= OSVGPU_WDDM_GPUVA_HANDLE_BUDGET)
        return STATUS_INSUFFICIENT_RESOURCES;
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
    ++adapter->gpuva_handles;
    *memory = object.h_memory;
    return STATUS_SUCCESS;
}

static NTSTATUS osvgpu_wddm_gpuva_map(void *context, ULONG reservation,
    ULONG memory, ULONGLONG address, ULONGLONG bytes)
{
    osvgpu_wddm_adapter *adapter = ((osvgpu_wddm_process *)context)->adapter;
    if (!osvgpu_wddm_gpuva_can_call(adapter))
        return STATUS_DEVICE_NOT_READY;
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
    osvgpu_wddm_adapter *adapter = ((osvgpu_wddm_process *)context)->adapter;
    if (!osvgpu_wddm_gpuva_can_call(adapter))
        return STATUS_DEVICE_NOT_READY;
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
    const osvgpu_wddm_process *process = context;
    osvgpu_wddm_adapter *adapter = process->adapter;
    /* The regions share the space's virtual memory object. */
#if OSVGPU_INTERNAL_NVUMD_4G_RESERVATION
    if (handle == process->gpuva_4g_reservation)
        return STATUS_SUCCESS;
#endif
    if (handle == process->gpuva_virtual)
        return STATUS_SUCCESS;
    const NTSTATUS status = osvgpu_wddm_gpuva_free(adapter, handle);
    if (NT_SUCCESS(status)) {
        osvgpu_wddm_release_resource_handle(&adapter->resource_handles,
                                            handle & 0xffffu);
        if (adapter->gpuva_handles != 0)
            --adapter->gpuva_handles;
    }
    return status;
}

static void *osvgpu_wddm_gpuva_allocate(void *context, SIZE_T bytes)
{
    UNREFERENCED_PARAMETER(context);
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, bytes, OSVGPU_WDDM_TAG);
}

/* SubmitCommandVirtual reads a record under graphics_submit_lock. The record
 * no longer links to the region, so once the lock has been taken here no
 * reader can still hold it. */
static void osvgpu_wddm_gpuva_deallocate(void *context, void *memory)
{
    osvgpu_wddm_adapter *adapter = ((osvgpu_wddm_process *)context)->adapter;
    KIRQL old_irql;

    KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
    KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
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

/* A new process whose updates the layer follows. CreateProcess lists every
 * one but the paging process. PASSIVE_LEVEL. */
static void osvgpu_wddm_gpuva_list(osvgpu_wddm_adapter *adapter,
    osvgpu_wddm_process *process)
{
    ExAcquireFastMutex(&adapter->escape_mutex);
    InsertTailList(&adapter->gpuva_processes, &process->gpuva_link);
    process->gpuva_listed = TRUE;
    osvgpu_wddm_escape_unlock(adapter);
}

/* No later update is this process's. Its space stays until the process is
 * released. Holds escape_mutex. */
static void osvgpu_wddm_gpuva_unlist(osvgpu_wddm_process *process)
{
    if (process->gpuva_listed) {
        RemoveEntryList(&process->gpuva_link);
        process->gpuva_listed = FALSE;
    }
}

/* The listed process that an update's hProcess names, or NULL. The handle is
 * compared, never followed. */
static osvgpu_wddm_process *osvgpu_wddm_gpuva_find_process(
    osvgpu_wddm_adapter *adapter, HANDLE handle)
{
    PLIST_ENTRY entry;

    if (handle == NULL)
        return NULL;
    for (entry = adapter->gpuva_processes.Flink;
         entry != &adapter->gpuva_processes; entry = entry->Flink) {
        osvgpu_wddm_process *process =
            CONTAINING_RECORD(entry, osvgpu_wddm_process, gpuva_link);
        if ((HANDLE)process == handle || process->dxgk_process == handle)
            return process;
    }
    return NULL;
}

/* The process's host address space, made on first need: for its first update
 * that maps something, or its first virtual context. It is the first object of
 * the process's virtual channel. The host is asked once; a process it refused
 * stays without a space. `asked`, if the host was, takes the answer. Holds
 * escape_mutex. */
static NTSTATUS osvgpu_wddm_gpuva_open(osvgpu_wddm_adapter *adapter,
    osvgpu_wddm_process *process, BOOLEAN *asked)
{
    osvgpu_wddm_compute_channel *channel = &process->virtual_channel;

    *asked = FALSE;
    if (channel->object_stage != 0)
        return STATUS_SUCCESS;
    if (process->gpuva_refused)
        return STATUS_UNSUCCESSFUL;
    if (!osvgpu_wddm_gpuva_can_call(adapter))
        return STATUS_DEVICE_NOT_READY;
    const ULONG handle = osvgpu_wddm_compute_handle(adapter);
    if (handle == 0)
        return STATUS_INSUFFICIENT_RESOURCES;
    const osvgpu_alloc_vas vas = {
        .h_client = 0xc1d00001u, .h_parent = 0xc1d10001u,
        .h_object = handle, .h_class = OSVGPU_FERMI_VASPACE_A,
        .va_base = OSVGPU_VAS_BASE_64K,
    };
    const ULONG sequence = osvgpu_wddm_next_rpc_sequence(adapter);
    const NTSTATUS status = osvgpu_wddm_gpuva_rpc(adapter,
        osvgpu_encode_alloc_vas(adapter->message_page, PAGE_SIZE, &vas,
                                sequence),
        OSVGPU_FN_ALLOC_OBJECT, OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
    *asked = TRUE;
    if (!NT_SUCCESS(status)) {
        osvgpu_wddm_put_compute_handle(adapter, handle);
        process->gpuva_refused = TRUE;
        return status;
    }
    channel->vas_handle = handle;
    channel->object_stage = 1;
    osvgpu_gpuva_init(&process->gpuva, &osvgpu_wddm_gpuva_ops, process);
    InsertTailList(&adapter->gpuva_records, &process->gpuva_record_link);
    ++adapter->gpuva_spaces;
#if OSVGPU_INTERNAL_NVUMD_4G_RESERVATION
    /* Reserve before the host places the channel's first GPFIFO or push
     * buffer. A failed initialization stays failed until process teardown. */
    const ULONG fixed = osvgpu_wddm_compute_handle(adapter);
    if (!fixed)
        return process->gpuva.failure = STATUS_INSUFFICIENT_RESOURCES;
    const osvgpu_alloc_virtmem range = {
        .h_client = vas.h_client, .h_device = vas.h_parent,
        .h_vaspace = handle, .h_memory = fixed, .attr = OSVGPU_VIRT_ATTR,
        .flags = OSVGPU_VIRT_FLAGS | OSVGPU_VIRT_FIXED_ADDRESS,
        .size = OSVGPU_GPUVA_REGION_BYTES,
    };
    const ULONG seq = osvgpu_wddm_next_rpc_sequence(adapter);
    NTSTATUS reserved = osvgpu_wddm_gpuva_rpc(adapter,
        osvgpu_encode_alloc_virtmem_fixed_isolated(adapter->message_page, PAGE_SIZE,
            &range, OSVGPU_NVUMD_4G_VA, seq),
        OSVGPU_FN_ALLOC_VIRTMEM, OSVGPU_VIRTMEM_MESSAGE, seq);
    if (!NT_SUCCESS(reserved)) {
        osvgpu_wddm_put_compute_handle(adapter, fixed);
        return process->gpuva.failure = reserved;
    }
    process->gpuva_4g_reservation = fixed;
    if (*(volatile ULONGLONG *)((PUCHAR)adapter->message_page +
            OSVGPU_RPC_HEADER_BYTES + 0x40) != OSVGPU_NVUMD_4G_VA)
        return process->gpuva.failure = STATUS_DEVICE_PROTOCOL_ERROR;
#endif
    return STATUS_SUCCESS;
}

/* What a leaf update leaves to be recorded. escape_mutex raises the IRQL to
 * APC_LEVEL, where the registry traces are dropped, so the values are taken
 * under the mutex and written after it. */
typedef struct osvgpu_wddm_gpuva_trace {
    BOOLEAN space;   /* an address space was asked for */
    BOOLEAN applied; /* the update reached a record */
    BOOLEAN detail;  /* the first mapping, or the first failure */
    ULONG space_status, spaces, status;
    ULONG refused_function, refused_result;
    ULONGLONG maps, unmaps;
    ULONGLONG address, start, entries, flags, page;
} osvgpu_wddm_gpuva_trace;

#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
static void osvgpu_wddm_nvumd_mapping_change(osvgpu_wddm_process *process,
    BOOLEAN changing)
{
    KIRQL irql;
    KeAcquireSpinLock(&process->adapter->graphics_submit_lock, &irql);
    process->nvumd_mapping_changing = changing;
    KeReleaseSpinLock(&process->adapter->graphics_submit_lock, irql);
}
#endif

static void osvgpu_wddm_gpuva_leaf_locked(osvgpu_wddm_adapter *adapter,
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update,
    osvgpu_wddm_gpuva_trace *trace)
{
    /* With the channel lost, SubmitCommandVirtual refuses every space. */
    if (!osvgpu_wddm_gpuva_can_call(adapter))
        return;
    osvgpu_wddm_process *process =
        osvgpu_wddm_gpuva_find_process(adapter, update->hProcess);
    if (process == NULL)
        return;
    osvgpu_gpuva_space *space = &process->gpuva;
    if (space->ops == NULL) {
        if (!osvgpu_wddm_gpuva_has_valid(update))
            return;
        BOOLEAN asked;
        const NTSTATUS opened =
            osvgpu_wddm_gpuva_open(adapter, process, &asked);
        trace->space = asked;
        trace->space_status = (ULONG)opened;
        trace->spaces = adapter->gpuva_spaces;
        if (!NT_SUCCESS(opened))
            return;
    }
    if (!NT_SUCCESS(space->failure))
        return;
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
    /* Replacing a valid PTE can unmap and rebuild a whole host run. */
    osvgpu_wddm_nvumd_mapping_change(process, TRUE);
#endif
    const BOOLEAN first_map = adapter->gpuva_maps == 0;
    const ULONGLONG maps = space->maps, unmaps = space->unmaps;
    NTSTATUS status;
    if (update->Flags.Use64KBPages) {
        /* The caps claim 4 KiB pages only. */
        status = space->failure = STATUS_NOT_SUPPORTED;
    } else {
        OSVGPU_TRACE_ORIGIN(adapter, OsBusyOriginLeaf);
        status = osvgpu_gpuva_update(space, update->FirstPteVirtualAddress,
            update->pPageTableEntries, update->NumPageTableEntries,
            update->Flags.Repeat != 0);
        OSVGPU_TRACE_ORIGIN(adapter, OsBusyOriginNone);
    }
    const BOOLEAN first_failure =
        !NT_SUCCESS(status) && NT_SUCCESS(adapter->gpuva_failure);
    if (first_failure)
        adapter->gpuva_failure = status;
    adapter->gpuva_maps += space->maps - maps;
    adapter->gpuva_unmaps += space->unmaps - unmaps;
    if (!NT_SUCCESS(status)) {
        /* The host no longer follows VidMm, which may give the pages behind a
         * mapping to someone else: drop all the space holds. It stays failed,
         * and nothing is submitted on it. */
        const ULONGLONG before = space->unmaps;
        OSVGPU_BUSY_EVENT(adapter, OsBusySpaceFailed, (ULONG)status,
                          process->virtual_channel.vas_handle);
        OSVGPU_TRACE_ORIGIN(adapter, OsBusyOriginFailure);
        (void)osvgpu_gpuva_destroy(space);
        OSVGPU_TRACE_ORIGIN(adapter, OsBusyOriginNone);
        adapter->gpuva_unmaps += space->unmaps - before;
    }
    trace->applied = TRUE;
    trace->maps = adapter->gpuva_maps;
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
    osvgpu_wddm_nvumd_mapping_change(process, FALSE);
#endif
    trace->unmaps = adapter->gpuva_unmaps;
    trace->status = (ULONG)adapter->gpuva_failure;
    if ((first_map && adapter->gpuva_maps != 0) || first_failure) {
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

/* A leaf update that VidMm's table now holds. PASSIVE_LEVEL. */
static void osvgpu_wddm_gpuva_leaf(osvgpu_wddm_adapter *adapter,
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update)
{
    osvgpu_wddm_gpuva_trace trace = {0};

    ExAcquireFastMutex(&adapter->escape_mutex);
    osvgpu_wddm_gpuva_leaf_locked(adapter, update, &trace);
    trace.refused_function = adapter->gpuva_refused_function;
    trace.refused_result = adapter->gpuva_refused_result;
    if (!trace.space && !trace.applied)
        trace.refused_function = 0; /* nothing of this update's to record */
    osvgpu_wddm_escape_unlock(adapter);
    OSVGPU_BUSY_EXPORT_FIRST(adapter);

    if (trace.space) {
        osvgpu_wddm_record_qword(L"GpuVaSpaceStatusTrace", trace.space_status);
        osvgpu_wddm_record_qword(L"GpuVaSpaceCountTrace", trace.spaces);
    }
    /* A new space writes zeros too, until a call has failed: the registry
     * keeps an earlier boot's values. */
    if (trace.space || trace.refused_function) {
        osvgpu_wddm_record_qword(L"GpuVaRefusedFunctionTrace",
                                 trace.refused_function);
        osvgpu_wddm_record_qword(L"GpuVaHostResultTrace",
                                 trace.refused_result);
    }
    if (trace.detail) {
        /* What the first mapping, or the first failing update, was given. */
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

/* Unmaps and releases all a process's space holds, ahead of the space itself.
 * No work of the process may be queued. Holds escape_mutex. */
static NTSTATUS osvgpu_wddm_gpuva_close(osvgpu_wddm_process *process)
{
    if (process->gpuva.ops == NULL)
        return STATUS_SUCCESS;
    OSVGPU_BUSY_EVENT(process->adapter, OsBusySpaceClose,
                      process->virtual_channel.vas_handle, process->gpuva.runs);
    const ULONGLONG before = process->gpuva.unmaps;
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
    osvgpu_wddm_nvumd_mapping_change(process, TRUE);
#endif
    OSVGPU_TRACE_ORIGIN(process->adapter, OsBusyOriginClose);
    NTSTATUS status = osvgpu_gpuva_destroy(&process->gpuva);
    OSVGPU_TRACE_ORIGIN(process->adapter, OsBusyOriginNone);
    process->adapter->gpuva_unmaps += process->gpuva.unmaps - before;
    /* After the maps made through it, and before the space it covers. */
    if (NT_SUCCESS(status) && process->gpuva_virtual != 0) {
        status = osvgpu_wddm_gpuva_free(process->adapter, process->gpuva_virtual);
        if (NT_SUCCESS(status)) {
            osvgpu_wddm_put_compute_handle(process->adapter, process->gpuva_virtual);
            process->gpuva_virtual = 0;
        }
    }
#if OSVGPU_INTERNAL_NVUMD_4G_RESERVATION
    if (NT_SUCCESS(status) && process->gpuva_4g_reservation) {
        status = osvgpu_wddm_gpuva_free(process->adapter, process->gpuva_4g_reservation);
        if (NT_SUCCESS(status)) {
            osvgpu_wddm_put_compute_handle(process->adapter, process->gpuva_4g_reservation);
            process->gpuva_4g_reservation = 0;
        }
    }
#endif
    /* The record is empty either way, and the process may be freed next. A
     * retried teardown comes here again, so the entry is left removable. */
    RemoveEntryList(&process->gpuva_record_link);
    InitializeListHead(&process->gpuva_record_link);
    return status;
}

/* The device is going: forget every record, also that of a process which has
 * had DestroyProcess and which a device still holds. The host channel's
 * teardown, not a call from here, ends what the host holds. */
#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_gpuva_forget)
static void osvgpu_wddm_gpuva_forget(osvgpu_wddm_adapter *adapter)
{
    PLIST_ENTRY entry;

    ExAcquireFastMutex(&adapter->escape_mutex);
    OSVGPU_BUSY_EVENT(adapter, OsBusySpaceForget, adapter->gpuva_spaces, 0);
    for (entry = adapter->gpuva_records.Flink;
         entry != &adapter->gpuva_records; entry = entry->Flink) {
        osvgpu_wddm_process *process =
            CONTAINING_RECORD(entry, osvgpu_wddm_process, gpuva_record_link);
        if (NT_SUCCESS(process->gpuva.failure))
            process->gpuva.failure = STATUS_DEVICE_NOT_READY;
        osvgpu_gpuva_discard(&process->gpuva);
#if OSVGPU_INTERNAL_NVUMD_4G_RESERVATION
        process->gpuva_4g_reservation = 0;
#endif
        process->gpuva_virtual = 0;
    }
    adapter->gpuva_handles = 0;
    osvgpu_wddm_escape_unlock(adapter);
}
#endif
