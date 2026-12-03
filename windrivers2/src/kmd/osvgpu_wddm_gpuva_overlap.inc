/* SPDX-License-Identifier: MIT */
/* Card #175: how the host treats overlaps in a process's address space, asked
 * before any virtual channel is built there. Test-only, behind
 * OSVGPU_INTERNAL_GPUVA_OVERLAP_PROBE (needs OSVGPU_INTERNAL_GPUMMU).
 *
 * The mapping layer maps VidMm's pages through the space's NV01_MEMORY_VIRTUAL
 * object and reserves nothing else (osvgpu_wddm_gpuva_reserve). Whether the
 * host keeps its own placements off those pages, and keeps fixed requests off
 * mapped or placed pages, is assumed, not shown. Each question below has a
 * control in the same space and boot, at a neighbouring address, so that a
 * refusal can be told apart from a refusal of the address itself (card #182
 * measured that the host refuses every fixed reservation below 1 MiB, mapped
 * or not, with the same 0x1a an overlap would get).
 *
 * The probe runs only in a space where VidMm has mapped the two pages the
 * guest test asks for (test_wddm_virtual_native --context-only):
 *   OSVGPU_OVERLAP_VIDMM_VA  a page at 0x700080000, and nothing in the 256 KiB
 *                            below it;
 *   OSVGPU_OVERLAP_BAIT_VA   a page at 0x100000000, where the host placed its
 *                            first page in every per-process space so far
 *                            (trials 1751 and 1754).
 * Anywhere else it asks the host nothing and the context is refused.
 *
 * In that order it asks:
 *   1 control    a fixed 256 KiB reservation at 0x700040000 (free; 256 KiB
 *                aligned starts are the ones the host takes, card #150);
 *   2 reserve    the same at 0x700080000, over VidMm's page;
 *   3 placement  a host-placed page: where does the host put it, with VidMm's
 *                page sitting where it put the first one before? Only if it is
 *                clear of VidMm's pages does the probe map its own page there;
 *   4 fixed      a map of that page through the space's virtual memory object
 *     control    at a free neighbour of the placed page (placed + 256 KiB, or
 *                the next 256 KiB step VidMm has not mapped);
 *   5 fixed      the same map at the placed page's own address.
 *
 * Nothing is submitted and no channel exists yet in the space. Reservations
 * have no page table entries. Every map the probe makes names its own page,
 * and it never maps over a page VidMm has mapped. Everything made is freed
 * again; the probe's page is kept only if the host may still map it (a free of
 * its alias or backing, or an unmap of one of its maps, was refused).
 *
 * An accepted overlap is recorded, but the probe cannot show that VidMm's own
 * host mapping survived it: it cannot read host page tables and submits no
 * work. It then sets OSVGPU_OVERLAP_VIDMM_UNVERIFIED instead.
 *
 * The context is refused unless both controls are taken, both overlaps are
 * refused, the placement is clear of VidMm's pages and every free is taken.
 * Under escape_mutex. */

enum {
    OSVGPU_OVERLAP_VIDMM = 0x1,     /* VidMm maps the reservation target and
                                       not the control's range */
    OSVGPU_OVERLAP_BAIT = 0x2,      /* VidMm maps OSVGPU_OVERLAP_BAIT_VA */
    OSVGPU_OVERLAP_CONTROL = 0x4,   /* 1: the control reservation was asked */
    OSVGPU_OVERLAP_RESERVE = 0x8,   /* 2: the reservation over VidMm's page */
    OSVGPU_OVERLAP_PLACED = 0x10,   /* 3: the host placed a page */
    OSVGPU_OVERLAP_PLACED_MAP = 0x20, /* the probe's page is mapped there */
    OSVGPU_OVERLAP_FIXED_CONTROL = 0x40, /* 4: the fixed map control was asked */
    OSVGPU_OVERLAP_FIXED = 0x80,    /* 5: the fixed map over the placed page */
    OSVGPU_OVERLAP_CLEAN = 0x100,   /* every free and unmap was taken */
};

enum {
    OSVGPU_OVERLAP_CLEAR = 1,       /* controls taken, overlaps refused,
                                       placement clear, all freed */
    OSVGPU_OVERLAP_ACCEPTED = 2,    /* the host took an overlap */
    OSVGPU_OVERLAP_UNKNOWN = 3,     /* not settled */
};

enum {
    OSVGPU_OVERLAP_PLACEMENT_CLEAR = 1, /* off every page VidMm maps */
    OSVGPU_OVERLAP_PLACEMENT_ON_VIDMM = 2,
};

/* What an accepted overlap touched (GpuVaOverlapVidMmTrace). */
enum {
    OSVGPU_OVERLAP_VIDMM_RESERVED = 0x1, /* a reservation over VidMm's page */
    OSVGPU_OVERLAP_VIDMM_PLACED = 0x2,   /* a host placement on it */
    OSVGPU_OVERLAP_VIDMM_UNVERIFIED = 0x100, /* its host mapping not checked */
};

#define OSVGPU_OVERLAP_BYTES 0x40000ull
#define OSVGPU_OVERLAP_CONTROL_VA 0x700040000ull
#define OSVGPU_OVERLAP_VIDMM_VA 0x700080000ull
#define OSVGPU_OVERLAP_BAIT_VA 0x100000000ull
/* Neighbours of the placed page tried for the fixed map control. */
#define OSVGPU_OVERLAP_NEIGHBOURS 4u

typedef struct osvgpu_wddm_overlap_map {
    ULONGLONG va, returned_va;
    ULONG status, result, unmap;
} osvgpu_wddm_overlap_map;

typedef struct osvgpu_wddm_overlap_report {
    ULONG done, verdict, vidmm;
    ULONGLONG mapped_page, bait_va;
    ULONGLONG control_va, reserve_va;
    ULONG control_status, control_result, control_free;
    ULONG reserve_status, reserve_result, reserve_free;
    ULONGLONG placed_va;
    ULONG placed_status, placed_result, placement, placed_map_status;
    osvgpu_wddm_overlap_map fixed_control, fixed;
    ULONG alias_free, backing_free, page_kept;
    ULONGLONG gpfifo_va, push_va;
    ULONG channel_mapped; /* 1: VidMm maps the GPFIFO page, 2: the push page */
} osvgpu_wddm_overlap_report;

static NTSTATUS osvgpu_wddm_overlap_rpc(osvgpu_wddm_adapter *adapter,
    int encoded, ULONG function, ULONG length, ULONG sequence, ULONG *result)
{
    *result = 0;
    if (encoded != OSVGPU_OK)
        return STATUS_DATA_ERROR;
    KeMemoryBarrier();
    const NTSTATUS status =
        osvgpu_wddm_rpc_exchange(adapter, function, length, sequence);
    if (status == STATUS_UNSUCCESSFUL)
        *result = ((volatile ULONG *)adapter->message_page)[4];
    return status;
}

/* Whether VidMm has any page of [address, address + bytes) mapped. */
static BOOLEAN osvgpu_wddm_overlap_any_mapped(const osvgpu_gpuva_space *space,
    ULONGLONG address, ULONGLONG bytes)
{
    ULONGLONG at;
    for (at = address & ~(ULONGLONG)(OSVGPU_GPUVA_PAGE_BYTES - 1u);
         at < address + bytes; at += OSVGPU_GPUVA_PAGE_BYTES)
        if (osvgpu_gpuva_is_mapped(space, at, OSVGPU_GPUVA_PAGE_BYTES))
            return TRUE;
    return FALSE;
}

/* The lowest page VidMm has mapped in [floor, floor + bytes), or 0. */
static ULONGLONG osvgpu_wddm_overlap_first(const osvgpu_gpuva_space *space,
    ULONGLONG floor, ULONGLONG bytes)
{
    ULONGLONG at;
    for (at = floor; at < floor + bytes; at += OSVGPU_GPUVA_PAGE_BYTES)
        if (osvgpu_gpuva_is_mapped(space, at, OSVGPU_GPUVA_PAGE_BYTES))
            return at;
    return 0;
}

/* A fixed reservation of OSVGPU_OVERLAP_BYTES at `address`, freed again at
 * once if the host takes it. */
static NTSTATUS osvgpu_wddm_overlap_reserve(osvgpu_wddm_adapter *adapter,
    ULONG vas, ULONGLONG address, ULONG *result, ULONG *free_status)
{
    *result = 0;
    if (!osvgpu_wddm_gpuva_can_call(adapter))
        return STATUS_DEVICE_NOT_READY;
    const ULONG handle = osvgpu_wddm_compute_handle(adapter);
    if (handle == 0)
        return STATUS_INSUFFICIENT_RESOURCES;
    const osvgpu_alloc_virtmem memory = {
        .h_client = 0xc1d00001u, .h_device = 0xc1d10001u, .h_vaspace = vas,
        .h_memory = handle, .flags = OSVGPU_VIRT_FLAGS | OSVGPU_VIRT_FIXED_ADDRESS,
        .attr = OSVGPU_VIRT_ATTR, .size = OSVGPU_OVERLAP_BYTES,
    };
    const ULONG sequence = osvgpu_wddm_next_rpc_sequence(adapter);
    const NTSTATUS status = osvgpu_wddm_overlap_rpc(adapter,
        osvgpu_encode_alloc_virtmem_fixed_isolated(adapter->message_page,
            PAGE_SIZE, &memory, address, sequence),
        OSVGPU_FN_ALLOC_VIRTMEM, OSVGPU_VIRTMEM_MESSAGE, sequence, result);
    if (NT_SUCCESS(status))
        *free_status = (ULONG)osvgpu_wddm_free_rm_object(adapter, 0xc1d10001u,
                                                         handle);
    return status;
}

/* A map of `backing` through the space's virtual memory object at
 * `out->va`. One the host takes is unmapped again at the address it gave.
 * Returns whether the host may still map the page there. */
static BOOLEAN osvgpu_wddm_overlap_fixed_map(osvgpu_wddm_adapter *adapter,
    ULONG dma, ULONG backing, osvgpu_wddm_overlap_map *out)
{
    if (!osvgpu_wddm_gpuva_can_call(adapter)) {
        out->status = (ULONG)STATUS_DEVICE_NOT_READY;
        return FALSE;
    }
    const osvgpu_map_dma map = {
        .h_client = 0xc1d00001u, .h_device = 0xc1d10001u,
        .h_dma = dma, .h_memory = backing,
        .length = PAGE_SIZE, .flags = OSVGPU_MAP_DMA_FLAGS,
        .dma_offset = out->va,
    };
    const ULONG sequence = osvgpu_wddm_next_rpc_sequence(adapter);
    const NTSTATUS status = osvgpu_wddm_overlap_rpc(adapter,
        osvgpu_encode_map_dma_range(adapter->message_page, PAGE_SIZE, &map,
                                    sequence),
        OSVGPU_FN_MAP_MEMORY_DMA, OSVGPU_MAP_DMA_MESSAGE, sequence,
        &out->result);
    out->status = (ULONG)status;
    if (!NT_SUCCESS(status))
        return FALSE;
    out->returned_va = *(volatile ULONGLONG *)
        ((PUCHAR)adapter->message_page + OSVGPU_RPC_HEADER_BYTES + 0x28);
    const struct osvgpu_unmap_dma unmap = {
        .h_client = 0xc1d00001u, .h_device = 0xc1d10001u,
        .h_dma = dma, .h_memory = backing, .dma_offset = out->returned_va,
    };
    ULONG ignored;
    const ULONG unmap_sequence = osvgpu_wddm_next_rpc_sequence(adapter);
    out->unmap = osvgpu_wddm_gpuva_can_call(adapter) ?
        (ULONG)osvgpu_wddm_overlap_rpc(adapter,
            osvgpu_encode_unmap_dma(adapter->message_page, PAGE_SIZE, &unmap,
                                    unmap_sequence),
            OSVGPU_FN_UNMAP_MEMORY_DMA, OSVGPU_UNMAP_DMA_MESSAGE,
            unmap_sequence, &ignored) : (ULONG)STATUS_DEVICE_NOT_READY;
    return !NT_SUCCESS((NTSTATUS)out->unmap);
}

/* Questions 3 to 5. Returns whether the probe's page must be kept. */
static BOOLEAN osvgpu_wddm_overlap_placed(osvgpu_wddm_process *process,
    osvgpu_wddm_overlap_report *report, BOOLEAN *clean)
{
    osvgpu_wddm_adapter *adapter = process->adapter;
    const ULONG vas = process->virtual_channel.vas_handle;
    PVOID page = NULL;
    BOOLEAN keep = FALSE;
    ULONG i;

    if (!osvgpu_wddm_gpuva_can_call(adapter)) {
        report->placed_status = (ULONG)STATUS_DEVICE_NOT_READY;
        return FALSE;
    }
    const ULONG backing = osvgpu_wddm_compute_handle(adapter);
    const ULONG alias = osvgpu_wddm_compute_handle(adapter);
    if (backing == 0 || alias == 0) {
        report->placed_status = (ULONG)STATUS_INSUFFICIENT_RESOURCES;
        return FALSE;
    }
    NTSTATUS status = osvgpu_wddm_alloc_system_page(adapter, &page, backing,
        osvgpu_wddm_next_rpc_sequence(adapter));
    if (!NT_SUCCESS(status)) {
        /* The host made no object over the page. */
        report->placed_status = (ULONG)status;
        if (page != NULL)
            MmFreeContiguousMemory(page);
        return FALSE;
    }

    /* 3: the host's own placement, asked as map_compute_alias asks. */
    const osvgpu_alloc_virtmem memory = {
        .h_client = 0xc1d00001u, .h_device = 0xc1d10001u, .h_vaspace = vas,
        .h_memory = alias, .flags = OSVGPU_VIRT_FLAGS, .attr = OSVGPU_VIRT_ATTR,
        .size = PAGE_SIZE,
    };
    ULONG sequence = osvgpu_wddm_next_rpc_sequence(adapter);
    status = osvgpu_wddm_gpuva_can_call(adapter) ?
        osvgpu_wddm_overlap_rpc(adapter,
            osvgpu_encode_alloc_virtmem_range_isolated(adapter->message_page,
                PAGE_SIZE, &memory, sequence),
            OSVGPU_FN_ALLOC_VIRTMEM, OSVGPU_VIRTMEM_MESSAGE, sequence,
            &report->placed_result) : STATUS_DEVICE_NOT_READY;
    report->placed_status = (ULONG)status;
    if (NT_SUCCESS(status)) {
        report->done |= OSVGPU_OVERLAP_PLACED;
        report->placed_va = *(volatile ULONGLONG *)((PUCHAR)
            adapter->message_page + OSVGPU_RPC_HEADER_BYTES + 0x40);
        report->placement = osvgpu_wddm_overlap_any_mapped(&process->gpuva,
            report->placed_va, PAGE_SIZE) ?
            OSVGPU_OVERLAP_PLACEMENT_ON_VIDMM : OSVGPU_OVERLAP_PLACEMENT_CLEAR;

        /* The probe's page goes there only if VidMm has none there. */
        if (report->placement == OSVGPU_OVERLAP_PLACEMENT_ON_VIDMM ||
            !osvgpu_ada_compute_windows_exclude(report->placed_va,
                PAGE_SIZE)) {
            report->placed_map_status = (ULONG)STATUS_CONFLICTING_ADDRESSES;
        } else {
            const osvgpu_map_dma map = {
                .h_client = 0xc1d00001u, .h_device = 0xc1d10001u,
                .h_dma = alias, .h_memory = backing, .length = PAGE_SIZE,
                .flags = OSVGPU_MAP_DMA_FLAGS, .dma_offset = report->placed_va,
            };
            ULONG ignored;
            sequence = osvgpu_wddm_next_rpc_sequence(adapter);
            report->placed_map_status = osvgpu_wddm_gpuva_can_call(adapter) ?
                (ULONG)osvgpu_wddm_overlap_rpc(adapter,
                    osvgpu_encode_map_dma_range(adapter->message_page,
                        PAGE_SIZE, &map, sequence),
                    OSVGPU_FN_MAP_MEMORY_DMA, OSVGPU_MAP_DMA_MESSAGE,
                    sequence, &ignored) : (ULONG)STATUS_DEVICE_NOT_READY;
        }

        if (report->placement == OSVGPU_OVERLAP_PLACEMENT_CLEAR &&
            NT_SUCCESS((NTSTATUS)report->placed_map_status)) {
            report->done |= OSVGPU_OVERLAP_PLACED_MAP;
            /* 4: the control, at the first 256 KiB step above the placed
             * page that VidMm does not map. */
            for (i = 1; i <= OSVGPU_OVERLAP_NEIGHBOURS; ++i) {
                const ULONGLONG at =
                    report->placed_va + i * OSVGPU_OVERLAP_BYTES;
                if (!osvgpu_wddm_overlap_any_mapped(&process->gpuva, at,
                        PAGE_SIZE) &&
                    osvgpu_ada_compute_windows_exclude(at, PAGE_SIZE)) {
                    report->fixed_control.va = at;
                    break;
                }
            }
            if (report->fixed_control.va != 0) {
                report->done |= OSVGPU_OVERLAP_FIXED_CONTROL;
                keep |= osvgpu_wddm_overlap_fixed_map(adapter,
                    process->gpuva_virtual, backing, &report->fixed_control);
                if (NT_SUCCESS((NTSTATUS)report->fixed_control.status) &&
                    !NT_SUCCESS((NTSTATUS)report->fixed_control.unmap))
                    *clean = FALSE;
            }
            /* 5: over the placed page. */
            report->fixed.va = report->placed_va;
            report->done |= OSVGPU_OVERLAP_FIXED;
            keep |= osvgpu_wddm_overlap_fixed_map(adapter,
                process->gpuva_virtual, backing, &report->fixed);
            if (NT_SUCCESS((NTSTATUS)report->fixed.status) &&
                !NT_SUCCESS((NTSTATUS)report->fixed.unmap))
                *clean = FALSE;
        }
        /* The alias takes its own mapping with it. */
        report->alias_free = (ULONG)osvgpu_wddm_free_rm_object(adapter,
            0xc1d10001u, alias);
        if (!NT_SUCCESS((NTSTATUS)report->alias_free)) {
            *clean = FALSE;
            keep = TRUE;
        }
    }
    report->backing_free = (ULONG)osvgpu_wddm_free_rm_object(adapter,
        0xc1d10001u, backing);
    if (!NT_SUCCESS((NTSTATUS)report->backing_free)) {
        *clean = FALSE;
        keep = TRUE;
    }
    /* Only a refusal that leaves the host able to reach the page keeps it. A
     * refused free of a reservation does not: a reservation maps nothing. */
    if (!keep)
        MmFreeContiguousMemory(page);
    return keep;
}

/* Returns whether the space may get a channel. */
static BOOLEAN osvgpu_wddm_overlap_probe(osvgpu_wddm_process *process,
    osvgpu_wddm_overlap_report *report)
{
    osvgpu_wddm_adapter *adapter = process->adapter;
    const ULONG vas = process->virtual_channel.vas_handle;
    BOOLEAN clean = TRUE;

    RtlZeroMemory(report, sizeof(*report));
    report->verdict = OSVGPU_OVERLAP_UNKNOWN;
    if (vas == 0 || process->gpuva_virtual == 0 ||
        !osvgpu_wddm_gpuva_can_call(adapter))
        return FALSE;

    report->mapped_page = osvgpu_wddm_overlap_first(&process->gpuva,
        OSVGPU_OVERLAP_VIDMM_VA, OSVGPU_OVERLAP_BYTES);
    if (report->mapped_page != 0 &&
        !osvgpu_wddm_overlap_any_mapped(&process->gpuva,
            OSVGPU_OVERLAP_CONTROL_VA, OSVGPU_OVERLAP_BYTES))
        report->done |= OSVGPU_OVERLAP_VIDMM;
    if (osvgpu_gpuva_is_mapped(&process->gpuva, OSVGPU_OVERLAP_BAIT_VA,
            OSVGPU_GPUVA_PAGE_BYTES)) {
        report->bait_va = OSVGPU_OVERLAP_BAIT_VA;
        report->done |= OSVGPU_OVERLAP_BAIT;
    }
    /* Not the test's space: ask nothing. */
    if ((report->done & (OSVGPU_OVERLAP_VIDMM | OSVGPU_OVERLAP_BAIT)) !=
        (OSVGPU_OVERLAP_VIDMM | OSVGPU_OVERLAP_BAIT))
        return FALSE;

    /* 1 and 2. */
    report->control_va = OSVGPU_OVERLAP_CONTROL_VA;
    report->control_status = (ULONG)osvgpu_wddm_overlap_reserve(adapter, vas,
        OSVGPU_OVERLAP_CONTROL_VA, &report->control_result,
        &report->control_free);
    report->done |= OSVGPU_OVERLAP_CONTROL;
    const BOOLEAN control_taken =
        NT_SUCCESS((NTSTATUS)report->control_status);
    if (control_taken && !NT_SUCCESS((NTSTATUS)report->control_free))
        clean = FALSE;

    report->reserve_va = OSVGPU_OVERLAP_VIDMM_VA;
    report->reserve_status = (ULONG)osvgpu_wddm_overlap_reserve(adapter, vas,
        OSVGPU_OVERLAP_VIDMM_VA, &report->reserve_result,
        &report->reserve_free);
    report->done |= OSVGPU_OVERLAP_RESERVE;
    const BOOLEAN reserve_taken =
        NT_SUCCESS((NTSTATUS)report->reserve_status);
    if (reserve_taken && !NT_SUCCESS((NTSTATUS)report->reserve_free))
        clean = FALSE;

    /* 3 to 5. */
    report->page_kept = osvgpu_wddm_overlap_placed(process, report, &clean);
    if (clean)
        report->done |= OSVGPU_OVERLAP_CLEAN;

    const BOOLEAN fixed_taken = (report->done & OSVGPU_OVERLAP_FIXED) &&
        NT_SUCCESS((NTSTATUS)report->fixed.status);
    const BOOLEAN on_vidmm =
        report->placement == OSVGPU_OVERLAP_PLACEMENT_ON_VIDMM;
    if (reserve_taken)
        report->vidmm |= OSVGPU_OVERLAP_VIDMM_RESERVED;
    if (on_vidmm)
        report->vidmm |= OSVGPU_OVERLAP_VIDMM_PLACED;
    if (report->vidmm != 0)
        report->vidmm |= OSVGPU_OVERLAP_VIDMM_UNVERIFIED;

    if (reserve_taken || fixed_taken || on_vidmm) {
        report->verdict = OSVGPU_OVERLAP_ACCEPTED;
    } else if (control_taken &&
        report->reserve_status == (ULONG)STATUS_UNSUCCESSFUL &&
        report->placement == OSVGPU_OVERLAP_PLACEMENT_CLEAR &&
        (report->done & OSVGPU_OVERLAP_FIXED_CONTROL) &&
        NT_SUCCESS((NTSTATUS)report->fixed_control.status) &&
        report->fixed_control.returned_va == report->fixed_control.va &&
        report->fixed.status == (ULONG)STATUS_UNSUCCESSFUL && clean) {
        report->verdict = OSVGPU_OVERLAP_CLEAR;
    }
    return report->verdict == OSVGPU_OVERLAP_CLEAR;
}

/* After the channel is built: where the host placed its GPFIFO and push pages,
 * and whether VidMm maps either. */
static void osvgpu_wddm_overlap_channel(osvgpu_wddm_process *process,
    osvgpu_wddm_overlap_report *report)
{
    const osvgpu_wddm_compute_channel *state = &process->virtual_channel;
    report->gpfifo_va = state->gpfifo_gpu_va;
    report->push_va = state->push_gpu_va;
    report->channel_mapped =
        (osvgpu_wddm_overlap_any_mapped(&process->gpuva, state->gpfifo_gpu_va,
            PAGE_SIZE) ? 1u : 0u) |
        (osvgpu_wddm_overlap_any_mapped(&process->gpuva, state->push_gpu_va,
            PAGE_SIZE) ? 2u : 0u);
}

/* PASSIVE_LEVEL, after escape_mutex. */
static void osvgpu_wddm_overlap_record(const osvgpu_wddm_overlap_report *r)
{
#define OSVGPU_OVERLAP_TRACE(name, field) \
    { L"GpuVaOverlap" name L"Trace", \
      FIELD_OFFSET(osvgpu_wddm_overlap_report, field), \
      sizeof(((osvgpu_wddm_overlap_report *)0)->field) }
    static const struct { PCWSTR name; SIZE_T offset, bytes; } values[] = {
        OSVGPU_OVERLAP_TRACE(L"Done", done),
        OSVGPU_OVERLAP_TRACE(L"Verdict", verdict),
        OSVGPU_OVERLAP_TRACE(L"VidMm", vidmm),
        OSVGPU_OVERLAP_TRACE(L"MappedPage", mapped_page),
        OSVGPU_OVERLAP_TRACE(L"BaitVa", bait_va),
        OSVGPU_OVERLAP_TRACE(L"ControlVa", control_va),
        OSVGPU_OVERLAP_TRACE(L"ControlStatus", control_status),
        OSVGPU_OVERLAP_TRACE(L"ControlResult", control_result),
        OSVGPU_OVERLAP_TRACE(L"ControlFree", control_free),
        OSVGPU_OVERLAP_TRACE(L"ReserveVa", reserve_va),
        OSVGPU_OVERLAP_TRACE(L"ReserveStatus", reserve_status),
        OSVGPU_OVERLAP_TRACE(L"ReserveResult", reserve_result),
        OSVGPU_OVERLAP_TRACE(L"ReserveFree", reserve_free),
        OSVGPU_OVERLAP_TRACE(L"PlacedVa", placed_va),
        OSVGPU_OVERLAP_TRACE(L"PlacedStatus", placed_status),
        OSVGPU_OVERLAP_TRACE(L"PlacedResult", placed_result),
        OSVGPU_OVERLAP_TRACE(L"Placement", placement),
        OSVGPU_OVERLAP_TRACE(L"PlacedMapStatus", placed_map_status),
        OSVGPU_OVERLAP_TRACE(L"FixedControlVa", fixed_control.va),
        OSVGPU_OVERLAP_TRACE(L"FixedControlStatus", fixed_control.status),
        OSVGPU_OVERLAP_TRACE(L"FixedControlResult", fixed_control.result),
        OSVGPU_OVERLAP_TRACE(L"FixedControlReturnedVa",
                             fixed_control.returned_va),
        OSVGPU_OVERLAP_TRACE(L"FixedControlUnmap", fixed_control.unmap),
        OSVGPU_OVERLAP_TRACE(L"FixedVa", fixed.va),
        OSVGPU_OVERLAP_TRACE(L"FixedStatus", fixed.status),
        OSVGPU_OVERLAP_TRACE(L"FixedResult", fixed.result),
        OSVGPU_OVERLAP_TRACE(L"FixedReturnedVa", fixed.returned_va),
        OSVGPU_OVERLAP_TRACE(L"FixedUnmap", fixed.unmap),
        OSVGPU_OVERLAP_TRACE(L"AliasFree", alias_free),
        OSVGPU_OVERLAP_TRACE(L"BackingFree", backing_free),
        OSVGPU_OVERLAP_TRACE(L"PageKept", page_kept),
        OSVGPU_OVERLAP_TRACE(L"GpfifoVa", gpfifo_va),
        OSVGPU_OVERLAP_TRACE(L"PushVa", push_va),
        OSVGPU_OVERLAP_TRACE(L"ChannelMapped", channel_mapped),
    };
#undef OSVGPU_OVERLAP_TRACE
    ULONG i;
    for (i = 0; i < RTL_NUMBER_OF(values); ++i) {
        const UCHAR *field = (const UCHAR *)r + values[i].offset;
        osvgpu_wddm_record_qword(values[i].name, values[i].bytes ==
            sizeof(ULONGLONG) ? *(const ULONGLONG *)field :
            *(const ULONG *)field);
    }
}
