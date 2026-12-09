/* SPDX-License-Identifier: MIT */
/* Card #604: a virtual packet whose channel stops, on the virtual submission
 * replay (test_wddm_virtual_cases.inc). Two ways: the stand-in GPU never moves
 * GP_GET, or it also writes the RC error notification the host's RM writes on
 * a channel error (NvNotification at index 0 of the channel's hObjectError,
 * our one notifier page; nvgputypes.h, nvos.h NV_CHANNELGPFIFO_NOTIFICATION_
 * TYPE_ERROR). Nothing here shows what the real host writes.
 *
 * Built with OSVGPU_INTERNAL_VIRTUAL_FAULTS (make test-wddm-virtual-faults)
 * the channel error is reported at once as DMA_FAULTED and the faulted
 * context is lost; without it (every other virtual replay) the cases check
 * today's behaviour: an engine timeout at the 5 s head deadline either way,
 * and the context runs again once its channel is made again. The revert
 * control (make test-wddm-virtual-faults-revert) builds the kernel without the
 * switch and expects it, and must fail at the channel-error case. */

#ifndef OSVGPU_TEST_EXPECT_VIRTUAL_FAULTS
#define OSVGPU_TEST_EXPECT_VIRTUAL_FAULTS OSVGPU_INTERNAL_VIRTUAL_FAULTS
#endif

static DECLSPEC_ALIGN(4096) UCHAR fault_error_page[PAGE_SIZE];

/* As StartDevice leaves the notifier page. */
static void fault_error_page_reset(void)
{
    static const ULONG magic[] = {
        0x53564750u, 0x20261114u, 0xa5c39e71u, 0x0f1e2d3cu,
    };
    memset(fault_error_page, 0, sizeof(fault_error_page));
    memcpy(fault_error_page, magic, sizeof(magic));
}

/* The host's RC write: time stamp, info32 = the Xid, info16, then status. */
static void fault_host_writes_notifier(ULONG xid)
{
    const ULONG words[] = { 0x5d0c1a2bu, 0x1880f3c4u, xid, 0xffff0000u };
    memcpy(fault_error_page, words, sizeof(words));
}

/* Set: every packet of a case is NVIDIA's single-connection NVDA list
 * (cards #597, #601) with the same one entry, not a plain DMA buffer. */
static BOOLEAN fault_nvda;
static UCHAR fault_nvda_blob[0x184 + 8];

static NTSTATUS fault_submit(osvgpu_wddm_context *c, UINT fence)
{
    if (!fault_nvda)
        return submit(c, VIRTUAL_VA + 0x10, 32, fence);
    const ULONG header[] = { 0x4e564441u, 0x00010004u, 0, 0x184 };
    const ULONG entry[] = { (ULONG)(VIRTUAL_VA + 0x10), (8u << 10) | 0x200u };
    memset(fault_nvda_blob, 0, sizeof(fault_nvda_blob));
    memcpy(fault_nvda_blob, header, sizeof(header));
    memcpy(fault_nvda_blob + 0x184, entry, sizeof(entry));
    DXGKARG_SUBMITCOMMANDVIRTUAL args =
        virtual_args(c, 1, sizeof(fault_nvda_blob), fence);
    args.pDmaBufferPrivateData = fault_nvda_blob;
    args.DmaBufferPrivateDataSize = sizeof(fault_nvda_blob);
    args.DmaBufferUmdPrivateDataSize = sizeof(fault_nvda_blob);
    const ULONG parsed = adapter.gpuva_nvumd_parsed_entries;
    adapter.gpuva_nvumd_parsed_entries = 99;
    const NTSTATUS status = submit_args(&args);
    if (NT_SUCCESS(status))
        CHECK(adapter.gpuva_nvumd_parsed_entries == 1);
    else /* a lost context is refused before the list is read */
        CHECK(adapter.gpuva_nvumd_parsed_entries == 99 &&
              adapter.gpuva_virtual_refusal == OSVGPU_VIRTUAL_REFUSE_LOST);
    if (adapter.gpuva_nvumd_parsed_entries == 99)
        adapter.gpuva_nvumd_parsed_entries = parsed;
    return status;
}

typedef struct fault_measure {
    ULONGLONG first_report_100ns;
    UINT timeouts, faults, faulted_fence;
    LONG64 completed, reported;
    ULONG queue, accepting, state;
    NTSTATUS reset_status;
    UINT aborted;
    ULONG accepting_after, state_after;
    NTSTATUS same_context, same_after_new_context;
    ULONG refusal, refusal_after_new_context;
    NTSTATUS destroy_context, destroy_process;
    ULONGLONG fault_trace, notifier_trace, gpget_trace;
    UINT drain_sleeps;
#if OSVGPU_INTERNAL_NVUMD_SUBMIT
    /* Card #607: the busy-unmap trace and the first packet's timing at the
     * end of the case, and the exports on the way. */
    ULONGLONG began, busy_at;
    ULONG vas, busy_exports, timing_exports;
    osvgpu_busy_trace busy;
    osvgpu_packet_timing first;
    ULONGLONG timing_count;
#endif
} fault_measure;

#if OSVGPU_INTERNAL_NVUMD_SUBMIT
/* VidMm's leaf update that makes `count` pages at `va` invalid. */
static void vidmm_clears(osvgpu_wddm_process *process, ULONGLONG va,
    ULONG count)
{
    DXGK_PTE invalid[4] = {0};
    DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE update = {0};
    CHECK(count <= RTL_NUMBER_OF(invalid));
    update.hProcess = process;
    update.FirstPteVirtualAddress = va;
    update.pPageTableEntries = invalid;
    update.NumPageTableEntries = count;
    osvgpu_wddm_gpuva_leaf(&adapter, &update);
}
#endif

static fault_measure virtual_fault_measure(BOOLEAN channel_error,
    BOOLEAN junk)
{
    fault_measure m;
    memset(&m, 0, sizeof(m));
    virtual_adapter();
    virtual_device_count = 0;
    fault_error_page_reset();
    adapter.system_memory_page = fault_error_page;
    osvgpu_wddm_process *p = new_process(0xe00, FALSE);
    osvgpu_wddm_device *d = new_device(p);
    osvgpu_wddm_context *c, *fresh;
    CHECK(open_context(d, TRUE, &c) == STATUS_SUCCESS);
    vidmm_maps(p, VIRTUAL_VA, 0, 2, FALSE);
#if OSVGPU_INTERNAL_NVUMD_SUBMIT
    /* A page of the watched range that VidMm takes away while the packet is
     * stuck, as at a teardown (card #607, path A). */
    vidmm_maps(p, OSVGPU_WATCH_VA_START, 4, 1, FALSE);
    const ULONG busy_exports0 = busy_exports, timing_exports0 = timing_exports;
    m.vas = p->virtual_channel.vas_handle;
#endif
    write_commands(0x10, 8, 0xc0de0400u);

    const UINT timeouts0 = timeouts, faults0 = fault_notifications;
    const ULONGLONG began = now;
    CHECK(fault_submit(c, 200) == STATUS_SUCCESS);
    if (channel_error)
        fault_host_writes_notifier(69);
    if (junk) /* not an RC notification: a copy probe's fill */
        memset(fault_error_page, 0xee, 16);
    /* The timer's ticks, 10 ms apart, for at most 10 s. */
    for (UINT i = 0; i < 1000; ++i) {
        now += 100000;
        tick();
        if (timeouts != timeouts0 || fault_notifications != faults0)
            break;
    }
    m.first_report_100ns = now - began;
    m.timeouts = timeouts - timeouts0;
    m.faults = fault_notifications - faults0;
    m.faulted_fence = faulted_fence;
    m.completed = adapter.graphics_completed_fence_id;
    m.reported = adapter.graphics_last_reported_fence_id;
    m.queue = adapter.graphics_queue_count;
    m.accepting = adapter.graphics_accepting_submissions;
    m.state = adapter.graphics_completion_state;
#if OSVGPU_INTERNAL_NVUMD_SUBMIT
    m.began = began;
    m.busy_at = now;
    vidmm_clears(p, OSVGPU_WATCH_VA_START, 1);
    CHECK(!locks && !mutex_depth);
#endif

    /* What dxgkrnl does next for either report: reset the engine. */
    DXGKARG_RESETENGINE reset = {0};
    m.reset_status = osvgpu_wddm_reset_engine(&adapter, &reset);
    m.aborted = reset.LastAbortedFenceId;
    m.accepting_after = adapter.graphics_accepting_submissions;
    m.state_after = adapter.graphics_completion_state;
    m.same_context = fault_submit(c, 201);
    m.refusal = adapter.gpuva_virtual_refusal;
    /* Another context makes the channel again, and runs on it. */
    CHECK(open_context(d, TRUE, &fresh) == STATUS_SUCCESS);
    m.same_after_new_context = fault_submit(c, 202);
    m.refusal_after_new_context = adapter.gpuva_virtual_refusal;
    if (NT_SUCCESS(m.same_after_new_context)) {
        gpu_run(&p->virtual_channel);
        ran(8, 0xc0de0400u);
        tick();
        fences_are(202, 202);
    }
    CHECK(fault_submit(fresh, 203) == STATUS_SUCCESS);
    gpu_run(&p->virtual_channel);
    ran(8, 0xc0de0400u);
    tick();
    fences_are(203, 203);

    /* Teardown takes no wait: the free wait would sleep. */
    const UINT sleeps = drain_sleeps;
    m.destroy_context = osvgpu_wddm_destroy_context(c);
    m.fault_trace = traced_value(L"GpuVaVirtualFaultTrace");
    m.notifier_trace = traced_value(L"GpuVaVirtualErrorNotifierTrace");
    m.gpget_trace = traced_value(L"GpuVaVirtualErrorGpGetTrace");
    CHECK(osvgpu_wddm_destroy_context(fresh) == STATUS_SUCCESS);
    osvgpu_wddm_release_process(d->process);
    m.destroy_process = osvgpu_wddm_destroy_process(&adapter, p);
    m.drain_sleeps = drain_sleeps - sleeps;
#if OSVGPU_INTERNAL_NVUMD_SUBMIT
    m.busy = adapter.busy_trace;
    m.first = adapter.packet_timings.records[0];
    m.timing_count = adapter.packet_timings.count;
    m.busy_exports = busy_exports - busy_exports0;
    m.timing_exports = timing_exports - timing_exports0;
    /* The last export is the adapter's record, with its clock anchors. */
    CHECK(!memcmp(exported_busy.events, adapter.busy_trace.events,
                  sizeof(exported_busy.events)) &&
          exported_busy.unmaps == adapter.busy_trace.unmaps &&
          exported_busy.first_time == adapter.busy_trace.first_time &&
          !memcmp(exported_timings.records, adapter.packet_timings.records,
                  sizeof(exported_timings.records)));
#endif
    adapter.system_memory_page = NULL;
    printf("virtual faults %s: first report after %llu ms: engine timeouts "
           "+%u, DMA faults +%u (fence %u); completed %lld reported %lld queue "
           "%lu accepting %lu state %lu; ResetEngine 0x%lx aborted %u, then "
           "accepting %lu state %lu; same context 0x%lx refusal %lu; after a "
           "new context 0x%lx refusal %lu; destroy context 0x%lx process 0x%lx "
           "sleeps %u; traces fault 0x%llx notifier 0x%llx gpget 0x%llx\n",
        fault_nvda ? (channel_error ? "NVDA channel error" : "NVDA GP_GET stuck") :
        channel_error ? "channel error" : junk ? "notifier junk" :
            "GP_GET stuck",
        m.first_report_100ns / 10000u, m.timeouts, m.faults, m.faulted_fence,
        m.completed, m.reported, m.queue, m.accepting, m.state,
        (ULONG)m.reset_status, m.aborted, m.accepting_after, m.state_after,
        (ULONG)m.same_context, m.refusal, (ULONG)m.same_after_new_context,
        m.refusal_after_new_context, (ULONG)m.destroy_context,
        (ULONG)m.destroy_process, m.drain_sleeps, m.fault_trace,
        m.notifier_trace, m.gpget_trace);
    return m;
}

/* What does not depend on the switch: the fence is not completed by the
 * report, the adapter waits for dxgkrnl's reset, which aborts the fence and
 * frees the channel, and nothing on the way out waits. */
static void fault_common(const fault_measure *m)
{
    CHECK(m->completed == 0 && m->reported == 0 && m->queue == 1 &&
          !m->accepting && m->state == OSVGPU_COMPLETION_TERMINAL &&
          m->reset_status == STATUS_SUCCESS && m->aborted == 200 &&
          m->accepting_after && m->state_after == OSVGPU_COMPLETION_POLLING &&
          m->same_context == STATUS_INVALID_PARAMETER &&
          m->destroy_context == STATUS_SUCCESS &&
          m->destroy_process == STATUS_SUCCESS && m->drain_sleeps == 0);
}

#if OSVGPU_INTERNAL_NVUMD_SUBMIT
/* Card #607: one stuck packet's timeline on the trace's one clock: accepted
 * and started at `began`, overdue at the first report, the watched page
 * unmapped and released while it is still the head, then the reset that
 * frees its channel, and the teardown. Nothing is busy at the teardown. */
static void fault_busy_timeline(const fault_measure *m)
{
    const osvgpu_busy_trace *b = &m->busy;
    const osvgpu_busy_event_record *e = b->events;
    const ULONGLONG overdue_at = m->began + m->first_report_100ns;
    printf("busy trace: unmaps %llu releases %llu first %llu at 0x%llx "
           "head fence %lu ordinal %lu origin %lu; overdue %lu at %llu; "
           "reset %lu free %lu; destroy context %lu process %lu close %lu; "
           "exports %lu/%lu\n",
        b->unmaps, b->releases, b->first_time, b->first_address,
        b->head_fence, b->head_ordinal, b->first_origin,
        e[OsBusyOverdue].count, e[OsBusyOverdue].first_time,
        e[OsBusyReset].count, e[OsBusyResetFree].count,
        e[OsBusyDestroyContext].count, e[OsBusyDestroyProcess].count,
        e[OsBusySpaceClose].count, m->busy_exports, m->timing_exports);
    CHECK(m->first.ordinal == 1 && m->first.fence_id == 200 &&
          m->first.accept_time == m->began && m->first.start_time == m->began &&
          m->first.start_ordinal == 1 && m->first.retire_time == 0 &&
          m->first.flags == 0 && m->first.mapping_ordinal >= 2 &&
          m->timing_count >= 2);
    CHECK(e[OsBusyOverdue].count == 1 && e[OsBusyOverdue].first_time == overdue_at &&
          e[OsBusyOverdue].detail == 200 && e[OsBusyOverdue].head_ordinal == 1);
    CHECK(b->unmaps == 1 && b->releases == 1 && b->first_time == m->busy_at &&
          b->first_time == overdue_at && b->last_time == m->busy_at &&
          b->first_address == OSVGPU_WATCH_VA_START && b->first_pages == 1 &&
          b->first_operation == OsGpuUnmap && b->head_fence == 200 &&
          b->head_ordinal == 1 && b->first_origin == OsBusyOriginLeaf &&
          b->first_vas == m->vas && b->watched_busy == 2 &&
          b->first_mapping_ordinal > m->first.mapping_ordinal);
    CHECK(e[OsBusyWatchedUnmap].count == 2 &&
          e[OsBusyWatchedUnmap].first_time == m->busy_at &&
          e[OsBusyWatchedUnmap].detail == OSVGPU_WATCH_VA_START &&
          e[OsBusyWatchedUnmap].aux == 1);
    CHECK(e[OsBusyReset].count == 1 && e[OsBusyReset].detail == 200 &&
          e[OsBusyReset].aux == 0 && e[OsBusyReset].first_time == m->busy_at &&
          e[OsBusyResetFree].count == 1 && e[OsBusyResetFree].detail == 200);
    CHECK(e[OsBusyDestroyContext].count == 2 &&
          e[OsBusyDestroyProcess].count == 1 && e[OsBusySpaceClose].count == 1 &&
          e[OsBusySpaceClose].head_ordinal == 0 &&
          e[OsBusySpaceFailed].count == 0 && e[OsBusySpaceForget].count == 0);
    /* The first busy unmap's own export, then DestroyContext twice and
     * DestroyProcess at least. */
    CHECK(m->busy_exports >= 4 && m->timing_exports == m->busy_exports);
}
#endif

static void virtual_faults(void)
{
    /* GP_GET stuck, nothing written: the 5 s head deadline, an engine
     * timeout, with or without the switch. */
    const fault_measure stuck = virtual_fault_measure(FALSE, FALSE);
    fault_common(&stuck);
#if OSVGPU_INTERNAL_NVUMD_SUBMIT
    fault_busy_timeline(&stuck);
#endif
    CHECK(stuck.first_report_100ns == 50000000ull && stuck.timeouts == 1 &&
          stuck.faults == 0);
    /* A copy probe's bytes in the page are no RC notification. */
    const fault_measure junk = virtual_fault_measure(FALSE, TRUE);
    fault_common(&junk);
    CHECK(junk.first_report_100ns == 50000000ull && junk.timeouts == 1 &&
          junk.faults == 0);
#if OSVGPU_TEST_EXPECT_VIRTUAL_FAULTS
    /* The faulted context is lost; the new one runs. */
    CHECK(stuck.refusal == OSVGPU_VIRTUAL_REFUSE_LOST &&
          stuck.same_after_new_context == STATUS_INVALID_PARAMETER &&
          stuck.refusal_after_new_context == OSVGPU_VIRTUAL_REFUSE_LOST);
    /* One head past the deadline, no error; the page's own bytes and the
     * head's GP_GET as the trace. */
    CHECK(stuck.fault_trace == 1 &&
          stuck.notifier_trace == (0xa5c39e71ull |
              (0x0f1e2d3cull & 0xffffu) << 32 | (0x0f1e2d3cull >> 16) << 48) &&
          stuck.gpget_trace == BIND_ENTRIES);
    CHECK(junk.fault_trace == 1 && junk.notifier_trace == 0xeeeeeeeeeeeeeeeeull);

    printf("virtual faults: channel error\n");
    const fault_measure error = virtual_fault_measure(TRUE, FALSE);
    fault_common(&error);
#if OSVGPU_INTERNAL_NVUMD_SUBMIT
    fault_busy_timeline(&error);
    CHECK(error.busy.events[OsBusyChannelError].count == 1 &&
          error.busy.events[OsBusyChannelError].detail == 200 &&
          error.busy.events[OsBusyChannelError].first_time ==
              error.began + error.first_report_100ns);
    CHECK(stuck.busy.events[OsBusyChannelError].count == 0);
#endif
    /* At the first tick, DMA_FAULTED for the packet's own fence. */
    CHECK(error.first_report_100ns == 100000u && error.faults == 1 &&
          error.timeouts == 0 && error.faulted_fence == 200);
    CHECK(error.refusal == OSVGPU_VIRTUAL_REFUSE_LOST &&
          error.refusal_after_new_context == OSVGPU_VIRTUAL_REFUSE_LOST &&
          error.fault_trace == (1ull << 32) &&
          error.notifier_trace == (69ull | 0xffffull << 48) &&
          error.gpget_trace == BIND_ENTRIES);
#if OSVGPU_TEST_EXPECT_NVUMD_SUBMIT
    /* Card #604 on the nvumd-probe switch set: NVIDIA's single-connection
     * list on a channel the host faults ends in a faulted fence at the first
     * tick, its context is lost, and a context made after the reset in the
     * same process runs the same list again. */
    printf("virtual faults: NVDA channel error\n");
    fault_nvda = TRUE;
    const fault_measure nvda = virtual_fault_measure(TRUE, FALSE);
    fault_common(&nvda);
    CHECK(nvda.first_report_100ns == 100000u && nvda.faults == 1 &&
          nvda.timeouts == 0 && nvda.faulted_fence == 200 &&
          nvda.refusal == OSVGPU_VIRTUAL_REFUSE_LOST &&
          nvda.refusal_after_new_context == OSVGPU_VIRTUAL_REFUSE_LOST &&
          nvda.fault_trace == (1ull << 32) &&
          nvda.notifier_trace == (69ull | 0xffffull << 48));
    /* Without the notifier: the 5 s deadline, as for any packet. */
    const fault_measure nvda_stuck = virtual_fault_measure(FALSE, FALSE);
    fault_common(&nvda_stuck);
    CHECK(nvda_stuck.first_report_100ns == 50000000ull &&
          nvda_stuck.timeouts == 1 && nvda_stuck.faults == 0 &&
          nvda_stuck.refusal_after_new_context == OSVGPU_VIRTUAL_REFUSE_LOST);
    fault_nvda = FALSE;
#endif
    printf("virtual faults cases passed\n");
#else
    /* Today: the context runs again once the channel is made again. */
    CHECK(stuck.refusal == OSVGPU_VIRTUAL_REFUSE_CHANNEL &&
          stuck.same_after_new_context == STATUS_SUCCESS);
    /* The notifier is not read: the same as GP_GET stuck. */
    const fault_measure error = virtual_fault_measure(TRUE, FALSE);
    fault_common(&error);
    CHECK(error.first_report_100ns == 50000000ull && error.timeouts == 1 &&
          error.faults == 0 && error.same_after_new_context == STATUS_SUCCESS);
#endif
}
