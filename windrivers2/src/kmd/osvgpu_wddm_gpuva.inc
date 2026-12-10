/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_WDDM_GPUVA_INC
#define OSVGPU_WDDM_GPUVA_INC

/* The mapping layer under VidMm's GPU virtual addresses (D3D12 step 2b, card
 * #99; model and limits in notes/d3d12-gpuva-host-interface-20261129.md).
 *
 * No hardware reads VidMm's page tables. Each leaf update is turned into host
 * calls on one host address space, and this file keeps the record of what the
 * host has mapped. It makes the calls through osvgpu_gpuva_ops and needs no
 * kernel service of its own.
 *
 * The host's unmap has no length: it removes the whole mapping that starts at
 * an address. So a mapping is a run of valid pages that never crosses a 64 KiB
 * boundary. Each run has one host memory object over its pages, in order. An
 * update leaves alone every run whose pages it does not change; any other run
 * is unmapped, and its pages that stay valid are mapped again. Each 2 MiB, one
 * leaf table's span, has a "reservation" handle from its first run to the end
 * of its last: whatever the owner needs to map there (the miniport gives every
 * one the space's virtual memory object).
 *
 * Only 4 KiB entries are handled. A read-only entry is mapped like any other,
 * and an entry that asks for a zero page is left unmapped.
 *
 * The caller serialises every call on a space. A change to a mapped run unmaps
 * it for a moment, so the work that uses it must have retired. */
#define OSVGPU_GPUVA_PAGE_BYTES 0x1000ull
#define OSVGPU_GPUVA_UNIT_PAGES 16u
#define OSVGPU_GPUVA_REGION_PAGES 512u
#define OSVGPU_GPUVA_REGION_BYTES \
    (OSVGPU_GPUVA_REGION_PAGES * OSVGPU_GPUVA_PAGE_BYTES)
/* The width the miniport reports in DXGK_GPUMMUCAPS. */
#define OSVGPU_GPUVA_LIMIT (1ull << 40)
/* Nothing is mapped below this: it is the base of the miniport's host spaces
 * (OSVGPU_VAS_BASE_64K), and VidMm's first mapping is there. */
#define OSVGPU_GPUVA_FLOOR 0x10000ull
#define OSVGPU_GPUVA_BUCKETS 64u

typedef struct osvgpu_gpuva_ops {
    /* The physical frame of the 4 KiB page an entry names. */
    NTSTATUS (*resolve)(void *context, UINT segment, ULONGLONG page,
                        ULONGLONG *frame);
    /* Makes [address, address + bytes) of the host address space mappable and
     * gives the handle that maps there; release() gives it back. */
    NTSTATUS (*reserve)(void *context, ULONGLONG address, ULONGLONG bytes,
                        ULONG *reservation);
    /* A host memory object over `count` frames, in this order. */
    NTSTATUS (*register_pages)(void *context, const ULONGLONG *frames,
                               ULONG count, ULONG *memory);
    /* Maps all of `memory` at `address`, inside `reservation`. */
    NTSTATUS (*map)(void *context, ULONG reservation, ULONG memory,
                    ULONGLONG address, ULONGLONG bytes);
    /* Removes the mapping of `memory` that starts at `address`. */
    NTSTATUS (*unmap)(void *context, ULONG reservation, ULONG memory,
                      ULONGLONG address);
    /* Frees a memory object or a reservation. */
    NTSTATUS (*release)(void *context, ULONG handle);
    /* Zeroed memory for the record, or NULL. */
    void *(*allocate)(void *context, SIZE_T bytes);
    /* Called once the record no longer links to `memory`. */
    void (*deallocate)(void *context, void *memory);
} osvgpu_gpuva_ops;

/* One 2 MiB span with something mapped in it. */
typedef struct osvgpu_gpuva_region {
    struct osvgpu_gpuva_region *next;
    ULONGLONG base;
    ULONG reservation; /* 0 before the first run */
    ULONG runs;
    /* The frame the host has mapped at each page; 0 is nothing. */
    ULONGLONG frame[OSVGPU_GPUVA_REGION_PAGES];
    /* The run's memory object, at its first page; 0 elsewhere. */
    ULONG memory[OSVGPU_GPUVA_REGION_PAGES];
} osvgpu_gpuva_region;

typedef struct osvgpu_gpuva_space {
    const osvgpu_gpuva_ops *ops;
    void *context;
    /* The first failure. The host no longer matches VidMm's tables after it,
     * so every later update is refused without a host call. */
    NTSTATUS failure;
    /* The refusal of a destroy that left a run mapped, or of a map whose
     * exchange came back STATUS_DEVICE_PROTOCOL_ERROR: the host may have
     * mapped at another address than asked, the reply may have been lost or
     * unusable, or it may never have taken the request, and the layer cannot
     * tell them apart. Neither mapping can be unmapped from the record: each
     * destroy returns this, so the owner does not free what it may have been
     * mapped through. Where nothing was mapped, the object is simply kept
     * longer. */
    NTSTATUS left_mapped;
    ULONG regions, runs;
    ULONGLONG maps, unmaps;
    osvgpu_gpuva_region *bucket[OSVGPU_GPUVA_BUCKETS];
} osvgpu_gpuva_space;

static VOID osvgpu_gpuva_init(osvgpu_gpuva_space *space,
    const osvgpu_gpuva_ops *ops, void *context)
{
    RtlZeroMemory(space, sizeof(*space));
    space->ops = ops;
    space->context = context;
}

/* The link that points at the region at `base`, or at the chain's end. */
static osvgpu_gpuva_region **osvgpu_gpuva_find(osvgpu_gpuva_space *space,
    ULONGLONG base)
{
    osvgpu_gpuva_region **link = &space->bucket[
        (base / OSVGPU_GPUVA_REGION_BYTES) % OSVGPU_GPUVA_BUCKETS];
    while (*link != NULL && (*link)->base != base)
        link = &(*link)->next;
    return link;
}

/* The pages of the mapped run that starts at `page`. */
static ULONG osvgpu_gpuva_mapped_length(const osvgpu_gpuva_region *region,
    ULONG page)
{
    ULONG count = 1;
    while ((page + count) % OSVGPU_GPUVA_UNIT_PAGES != 0 &&
           region->frame[page + count] != 0 && region->memory[page + count] == 0)
        ++count;
    return count;
}

/* Whether `want`, one unit's pages, has exactly the run [first, first + count)
 * with these frames. */
static BOOLEAN osvgpu_gpuva_has_run(const ULONGLONG *want,
    const ULONGLONG *frames, ULONG first, ULONG count)
{
    ULONG i;
    if (first != 0 && want[first - 1] != 0)
        return FALSE;
    for (i = 0; i < count; ++i)
        if (want[first + i] != frames[i])
            return FALSE;
    return first + count == OSVGPU_GPUVA_UNIT_PAGES || want[first + count] == 0;
}

static NTSTATUS osvgpu_gpuva_unmap_run(osvgpu_gpuva_space *space,
    osvgpu_gpuva_region *region, ULONG page)
{
    const ULONG count = osvgpu_gpuva_mapped_length(region, page);
    const ULONG memory = region->memory[page];
    NTSTATUS status = space->ops->unmap(space->context, region->reservation,
        memory, region->base + page * OSVGPU_GPUVA_PAGE_BYTES);
#ifdef OSVGPU_TRACE_MAPPING
    OSVGPU_TRACE_MAPPING(space->context, OsGpuUnmap,
        region->base + page * OSVGPU_GPUVA_PAGE_BYTES, count,
        region->reservation, memory, status);
#endif
    if (!NT_SUCCESS(status))
        return status;
    RtlZeroMemory(&region->frame[page], count * sizeof(region->frame[0]));
    region->memory[page] = 0;
    --region->runs;
    --space->runs;
    ++space->unmaps;
    status = space->ops->release(space->context, memory);
#ifdef OSVGPU_TRACE_MAPPING
    OSVGPU_TRACE_MAPPING(space->context, OsGpuRelease,
        region->base + page * OSVGPU_GPUVA_PAGE_BYTES, count,
        region->reservation, memory, status);
#endif
    return status;
}

static NTSTATUS osvgpu_gpuva_map_run(osvgpu_gpuva_space *space,
    osvgpu_gpuva_region *region, ULONG page, const ULONGLONG *frames,
    ULONG count)
{
    NTSTATUS status;
    ULONG memory = 0;

    if (region->reservation == 0) {
        const ULONGLONG from = region->base != 0 ?
            region->base : OSVGPU_GPUVA_FLOOR;
        status = space->ops->reserve(space->context, from,
            region->base + OSVGPU_GPUVA_REGION_BYTES - from,
            &region->reservation);
        if (!NT_SUCCESS(status)) {
            region->reservation = 0;
            return status;
        }
    }
    status = space->ops->register_pages(space->context, frames, count, &memory);
    if (!NT_SUCCESS(status))
        return status;
    status = space->ops->map(space->context, region->reservation, memory,
        region->base + page * OSVGPU_GPUVA_PAGE_BYTES,
        count * OSVGPU_GPUVA_PAGE_BYTES);
#ifdef OSVGPU_TRACE_MAPPING
    OSVGPU_TRACE_MAPPING(space->context, OsGpuMap,
        region->base + page * OSVGPU_GPUVA_PAGE_BYTES, count,
        region->reservation, memory, status);
#endif
    if (!NT_SUCCESS(status)) {
        (void)space->ops->release(space->context, memory);
        /* The exchange came back STATUS_DEVICE_PROTOCOL_ERROR: a changed
         * address, a lost or unusable reply or a request the host never took,
         * and they cannot be told apart. Nothing of a possible stray mapping
         * can be recorded, so no destroy can unmap it. As for a run left
         * mapped, the owner keeps what it may have been mapped through — the
         * safe side. */
        if (status == STATUS_DEVICE_PROTOCOL_ERROR &&
            NT_SUCCESS(space->left_mapped))
            space->left_mapped = status;
        return status;
    }
    RtlCopyMemory(&region->frame[page], frames,
                  count * sizeof(region->frame[0]));
    region->memory[page] = memory;
    ++region->runs;
    ++space->runs;
    ++space->maps;
    return STATUS_SUCCESS;
}

/* Makes the 16 pages from `first` hold `want`. */
static NTSTATUS osvgpu_gpuva_apply_unit(osvgpu_gpuva_space *space,
    osvgpu_gpuva_region *region, ULONG first, const ULONGLONG *want)
{
    ULONG i, count;
    NTSTATUS status;

    for (i = 0; i < OSVGPU_GPUVA_UNIT_PAGES; i += count) {
        if (region->frame[first + i] == 0) {
            count = 1;
            continue;
        }
        count = osvgpu_gpuva_mapped_length(region, first + i);
        if (!osvgpu_gpuva_has_run(want, &region->frame[first + i], i, count)) {
            status = osvgpu_gpuva_unmap_run(space, region, first + i);
            if (!NT_SUCCESS(status))
                return status;
        }
    }
    /* What is still mapped is a run that `want` holds as it is. */
    for (i = 0; i < OSVGPU_GPUVA_UNIT_PAGES; i += count) {
        count = 1;
        if (want[i] == 0)
            continue;
        while (i + count < OSVGPU_GPUVA_UNIT_PAGES && want[i + count] != 0)
            ++count;
        if (region->frame[first + i] == 0) {
            status = osvgpu_gpuva_map_run(space, region, first + i, &want[i],
                                          count);
            if (!NT_SUCCESS(status))
                return status;
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS osvgpu_gpuva_resolve_entry(osvgpu_gpuva_space *space,
    const DXGK_PTE *entry, ULONGLONG address, ULONGLONG *frame)
{
    *frame = 0;
    if (!entry->Valid || entry->Zero)
        return STATUS_SUCCESS;
    if (entry->LargePage || entry->PageTablePageSize != 0 ||
        entry->PhysicalAdapterIndex != 0)
        return STATUS_NOT_SUPPORTED;
    if (address < OSVGPU_GPUVA_FLOOR)
        return STATUS_INVALID_PARAMETER;
    const NTSTATUS status = space->ops->resolve(space->context,
        (UINT)entry->Segment, entry->PageAddress, frame);
    if (NT_SUCCESS(status) && *frame == 0)
        return STATUS_INVALID_PARAMETER;
    return status;
}

/* One leaf update: `count` entries from the page at `address`. With `repeat`,
 * entries[0] stands for all of them. */
static NTSTATUS osvgpu_gpuva_update(osvgpu_gpuva_space *space,
    ULONGLONG address, const DXGK_PTE *entries, ULONG count, BOOLEAN repeat)
{
    NTSTATUS status = STATUS_SUCCESS;
    ULONG done = 0;

    if (!NT_SUCCESS(space->failure))
        return space->failure;
    if (entries == NULL || (address & (OSVGPU_GPUVA_PAGE_BYTES - 1)) != 0 ||
        address >= OSVGPU_GPUVA_LIMIT ||
        count > (OSVGPU_GPUVA_LIMIT - address) / OSVGPU_GPUVA_PAGE_BYTES) {
        space->failure = STATUS_INVALID_PARAMETER;
        return space->failure;
    }
    while (done < count) {
        const ULONGLONG at = address + done * OSVGPU_GPUVA_PAGE_BYTES;
        const ULONGLONG base = at & ~(OSVGPU_GPUVA_REGION_BYTES - 1);
        const ULONG page = (ULONG)((at - base) / OSVGPU_GPUVA_PAGE_BYTES);
        const ULONG first = page - page % OSVGPU_GPUVA_UNIT_PAGES;
        ULONG covered = first + OSVGPU_GPUVA_UNIT_PAGES - page;
        osvgpu_gpuva_region **link = osvgpu_gpuva_find(space, base);
        osvgpu_gpuva_region *region = *link;
        ULONGLONG want[OSVGPU_GPUVA_UNIT_PAGES] = {0};
        BOOLEAN any = FALSE;
        ULONG i;

        if (covered > count - done)
            covered = count - done;
#if OSVGPU_INTERNAL_FAST_FREE
        /* A repeated invalid PTE removes every run in the full units it
         * covers. Run heads never cross a unit boundary. */
        if (page == first && covered == OSVGPU_GPUVA_UNIT_PAGES && repeat &&
            (!entries[0].Valid || entries[0].Zero)) {
            ULONG pages = OSVGPU_GPUVA_REGION_PAGES - page;
            if (pages > count - done)
                pages = count - done;
            pages -= pages % OSVGPU_GPUVA_UNIT_PAGES;
            done += pages;
            if (region == NULL)
                continue;
            for (i = page; i < page + pages; ++i) {
                if (region->memory[i] == 0)
                    continue;
                status = osvgpu_gpuva_unmap_run(space, region, i);
                if (!NT_SUCCESS(status))
                    goto failed;
            }
            goto release_empty_region;
        }
#endif
        if (region != NULL)
            RtlCopyMemory(want, &region->frame[first], sizeof(want));
        for (i = 0; i < covered; ++i) {
            status = osvgpu_gpuva_resolve_entry(space,
                &entries[repeat ? 0 : done + i],
                at + i * OSVGPU_GPUVA_PAGE_BYTES, &want[page - first + i]);
            if (!NT_SUCCESS(status))
                goto failed;
        }
        done += covered;
        for (i = 0; i < OSVGPU_GPUVA_UNIT_PAGES; ++i)
            any = any || want[i] != 0;
        if (region == NULL) {
            if (!any)
                continue;
            region = space->ops->allocate(space->context, sizeof(*region));
            if (region == NULL) {
                status = STATUS_INSUFFICIENT_RESOURCES;
                goto failed;
            }
            region->base = base;
            *link = region;
            ++space->regions;
        }
        status = osvgpu_gpuva_apply_unit(space, region, first, want);
        if (!NT_SUCCESS(status))
            goto failed;
#if OSVGPU_INTERNAL_FAST_FREE
release_empty_region:
#endif
        if (region->runs == 0) {
            if (region->reservation != 0) {
                status = space->ops->release(space->context,
                                             region->reservation);
                if (!NT_SUCCESS(status))
                    goto failed;
            }
            *link = region->next;
            space->ops->deallocate(space->context, region);
            --space->regions;
        }
    }
    return STATUS_SUCCESS;

failed:
    space->failure = status;
    return status;
}

/* Whether every page that [address, address + bytes) touches is mapped. It
 * makes no host call and changes nothing, so a caller that cannot take the
 * space's lock may use it, if a region is not freed under it (see
 * ops->deallocate). A failed space has nothing mapped. */
static BOOLEAN osvgpu_gpuva_is_mapped(const osvgpu_gpuva_space *space,
    ULONGLONG address, ULONGLONG bytes)
{
    ULONGLONG at, end;

    if (space->ops == NULL || !NT_SUCCESS(space->failure) || bytes == 0 ||
        address >= OSVGPU_GPUVA_LIMIT || bytes > OSVGPU_GPUVA_LIMIT - address)
        return FALSE;
    at = address & ~(OSVGPU_GPUVA_PAGE_BYTES - 1);
    end = address + bytes;
    while (at < end) {
        const ULONGLONG base = at & ~(OSVGPU_GPUVA_REGION_BYTES - 1);
        const osvgpu_gpuva_region *region = space->bucket[
            (base / OSVGPU_GPUVA_REGION_BYTES) % OSVGPU_GPUVA_BUCKETS];
        while (region != NULL && region->base != base)
            region = region->next;
        if (region == NULL)
            return FALSE;
        for (; at < end && at - base < OSVGPU_GPUVA_REGION_BYTES;
             at += OSVGPU_GPUVA_PAGE_BYTES)
            if (region->frame[(at - base) / OSVGPU_GPUVA_PAGE_BYTES] == 0)
                return FALSE;
    }
    return TRUE;
}

/* Forgets the record without a host call, for a device that is going away. */
static VOID osvgpu_gpuva_discard(osvgpu_gpuva_space *space)
{
    ULONG i;
    for (i = 0; i < OSVGPU_GPUVA_BUCKETS; ++i) {
        while (space->bucket[i] != NULL) {
            osvgpu_gpuva_region *region = space->bucket[i];
            space->bucket[i] = region->next;
            space->ops->deallocate(space->context, region);
        }
    }
    space->regions = space->runs = 0;
}

/* Unmaps and releases everything the record holds, and forgets it. Stops
 * calling the host at the first refusal, and returns it; what is left stays
 * with the host. If a run is left mapped, every later call returns that refusal
 * too, so the owner does not free what the run was mapped through. */
static NTSTATUS osvgpu_gpuva_destroy(osvgpu_gpuva_space *space)
{
    NTSTATUS status = STATUS_SUCCESS;
    ULONG i, page;

    for (i = 0; i < OSVGPU_GPUVA_BUCKETS && NT_SUCCESS(status); ++i) {
        osvgpu_gpuva_region *region;
        for (region = space->bucket[i];
             region != NULL && NT_SUCCESS(status); region = region->next) {
            for (page = 0; page < OSVGPU_GPUVA_REGION_PAGES &&
                           NT_SUCCESS(status); ++page)
                if (region->memory[page] != 0)
                    status = osvgpu_gpuva_unmap_run(space, region, page);
            if (NT_SUCCESS(status) && region->reservation != 0)
                status = space->ops->release(space->context,
                                             region->reservation);
        }
    }
    /* A run the record still counts is mapped on the host. */
    if (!NT_SUCCESS(status) && space->runs != 0 &&
        NT_SUCCESS(space->left_mapped))
        space->left_mapped = status;
    osvgpu_gpuva_discard(space);
    return NT_SUCCESS(space->left_mapped) ? status : space->left_mapped;
}

#endif
