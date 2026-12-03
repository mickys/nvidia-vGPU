/* SPDX-License-Identifier: MIT */
/* Card #175's overlap probe (src/kmd/osvgpu_wddm_gpuva_overlap.inc), part of
 * the virtual submission cases when they are built with
 * OSVGPU_INTERNAL_GPUVA_OVERLAP_PROBE: make test-wddm-virtual-probe.
 *
 * The driver's own CreateProcess, mapping layer and CreateContext run the
 * probe against the stand-in host (c6_virtual_host.inc), set to answer
 * overlaps in one of the ways a real host might:
 *   - refuses overlaps and takes the controls (verdict 1, a channel);
 *   - takes a reservation over a VidMm page, a fixed map over a placed page,
 *     or places its own page on a VidMm page (verdict 2, no channel);
 *   - refuses every fixed request in the probe's range, overlap or not
 *     (verdict 3, no channel: a refusal without its control proves nothing);
 * and checks what the probe frees and keeps when a free is refused. This
 * shows what the driver does with each kind of answer, not what the real
 * host answers. */

/* Where the stand-in host places its first page: where the real one did in
 * trials 1751 and 1754. */
#define PROBE_FIRST_PLACEMENT OSVGPU_OVERLAP_BAIT_VA

static ULONG probe_pages_used(void)
{
    ULONG n = 0;
    for (ULONG i = 0; i < HOST_PAGES; ++i)
        n += host_page_used[i];
    return n;
}

/* A new adapter and host, and a process whose space holds the pages the guest
 * test maps (two low ones, and with `baits` the two the probe needs). */
static osvgpu_wddm_process *probe_space(ULONG takes, ULONGLONG refuse_free_va,
    BOOLEAN baits)
{
    virtual_adapter();
    virtual_device_count = 0;
    adapter.gpuva_overlap_verdict = 0;
    host_overlap_rules = TRUE;
    host_overlap_takes = takes;
    host_refuse_free_va = refuse_free_va;
    host_next_va = PROBE_FIRST_PLACEMENT;
    osvgpu_wddm_process *p = new_process(0x600, FALSE);
    vidmm_maps(p, 0x10000u, 0, 2, FALSE);
    if (baits) {
        vidmm_maps(p, OSVGPU_OVERLAP_VIDMM_VA, 2, 1, FALSE);
        vidmm_maps(p, OSVGPU_OVERLAP_BAIT_VA, 3, 1, FALSE);
    }
    CHECK(NT_SUCCESS(p->gpuva.failure) && p->gpuva_virtual);
    return p;
}

/* VidMm's two pages still reach the pages it named, as far as the stand-in
 * host knows (the driver itself cannot check this on a real host). */
static void probe_vidmm_intact(const osvgpu_wddm_process *p)
{
    const ULONG vas = p->virtual_channel.vas_handle;
    CHECK(host_translate(vas, OSVGPU_OVERLAP_VIDMM_VA) == host_ram[2]);
    CHECK(host_translate(vas, OSVGPU_OVERLAP_BAIT_VA) == host_ram[3]);
}

/* A GpuVaOverlap* trace as last written; ~0 if it never was. */
#define probe_trace(name) traced_value(L"GpuVaOverlap" name L"Trace")

/* A later virtual context in the same boot gets no probe and no channel.
 * CreateContext answers every refused virtual context with STATUS_NO_MEMORY;
 * the probe's own refusal is STATUS_CONFLICTING_ADDRESSES in
 * GpuVaVirtualContextStatusTrace. */
static void probe_holds(osvgpu_wddm_process *p)
{
    osvgpu_wddm_context *again;
    const ULONG calls = host_calls;
    const ULONG verdict = adapter.gpuva_overlap_verdict;
    host_trace_count = 0;
    CHECK(open_context(new_device(p), TRUE, &again) ==
              STATUS_NO_MEMORY &&
          host_calls == calls && !p->virtual_channel.stage &&
          adapter.gpuva_overlap_verdict == verdict);
    CHECK(traced_value(L"GpuVaOverlapVerdictTrace") == ~0ull);
}

/* (i) The host refuses both overlaps and takes both controls. */
static void probe_overlaps_refused(void)
{
    osvgpu_wddm_process *p = probe_space(0, 0, TRUE);
    const ULONG pages = probe_pages_used();
    osvgpu_wddm_context *context;
    CHECK(open_context(new_device(p), TRUE, &context) == STATUS_SUCCESS &&
          context->virtual_process == p &&
          p->virtual_channel.stage == OSVGPU_WDDM_VIRTUAL_CHANNEL_STAGE);
    CHECK(adapter.gpuva_overlap_verdict == OSVGPU_OVERLAP_CLEAR);
    CHECK(probe_trace(L"Verdict") == OSVGPU_OVERLAP_CLEAR &&
          probe_trace(L"Done") == 0x1ff && probe_trace(L"VidMm") == 0);
    CHECK(probe_trace(L"MappedPage") == OSVGPU_OVERLAP_VIDMM_VA &&
          probe_trace(L"BaitVa") == OSVGPU_OVERLAP_BAIT_VA);
    CHECK(probe_trace(L"ControlVa") == OSVGPU_OVERLAP_CONTROL_VA &&
          probe_trace(L"ControlStatus") == 0 &&
          probe_trace(L"ControlFree") == 0);
    CHECK(probe_trace(L"ReserveVa") == OSVGPU_OVERLAP_VIDMM_VA &&
          probe_trace(L"ReserveStatus") == (ULONG)STATUS_UNSUCCESSFUL &&
          probe_trace(L"ReserveResult") == 0x1a);
    /* The host stepped over VidMm's page where it placed first before. */
    const ULONGLONG placed = probe_trace(L"PlacedVa");
    CHECK(placed == PROBE_FIRST_PLACEMENT + PAGE_SIZE &&
          probe_trace(L"Placement") == OSVGPU_OVERLAP_PLACEMENT_CLEAR &&
          probe_trace(L"PlacedMapStatus") == 0);
    CHECK(probe_trace(L"FixedControlVa") == placed + OSVGPU_OVERLAP_BYTES &&
          probe_trace(L"FixedControlStatus") == 0 &&
          probe_trace(L"FixedControlReturnedVa") ==
              placed + OSVGPU_OVERLAP_BYTES &&
          probe_trace(L"FixedControlUnmap") == 0);
    CHECK(probe_trace(L"FixedVa") == placed &&
          probe_trace(L"FixedStatus") == (ULONG)STATUS_UNSUCCESSFUL &&
          probe_trace(L"FixedResult") == 0x51);
    CHECK(probe_trace(L"AliasFree") == 0 && probe_trace(L"BackingFree") == 0 &&
          probe_trace(L"PageKept") == 0);
    /* The channel's own pages, placed after the probe, stay off VidMm's. */
    CHECK(probe_trace(L"ChannelMapped") == 0 &&
          probe_trace(L"GpfifoVa") == p->virtual_channel.gpfifo_gpu_va &&
          probe_trace(L"GpfifoVa") != OSVGPU_OVERLAP_BAIT_VA);
    probe_vidmm_intact(p);
    /* Nothing of the probe's is left at the host: the channel's pages are the
     * only new ones. */
    for (ULONG o = 0; o < HOST_OBJECTS; ++o)
        CHECK(host_objects[o].kind != HOST_VIRTUAL ||
              (host_objects[o].handle & 0xffff0000u) != 0xc1e00000u ||
              host_objects[o].base == p->virtual_channel.gpfifo_gpu_va ||
              host_objects[o].base == p->virtual_channel.push_gpu_va);
    CHECK(probe_pages_used() > pages);

    /* The verdict holds for the boot: another process gets its channel with
     * no probe, though its space has neither page. */
    osvgpu_wddm_process *q = new_process(0x700, FALSE);
    vidmm_maps(q, VIRTUAL_VA, 4, 1, FALSE);
    osvgpu_wddm_context *other;
    host_trace_count = 0;
    CHECK(open_context(new_device(q), TRUE, &other) == STATUS_SUCCESS &&
          q->virtual_channel.stage == OSVGPU_WDDM_VIRTUAL_CHANNEL_STAGE &&
          traced_value(L"GpuVaOverlapVerdictTrace") == ~0ull);
    /* Its first pages are the placement control. */
    CHECK(probe_trace(L"LaterGpfifoVa") == q->virtual_channel.gpfifo_gpu_va &&
          probe_trace(L"LaterPushVa") == q->virtual_channel.push_gpu_va);
    CHECK(osvgpu_wddm_destroy_context(other) == STATUS_SUCCESS &&
          osvgpu_wddm_destroy_context(context) == STATUS_SUCCESS);
    puts("WDDM overlap probe: a host that refuses both overlaps, takes both "
         "controls and places off VidMm's page gives verdict 1 and a channel");
}

/* (ii) The host takes one kind of overlap. */
static void probe_overlap_taken(ULONG takes)
{
    osvgpu_wddm_process *p = probe_space(takes, 0, TRUE);
    const ULONG pages = probe_pages_used();
    osvgpu_wddm_context *context;
    CHECK(open_context(new_device(p), TRUE, &context) ==
              STATUS_NO_MEMORY &&
          !p->virtual_channel.stage);
    CHECK(adapter.gpuva_overlap_verdict == OSVGPU_OVERLAP_ACCEPTED &&
          probe_trace(L"Verdict") == OSVGPU_OVERLAP_ACCEPTED);
    CHECK(probe_trace(L"ControlStatus") == 0 && probe_trace(L"PageKept") == 0 &&
          probe_pages_used() == pages);
    switch (takes) {
    case HOST_TAKE_RESERVE_OVERLAP:
        CHECK(probe_trace(L"ReserveStatus") == 0 &&
              probe_trace(L"ReserveFree") == 0);
        /* Its own mapping could not be checked: the trace says so. */
        CHECK(probe_trace(L"VidMm") == (OSVGPU_OVERLAP_VIDMM_RESERVED |
                                        OSVGPU_OVERLAP_VIDMM_UNVERIFIED));
        CHECK(probe_trace(L"FixedStatus") == (ULONG)STATUS_UNSUCCESSFUL);
        break;
    case HOST_TAKE_MAP_OVERLAP:
        CHECK(probe_trace(L"ReserveStatus") == (ULONG)STATUS_UNSUCCESSFUL);
        CHECK(probe_trace(L"FixedStatus") == 0 &&
              probe_trace(L"FixedReturnedVa") == probe_trace(L"PlacedVa") &&
              probe_trace(L"FixedUnmap") == 0 && probe_trace(L"VidMm") == 0);
        break;
    case HOST_PLACE_BLIND:
        /* The host put its page on VidMm's: the probe maps nothing there and
         * asks no fixed map. */
        CHECK(probe_trace(L"PlacedVa") == OSVGPU_OVERLAP_BAIT_VA &&
              probe_trace(L"Placement") == OSVGPU_OVERLAP_PLACEMENT_ON_VIDMM &&
              probe_trace(L"PlacedMapStatus") ==
                  (ULONG)STATUS_CONFLICTING_ADDRESSES &&
              probe_trace(L"Done") == 0x11f);
        CHECK(probe_trace(L"VidMm") == (OSVGPU_OVERLAP_VIDMM_PLACED |
                                        OSVGPU_OVERLAP_VIDMM_UNVERIFIED));
        CHECK(probe_trace(L"ReserveStatus") == (ULONG)STATUS_UNSUCCESSFUL);
        break;
    default:
        CHECK(FALSE);
    }
    probe_vidmm_intact(p);
    probe_holds(p);
}

/* (iii) The host refuses every fixed reservation and map in the probe's
 * range, overlap or not, as card #182's host did below 1 MiB. Both overlaps
 * are refused, but so are both controls. */
static void probe_low_refused(void)
{
    osvgpu_wddm_process *p = probe_space(0, 0, TRUE);
    host_refuse_fixed_below = 0x800000000ull;
    const ULONG pages = probe_pages_used();
    osvgpu_wddm_context *context;
    CHECK(open_context(new_device(p), TRUE, &context) ==
              STATUS_NO_MEMORY &&
          !p->virtual_channel.stage);
    CHECK(adapter.gpuva_overlap_verdict == OSVGPU_OVERLAP_UNKNOWN &&
          probe_trace(L"Verdict") == OSVGPU_OVERLAP_UNKNOWN);
    CHECK(probe_trace(L"ControlStatus") == (ULONG)STATUS_UNSUCCESSFUL &&
          probe_trace(L"ControlResult") == 0x1a &&
          probe_trace(L"ReserveStatus") == (ULONG)STATUS_UNSUCCESSFUL &&
          probe_trace(L"ReserveResult") == 0x1a);
    CHECK(probe_trace(L"Placement") == OSVGPU_OVERLAP_PLACEMENT_CLEAR &&
          probe_trace(L"FixedControlStatus") == (ULONG)STATUS_UNSUCCESSFUL &&
          probe_trace(L"FixedControlResult") == 0x1f &&
          probe_trace(L"FixedStatus") == (ULONG)STATUS_UNSUCCESSFUL &&
          probe_trace(L"FixedResult") == 0x1f);
    CHECK(probe_trace(L"VidMm") == 0 && probe_trace(L"PageKept") == 0 &&
          probe_trace(L"Done") == 0x1ff && probe_pages_used() == pages);
    probe_vidmm_intact(p);
    probe_holds(p);
    puts("WDDM overlap probe: a host that refuses everything in the probe's "
         "range gives verdict 3 and no channel, though both overlaps were "
         "refused");
}

/* A refused free of the control reservation (which maps nothing) frees the
 * probe's page all the same; a refused free of its alias keeps it. Neither
 * boot gets a channel. */
static void probe_refused_frees(void)
{
    osvgpu_wddm_process *p = probe_space(0, OSVGPU_OVERLAP_CONTROL_VA, TRUE);
    ULONG pages = probe_pages_used();
    osvgpu_wddm_context *context;
    CHECK(open_context(new_device(p), TRUE, &context) ==
              STATUS_NO_MEMORY);
    CHECK(probe_trace(L"ControlStatus") == 0 &&
          probe_trace(L"ControlFree") == (ULONG)STATUS_UNSUCCESSFUL &&
          probe_trace(L"Verdict") == OSVGPU_OVERLAP_UNKNOWN &&
          probe_trace(L"Done") == 0xff);
    CHECK(probe_trace(L"PageKept") == 0 && probe_pages_used() == pages);
    probe_holds(p);

    p = probe_space(0, PROBE_FIRST_PLACEMENT + PAGE_SIZE, TRUE);
    pages = probe_pages_used();
    CHECK(open_context(new_device(p), TRUE, &context) ==
              STATUS_NO_MEMORY);
    CHECK(probe_trace(L"PlacedVa") == PROBE_FIRST_PLACEMENT + PAGE_SIZE &&
          probe_trace(L"AliasFree") == (ULONG)STATUS_UNSUCCESSFUL &&
          probe_trace(L"BackingFree") == (ULONG)STATUS_UNSUCCESSFUL &&
          probe_trace(L"Verdict") == OSVGPU_OVERLAP_UNKNOWN);
    CHECK(probe_trace(L"PageKept") == 1 && probe_pages_used() == pages + 1);
    probe_holds(p);
    puts("WDDM overlap probe: a refused free of a reservation frees the "
         "probe's page; a refused free of its alias keeps it; verdict 3");
}

/* A space without the test's two pages: the probe asks nothing and leaves
 * the question open for the next context. */
static void probe_not_the_test(void)
{
    osvgpu_wddm_process *p = probe_space(0, 0, FALSE);
    osvgpu_wddm_context *context;
    const ULONG calls = host_calls;
    CHECK(open_context(new_device(p), TRUE, &context) ==
              STATUS_NO_MEMORY &&
          host_calls == calls && adapter.gpuva_overlap_verdict == 0);
    CHECK(probe_trace(L"Done") == 0 &&
          probe_trace(L"Verdict") == OSVGPU_OVERLAP_UNKNOWN);
    /* The test's process later in the same boot is probed. */
    osvgpu_wddm_process *q = new_process(0x700, FALSE);
    vidmm_maps(q, 0x10000u, 4, 2, FALSE);
    vidmm_maps(q, OSVGPU_OVERLAP_VIDMM_VA, 6, 1, FALSE);
    vidmm_maps(q, OSVGPU_OVERLAP_BAIT_VA, 7, 1, FALSE);
    CHECK(open_context(new_device(q), TRUE, &context) == STATUS_SUCCESS &&
          probe_trace(L"Verdict") == OSVGPU_OVERLAP_CLEAR);
    puts("WDDM overlap probe: a space without the test's pages is not probed "
         "and does not settle the boot");
}

static void virtual_overlap_probe(void)
{
    probe_overlaps_refused();
    probe_overlap_taken(HOST_TAKE_RESERVE_OVERLAP);
    probe_overlap_taken(HOST_TAKE_MAP_OVERLAP);
    probe_overlap_taken(HOST_PLACE_BLIND);
    puts("WDDM overlap probe: a host that takes a reservation over VidMm's "
         "page, a fixed map over a placed page, or places on VidMm's page "
         "gives verdict 2 and no channel for the boot");
    probe_low_refused();
    probe_refused_frees();
    probe_not_the_test();
}
