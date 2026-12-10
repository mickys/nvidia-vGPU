/* SPDX-License-Identifier: MIT */

#if OSVGPU_INTERNAL_GPUMMU
#include "c6_virtual_host.inc"
#ifdef OSVGPU_TEST_ALLOC_SCOPE
static struct { MDL mdl; PFN_NUMBER pfns[16384]; } scope_mdl[2];
static UINT scope_next_mdl;
static UCHAR scope_pages[2][64u << 20];
static PMDL scope_allocate_pages(ULONG bytes)
{
    CHECK(bytes == sizeof(scope_pages[0]) && scope_next_mdl < 2);
    UINT n = scope_next_mdl++;
    scope_mdl[n].mdl.ByteCount = bytes;
    scope_mdl[n].mdl.MappedSystemVa = scope_pages[n];
    for (ULONG i = 0; i < RTL_NUMBER_OF(scope_mdl[n].pfns); ++i)
        scope_mdl[n].pfns[i] = 0x10000 + n * 16384 + i;
    return &scope_mdl[n].mdl;
}
#define PsGetCurrentThreadId() ((HANDLE)1)
#define IoAllocateMdl(...) (ExitProcess(1), (PMDL)0)
#define MmProbeAndLockPages(...) ExitProcess(1)
#define IoFreeMdl(...) ExitProcess(1)
#define MmUnlockPages(...) ExitProcess(1)
#undef MmGetSystemAddressForMdlSafe
#define MmGetSystemAddressForMdlSafe(mdl, ...) ((mdl)->MappedSystemVa)
#define MmAllocatePagesForMdl(low, high, skip, bytes) scope_allocate_pages(bytes)
#define MmMapLockedPagesSpecifyCache(mdl, ...) ((mdl)->MappedSystemVa)
#define MmUnmapLockedPages(addr, m) CHECK((addr) == scope_pages[1] && (m) == &scope_mdl[1].mdl)
#define MmFreePagesFromMdl(m) CHECK((m) == &scope_mdl[1].mdl)
#undef ExFreePool
#define ExFreePool(p) CHECK((p) == &scope_mdl[1].mdl)
#endif
/* The registry traces of the virtual submission cases, as last written. */
static struct { PCWSTR name; ULONGLONG value; } host_traces[128];
static ULONG host_trace_count;
#endif
/* What the textured Render path recorded last about a BC3 draw (card #195). */
static ULONGLONG bc3_traced_va;
static ULONG bc3_traced_tic[8], bc3_traces;
/* And about a draw of a BC1_UNORM_SRGB view in pixel slot 0 (card #260). */
static ULONGLONG bc1_traced_va;
static ULONG bc1_traces;
static void osvgpu_wddm_record_qword(PCWSTR name,ULONGLONG value)
{
    if (!wcscmp(name, L"Bc1DrawSourceVaTrace")) {
        bc1_traced_va = value;
        ++bc1_traces;
    }
    if (!wcscmp(name, L"Bc3DrawSourceVaTrace")) {
        bc3_traced_va = value;
        ++bc3_traces;
    }
#if OSVGPU_INTERNAL_GPUMMU
    if (virtual_host) {
        /* The miniport's writer drops a value above PASSIVE_LEVEL, which a
         * fast mutex and a spin lock both are. */
#if defined(OSVGPU_TRACE_FIXTURE) || defined(OSVGPU_TEST_ALLOC_SCOPE) || defined(OSVGPU_TEST_CHURN)
        if (mutex_depth || locks)
            return;
#endif
        CHECK(!mutex_depth && !locks);
        ULONG i = 0;
        while (i < host_trace_count && wcscmp(host_traces[i].name, name))
            ++i;
        CHECK(i < RTL_NUMBER_OF(host_traces));
        host_traces[i].name = name;
        host_traces[i].value = value;
        host_trace_count += i == host_trace_count;
    }
#endif
    UNREFERENCED_PARAMETER(name); UNREFERENCED_PARAMETER(value);
}
static void osvgpu_wddm_queue_graphics_snapshot(osvgpu_wddm_adapter *adapter)
{ UNREFERENCED_PARAMETER(adapter); }
static void osvgpu_wddm_queue_graphics_timeout_snapshot(osvgpu_wddm_adapter *adapter,
    ULONG polls,ULONG sema,ULONG gpget,ULONG expected,ULONG count)
{
    CHECK(locks && polls && count && adapter->graphics_queue_count <= 2);
    (void)sema; (void)gpget; (void)expected;
    breadcrumbs[0]=adapter->graphics_last_accepted_packet;
    breadcrumbs[1]=adapter->graphics_last_published_packet;
    breadcrumbs[2]=adapter->graphics_last_completed_packet;
    ++timeout_events;
}
static BOOLEAN osvgpu_wddm_report_completed_fence(PVOID context);
static NTSTATUS APIENTRY synchronize(HANDLE h,PKSYNCHRONIZE_ROUTINE callback,PVOID context,
    ULONG message,PBOOLEAN ran)
{
    CHECK(!h && !locks && !message);
    ++sync_calls;
    if (callback != osvgpu_wddm_report_completed_fence && before_fault_sync) {
        void (*hook)(void) = before_fault_sync;
        before_fault_sync = NULL;
        hook();
    }
    if (callback == osvgpu_wddm_report_completed_fence ? fail_notify : fail_fault)
        return STATUS_UNSUCCESSFUL;
    *ran=callback(context);
    return STATUS_SUCCESS;
}
static UINT scheduler_matrix_last_fence = 67;

static VOID APIENTRY notify(HANDLE h,DXGKARGCB_NOTIFY_INTERRUPT_DATA *data)
{
    CHECK(!h && !locks);
    if (data->InterruptType == DXGK_INTERRUPT_DMA_COMPLETED) {
        ++notifications;
        notified_fence=data->DmaCompleted.SubmissionFenceId;
        if (scheduler_matrix) {
            CHECK(notified_fence >= 63 && notified_fence <= scheduler_matrix_last_fence);
            const UINT bit = 1u << (notified_fence - 63);
            CHECK(!(reported_in_case & bit));
            reported_in_case |= bit;
        }
    } else if (data->InterruptType == DXGK_INTERRUPT_GPU_ENGINE_TIMEOUT) {
        ++timeouts;
    } else {
        CHECK(data->InterruptType==DXGK_INTERRUPT_DMA_FAULTED);
        ++fault_notifications;
        faulted_fence=data->DmaFaulted.FaultedFenceId;
    }
}
static BOOLEAN APIENTRY queue_dpc(HANDLE h)
{ CHECK(!h); return TRUE; }
static NTSTATUS osvgpu_wddm_finish_preemption(osvgpu_wddm_adapter *adapter)
{ CHECK(adapter && !locks); return STATUS_SUCCESS; }

static NTSTATUS osvgpu_wddm_prepare_texture_backing(osvgpu_wddm_adapter *adapter)
{
    CHECK(adapter->texture_backing);
    return adapter->texture_backing_status;
}

#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
static NTSTATUS osvgpu_wddm_prepare_internal_backing(osvgpu_wddm_adapter *adapter,
    SIZE_T bytes, osvgpu_wddm_allocation **backing, NTSTATUS *status)
{
    CHECK(backing == &adapter->resolve_backing && *backing &&
        bytes == sizeof(struct osvgpu_rgba8_4x_resolve_storage));
    return *status;
}
#endif

enum { STAGE_OK, STAGE_NO_MDL, STAGE_SHORT_MDL, STAGE_NO_SYSTEM_VA };
static NTSTATUS osvgpu_wddm_setup_graphics_channel(osvgpu_wddm_adapter *a)
{
    if (scheduler_matrix) {
        CHECK(!locks && a->graphics_stage >= 7);
        ++channel_setups;
        a->graphics_stage = 12;
        a->graphics_work_token = 1;
        return STATUS_SUCCESS;
    }
    if (!a) return STATUS_INVALID_PARAMETER;
    a->graphics_stage = 12;
    return STATUS_SUCCESS;
}

static UCHAR compute_mock_pages[6][PAGE_SIZE];
static UCHAR compute_mock_message[PAGE_SIZE];
static ULONG compute_mock_page_count, compute_mock_calls;
static ULONG compute_mock_fail_at, compute_mock_reject_at, compute_mock_bad_va_at;
static BOOLEAN compute_mock_enabled;
/* The setup being replayed is the screen capture channel's (card #324). */
static BOOLEAN capture_mock, capture_probe_mock;
#if OSVGPU_INTERNAL_SCREEN_CAPTURE && OSVGPU_INTERNAL_CAPTURE_SETUP_PROBE
static BOOLEAN capture_escape_mock, capture_privileged;
static KPROCESSOR_MODE capture_mode;
static BOOLEAN capture_privilege(LUID luid, KPROCESSOR_MODE mode)
{
    CHECK(luid.LowPart == SE_TCB_PRIVILEGE && !luid.HighPart && mode == UserMode);
    return capture_privileged;
}
#endif

static PVOID osvgpu_wddm_alloc_page(void)
{
#if OSVGPU_INTERNAL_GPUMMU
    if (virtual_host)
        return host_alloc_page();
#endif
    CHECK(compute_mock_page_count < RTL_NUMBER_OF(compute_mock_pages));
    PVOID page = compute_mock_pages[compute_mock_page_count++];
    memset(page, 0, PAGE_SIZE);
    return page;
}

static PHYSICAL_ADDRESS compute_mock_physical_address(PVOID address)
{
#if OSVGPU_INTERNAL_GPUMMU
    if (virtual_host)
        return (PHYSICAL_ADDRESS){.QuadPart = (LONGLONG)(HOST_PAGE_FRAME +
            ((PUCHAR)address - host_pages[0]) / PAGE_SIZE) * PAGE_SIZE};
#endif
    UNREFERENCED_PARAMETER(address);
    return (PHYSICAL_ADDRESS){.QuadPart = 0x12345000u +
        (ULONGLONG)compute_mock_page_count * PAGE_SIZE};
}
#undef MmGetPhysicalAddress
#define MmGetPhysicalAddress compute_mock_physical_address

static ULONG osvgpu_wddm_next_rpc_sequence(osvgpu_wddm_adapter *a)
{ return ++a->rpc_sequence; }

static ULONG compute_mock_u32(const UCHAR *p)
{
    ULONG value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static ULONGLONG compute_mock_u64(const UCHAR *p)
{
    ULONGLONG value;
    memcpy(&value, p, sizeof(value));
    return value;
}

/* tests/host/test_wddm_rpc_failure.c runs the miniport's record of a poisoning
 * outside the exchange; here the channel only has to end poisoned. */
static void osvgpu_wddm_poison_rpc(osvgpu_wddm_adapter *a, ULONG step,
    ULONG function, ULONG length, ULONG sequence)
{
    (void)step; (void)function; (void)length; (void)sequence;
    a->rpc_poisoned = TRUE;
}

static NTSTATUS osvgpu_wddm_rpc_exchange(osvgpu_wddm_adapter *a,
    ULONG function, ULONG length, ULONG sequence)
{
    static const ULONG expected[] = {
        OSVGPU_FN_ALLOC_MEMORY, OSVGPU_FN_ALLOC_MEMORY,
        OSVGPU_FN_ALLOC_VIRTMEM, OSVGPU_FN_MAP_MEMORY_DMA,
        OSVGPU_FN_ALLOC_MEMORY, OSVGPU_FN_ALLOC_VIRTMEM,
        OSVGPU_FN_MAP_MEMORY_DMA, OSVGPU_FN_ALLOC_CHANNEL_DMA,
        OSVGPU_FN_CTRL_GPFIFO_SCHEDULE,
        OSVGPU_FN_CTRL_GET_WORK_SUBMIT_TOKEN, OSVGPU_FN_ALLOC_OBJECT,
        OSVGPU_FN_FREE, OSVGPU_FN_ALLOC_CHANNEL_DMA,
        OSVGPU_FN_CTRL_GPFIFO_SCHEDULE, OSVGPU_FN_CTRL_GET_WORK_SUBMIT_TOKEN,
        OSVGPU_FN_ALLOC_OBJECT,
        OSVGPU_FN_FREE, OSVGPU_FN_ALLOC_CHANNEL_DMA,
        OSVGPU_FN_CTRL_GPFIFO_SCHEDULE, OSVGPU_FN_CTRL_GET_WORK_SUBMIT_TOKEN,
        OSVGPU_FN_ALLOC_OBJECT,
    };
    /* The handles the setup must send. The capture channel's are written out
     * here as numbers, apart from the header the driver takes them from. */
    const ULONG userd_handle = capture_mock ? 0xc1de0003u : OSVGPU_INTERNAL_SPIRV_COMPUTE ?
        OSVGPU_COMPUTE_USERD_H_MEMORY : OSVGPU_COMPUTE_LEGACY_USERD_H_MEMORY;
    const ULONG gpfifo_handle = capture_mock ? 0xc1de0004u : OSVGPU_INTERNAL_SPIRV_COMPUTE ?
        OSVGPU_COMPUTE_GPFIFO_H_MEMORY : 0xc1d30021u;
    const ULONG push_handle = capture_mock ? 0xc1de0005u : OSVGPU_INTERNAL_SPIRV_COMPUTE ?
        OSVGPU_COMPUTE_PUSH_H_MEMORY : 0xc1d30022u;
    const ULONG channel_handle = capture_mock ? 0xc1de0001u : OSVGPU_COMPUTE_CHANNEL_H_OBJECT;
    const ULONG class_handle = capture_mock ? 0xc1de0002u : OSVGPU_COMPUTE_CLASS_H_OBJECT;
    const ULONG gpfifo_virtual = capture_mock ? 0xc1de0006u :
        OSVGPU_COMPUTE_GPFIFO_VIRT_H_MEMORY;
    const ULONG push_virtual = capture_mock ? 0xc1de0007u : OSVGPU_COMPUTE_PUSH_VIRT_H_MEMORY;
#if OSVGPU_INTERNAL_GPUMMU
    if (virtual_host)
        return host_exchange(a, function, length, sequence);
#endif
    if (scheduler_matrix) {
        const UCHAR *payload = (const UCHAR *)a->message_page + OSVGPU_RPC_HEADER_BYTES;
        CHECK(!locks && compute_mock_u32((const UCHAR *)a->message_page + 24) == sequence);
        if (function == OSVGPU_FN_FREE) {
            const BOOLEAN d16 = a->d16_active_source != NULL;
            CHECK(length == OSVGPU_FREE_MESSAGE &&
                compute_mock_u32(payload + 4) == (d16 ? OSVGPU_CE_TSG_H_OBJECT : OSVGPU_TSG_H_OBJECT) &&
                compute_mock_u32(payload + 8) == (d16 ? OSVGPU_CE_CHANNEL_H_OBJECT :
                    (scheduler_compute ? OSVGPU_COMPUTE_CHANNEL_H_OBJECT : OSVGPU_CHANNEL_H_OBJECT)));
            ++host_frees;
            return fail_host_free ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS;
        }
        CHECK(scheduler_compute && a->graphics_restore_compute);
        switch (a->shared_compute.stage) {
        case 5: CHECK(function == OSVGPU_FN_ALLOC_CHANNEL_DMA); break;
        case 6: CHECK(function == OSVGPU_FN_CTRL_GPFIFO_SCHEDULE); break;
        case 7: {
            CHECK(function == OSVGPU_FN_CTRL_GET_WORK_SUBMIT_TOKEN);
            const ULONG token = 1;
            memcpy((PUCHAR)a->message_page + 0x28, &token, sizeof(token));
            break;
        }
        case 8: CHECK(function == OSVGPU_FN_ALLOC_OBJECT); break;
        default: CHECK(FALSE);
        }
        return STATUS_SUCCESS;
    }
    if (!compute_mock_enabled) return STATUS_DEVICE_NOT_READY;
    CHECK(compute_mock_calls < RTL_NUMBER_OF(expected));
    CHECK(function == expected[compute_mock_calls]);
    CHECK(compute_mock_u32((const UCHAR *)a->message_page + 24) == sequence);
    ++compute_mock_calls;
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
    if (capture_probe_mock) {
        UINT refs = 1;
#if OSVGPU_INTERNAL_CAPTURE_SETUP_PROBE
        refs += capture_escape_mock;
        if (capture_escape_mock) {
            osvgpu_capture_probe_result *result = a->capture_result;
            CHECK(a->capture_rpc_thread == PsGetCurrentThread() && result &&
                result->rpc_count < OSVGPU_CAPTURE_PROBE_RPC_COUNT);
            const ULONG index = result->rpc_count++;
            result->rpc[index].function = function;
            result->rpc[index].sequence = sequence;
            result->rpc[index].sampled = TRUE;
            if (compute_mock_reject_at == compute_mock_calls)
                result->rpc[index].header[4] = 0x1234;
        }
#endif
        CHECK(mutex_depth == 1 && !locks && capture_refs == refs && critical_depth == refs);
        if (function == OSVGPU_FN_FREE) {
            const UCHAR *payload = (const UCHAR *)a->message_page + OSVGPU_RPC_HEADER_BYTES;
            CHECK(length == OSVGPU_FREE_MESSAGE && compute_mock_u32(payload) == 0xc1d00001u &&
                compute_mock_u32(payload + 4) == OSVGPU_TSG_H_OBJECT &&
                compute_mock_u32(payload + 8) == channel_handle);
            memset(a->capture_compute.userd_page, 0x5a, PAGE_SIZE);
            memset(a->capture_compute.gpfifo_page, 0x5a, PAGE_SIZE);
            memset(a->capture_compute.push_page, 0x5a, PAGE_SIZE);
        }
    }
#else
    CHECK(!capture_probe_mock);
#endif
    if (compute_mock_fail_at == compute_mock_calls) {
        a->rpc_poisoned = TRUE;
        return STATUS_UNSUCCESSFUL;
    }
    if (compute_mock_reject_at == compute_mock_calls)
        return STATUS_UNSUCCESSFUL; /* definitive host rejection, no transport poison */
    const UCHAR *payload = (const UCHAR *)a->message_page +
        OSVGPU_RPC_HEADER_BYTES;
    switch (function) {
    case OSVGPU_FN_ALLOC_MEMORY:
        CHECK(length == OSVGPU_ALLOC_MEMORY_MESSAGE);
        CHECK(compute_mock_u32(payload + 8) ==
            (compute_mock_calls == 1 ? userd_handle :
             compute_mock_calls == 2 ? gpfifo_handle : push_handle));
        break;
    case OSVGPU_FN_ALLOC_VIRTMEM: {
        CHECK(length == OSVGPU_VIRTMEM_MESSAGE);
        ULONG handle = compute_mock_u32(payload + 12);
        CHECK(handle == (compute_mock_calls == 3 ? gpfifo_virtual : push_virtual));
        ULONGLONG gpu_va = compute_mock_calls == 3 ?
            0x2200000000ull : 0x2200001000ull;
        if (compute_mock_bad_va_at == compute_mock_calls) gpu_va = 1;
        memcpy((UCHAR *)a->message_page + OSVGPU_RPC_HEADER_BYTES + 0x40,
               &gpu_va, sizeof(gpu_va));
        break;
    }
    case OSVGPU_FN_MAP_MEMORY_DMA:
        CHECK(length == OSVGPU_MAP_DMA_MESSAGE);
        CHECK(compute_mock_u32(payload + 8) ==
            (compute_mock_calls == 4 ? gpfifo_virtual : push_virtual));
        CHECK(compute_mock_u32(payload + 12) ==
            (compute_mock_calls == 4 ? gpfifo_handle : push_handle));
        CHECK(compute_mock_u64(payload + 0x28) ==
            (compute_mock_calls == 4 ? 0x2200000000ull : 0x2200001000ull));
        break;
    case OSVGPU_FN_FREE:
        CHECK(!locks && length == OSVGPU_FREE_MESSAGE &&
              compute_mock_u32(payload + 8) == channel_handle);
        break;
    case OSVGPU_FN_ALLOC_CHANNEL_DMA:
        CHECK(length == OSVGPU_CHANNEL_MESSAGE);
        CHECK(compute_mock_u32(payload + 4) == OSVGPU_TSG_H_OBJECT &&
            compute_mock_u32(payload + 8) == channel_handle &&
            compute_mock_u32(payload + 12) == OSVGPU_AMPERE_CHANNEL_GPFIFO_A &&
            compute_mock_u64(payload + 0x20) == 0x2200000000ull &&
            compute_mock_u32(payload + 0x30) == OSVGPU_CTXSHARE_H_OBJECT &&
            compute_mock_u32(payload + 0x38) == userd_handle &&
            compute_mock_u32(payload + 0x48) == OSVGPU_ENGINE_TYPE_GRAPHICS);
        break;
    case OSVGPU_FN_CTRL_GPFIFO_SCHEDULE:
        CHECK(length == OSVGPU_SCHEDULE_MESSAGE &&
            compute_mock_u32(payload + 4) == channel_handle &&
            compute_mock_u32(payload + 8) == OSVGPU_CTRL_CMD_GPFIFO_SCHEDULE &&
            payload[12] == 1);
        break;
    case OSVGPU_FN_CTRL_GET_WORK_SUBMIT_TOKEN:
        CHECK(length == OSVGPU_TOKEN_MESSAGE &&
            compute_mock_u32(payload + 4) == channel_handle);
        *(volatile ULONG *)((UCHAR *)a->message_page + 0x28) = 0x5au;
        break;
    case OSVGPU_FN_ALLOC_OBJECT:
        CHECK(length == OSVGPU_ALLOC_OBJECT_MESSAGE &&
            compute_mock_u32(payload + 4) == channel_handle &&
            compute_mock_u32(payload + 8) == class_handle &&
            compute_mock_u32(payload + 12) == OSVGPU_ADA_COMPUTE_A &&
            compute_mock_u32(payload + 16) == 0);
        break;
    default:
        CHECK(FALSE);
    }
    return STATUS_SUCCESS;
}

#if OSVGPU_INTERNAL_NVUMD_SUBMIT
static const osvgpu_wddm_adapter *expected_export_adapter;
static ULONG mapping_exports, fence_exports, watched_exports, binding_exports;
/* Card #607: the last busy-unmap and packet-timing exports, and their count. */
static ULONG busy_exports, timing_exports;
static osvgpu_busy_trace exported_busy;
static osvgpu_packet_timings exported_timings;
#endif
#if OSVGPU_DIAGNOSTIC_NVESC_DISCOVER
/* The card #607 discovery logs, as last written. */
static osvgpu_nvesc_discovered_log exported_discovered;
static osvgpu_nvesc_refused_log exported_refused;
static ULONG discovered_exports, refused_exports;
#endif
static void osvgpu_wddm_record_binary(PWSTR name, const void *data, ULONG bytes)
{
#if OSVGPU_INTERNAL_NVUMD_SUBMIT
    if (!wcscmp(name, L"GpuVaMappingHistoryTrace")) {
        CHECK(bytes == 14352 && !locks && !mutex_depth);
        CHECK(((const osvgpu_mapping_history *)data)->version == 2 &&
              ((const osvgpu_mapping_history *)data)->record_bytes == 56);
        ++mapping_exports;
    }
    if (!wcscmp(name, L"GpuVaWatchedMappingTrace")) {
        const osvgpu_mapping_history *watched = data;
        CHECK(bytes == sizeof(*watched) && !locks && !mutex_depth);
        CHECK(watched->version == 2 && watched->record_bytes == sizeof(watched->records[0]));
        if (expected_export_adapter) {
            CHECK(bytes == 14352 && watched->count == 3);
            CHECK(!memcmp(watched->records, expected_export_adapter->watched_mappings.records,
                          sizeof(watched->records)));
        }
        ++watched_exports;
    }
    if (!wcscmp(name, L"GpuVaChannelBindingTrace")) {
        const osvgpu_binding_history *bindings = data;
        CHECK(bytes == sizeof(*bindings) && !locks && !mutex_depth);
        CHECK(bindings->version == 2 && bindings->record_bytes == sizeof(bindings->records[0]));
        if (expected_export_adapter) {
            CHECK(bytes == 8208 && bindings->count >= 1);
            CHECK(!memcmp(bindings->records, expected_export_adapter->channel_bindings.records,
                          sizeof(bindings->records)));
        }
        ++binding_exports;
    }
    if (!wcscmp(name, L"GpuVaUnmapWhileBusyTrace")) {
        const osvgpu_busy_trace *busy = data;
        CHECK(bytes == 432 && bytes == sizeof(*busy) && !locks && !mutex_depth);
        CHECK(busy->version == 1 && busy->record_bytes == 32 &&
              busy->anchor_time == now && busy->anchor_utc != 0);
        memcpy(&exported_busy, busy, sizeof(exported_busy));
        ++busy_exports;
    }
    if (!wcscmp(name, L"GpuVaPacketTimingTrace")) {
        const osvgpu_packet_timings *timings = data;
        CHECK(bytes == 800 && bytes == sizeof(*timings) && !locks && !mutex_depth);
        CHECK(timings->version == 1 && timings->record_bytes == 48 &&
              timings->anchor_time == now && timings->anchor_utc != 0);
        memcpy(&exported_timings, timings, sizeof(exported_timings));
        ++timing_exports;
    }
    if (!wcscmp(name, L"GpuVaFenceHistoryTrace")) {
        CHECK(bytes == 12304 && !locks && !mutex_depth);
        CHECK(((const osvgpu_submit_history *)data)->version == 2 &&
              ((const osvgpu_submit_history *)data)->record_bytes == 48);
        ++fence_exports;
    }
#endif
#if OSVGPU_DIAGNOSTIC_NVESC_DISCOVER
    if (!wcscmp(name, L"NvUmdDiscoveredRmControlsTrace")) {
        CHECK(bytes == sizeof(exported_discovered) && !locks && !mutex_depth);
        memcpy(&exported_discovered, data, bytes);
        ++discovered_exports;
    }
    if (!wcscmp(name, L"NvUmdRefusedEscapesTrace")) {
        CHECK(bytes == sizeof(exported_refused) && !locks && !mutex_depth);
        memcpy(&exported_refused, data, bytes);
        ++refused_exports;
    }
#endif
    if (!wcscmp(name, L"Bc3DrawTicTrace") && bytes == sizeof(bc3_traced_tic))
        memcpy(bc3_traced_tic, data, bytes);
}
static NTSTATUS osvgpu_wddm_mode_result(ULONG op, NTSTATUS status)
{ (void)op; return status; }
static NTSTATUS twod_status;
static NTSTATUS osvgpu_wddm_setup_twod(osvgpu_wddm_adapter *a)
{ CHECK(a && !locks); return twod_status; }
#if !OSVGPU_DIAGNOSTIC_NVESC_DISCOVER
#define __try
#define __except(x) if (0)
#endif
#undef GetExceptionCode
#define GetExceptionCode() STATUS_UNSUCCESSFUL
#undef PsGetCurrentProcessId
#define PsGetCurrentProcessId() ((HANDLE)0)
#undef PsGetCurrentThreadId
#define PsGetCurrentThreadId() ((HANDLE)0)
static void osvgpu_wddm_record_qai(ULONG sequence, PCWSTR name, ULONGLONG value)
{
    (void)sequence;
    (void)name;
    (void)value;
}
#if (OSVGPU_INTERNAL_PROCESS_COMPUTE && OSVGPU_INTERNAL_SPIRV_COMPUTE) || OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
static PEPROCESS binding_caller;
static KPROCESSOR_MODE binding_mode = UserMode;
static UINT binding_references;
#undef ExGetPreviousMode
#define ExGetPreviousMode() binding_mode
#undef PsGetCurrentProcess
#define PsGetCurrentProcess() binding_caller
#define PsInitialSystemProcess ((PEPROCESS)(ULONG_PTR)1)
#define PsGetProcessId(process) ((HANDLE)(process))
#undef ObReferenceObject
#define ObReferenceObject(process) do { CHECK((process) == binding_caller); ++binding_references; } while (0)
#endif
#if OSVGPU_INTERNAL_GPUMMU
static ULONG osvgpu_wddm_reserve_resource_handle(
    osvgpu_wddm_resource_handles *handles);
static VOID osvgpu_wddm_release_resource_handle(
    osvgpu_wddm_resource_handles *handles, ULONG suffix);
#endif
#if OSVGPU_INTERNAL_SCREEN_CAPTURE && OSVGPU_INTERNAL_CAPTURE_SETUP_PROBE
#undef ExGetPreviousMode
#if OSVGPU_INTERNAL_PROCESS_COMPUTE && OSVGPU_INTERNAL_SPIRV_COMPUTE
#define ExGetPreviousMode() (capture_escape_mock ? capture_mode : binding_mode)
#else
#define ExGetPreviousMode() capture_mode
#endif
#undef SeSinglePrivilegeCheck
#define SeSinglePrivilegeCheck capture_privilege
#undef RtlCompareMemory
#define RtlCompareMemory(a, b, size) (memcmp((a), (b), (size)) ? 0u : (size))
#endif
#if OSVGPU_DIAGNOSTIC_NVESC_DISCOVER || OSVGPU_INTERNAL_NV_MGMT_ESCAPES
#ifndef ExGetPreviousMode
#define OSVGPU_TEST_NVUMD_CALLER_MODE 1
static KPROCESSOR_MODE nvumd_caller_mode = UserMode;
#define ExGetPreviousMode() nvumd_caller_mode
#endif
#endif
#if OSVGPU_DIAGNOSTIC_NVESC_DISCOVER
/* Probe the registered user range and inject faults into the real SEH handler. */
#undef MM_HIGHEST_USER_ADDRESS
#define MM_HIGHEST_USER_ADDRESS ((PVOID)(ULONG_PTR)0x7ffffffeffffull)
static UCHAR *nvumd_user;          /* the registered user buffer */
static SIZE_T nvumd_user_bytes;
static ULONG nvumd_user_fault;     /* 1: the read faults, 2: the write */
static ULONG nvumd_user_reads, nvumd_user_writes;
__declspec(dllimport) void __stdcall RaiseException(ULONG, ULONG, ULONG, const ULONG_PTR *);
static void replay_nvumd_probe(const volatile VOID *user, SIZE_T bytes, ULONG alignment,
                               BOOLEAN to_user)
{
    CHECK(!locks && !mutex_depth && bytes != 0 && bytes <= OSVGPU_NVESC_RM_PTR_PARAMS_MAX);
    CHECK(alignment == 1 && nvumd_user && user == nvumd_user && bytes == nvumd_user_bytes);
    if (to_user)
        ++nvumd_user_writes;
    else
        ++nvumd_user_reads;
    if (nvumd_user_fault == (to_user ? 2u : 1u))
        RaiseException(STATUS_ACCESS_VIOLATION, 0, 0, NULL);
}
#define ProbeForRead(p,n,a) replay_nvumd_probe(p,n,a,FALSE)
static MDL nvumd_mdl;
static PMDL replay_nvumd_mdl(VOID *user, ULONG bytes)
{
    CHECK(user == nvumd_user && bytes == nvumd_user_bytes);
    return &nvumd_mdl;
}
#define IoAllocateMdl(p,n,s,q,i) replay_nvumd_mdl(p,n)
#define MmProbeAndLockPages(m,mde,op) do { CHECK((m) == &nvumd_mdl && (mde) == UserMode && (op) == IoWriteAccess); replay_nvumd_probe(nvumd_user,nvumd_user_bytes,1,TRUE); } while (0)
#undef MmGetSystemAddressForMdlSafe
#define MmGetSystemAddressForMdlSafe(m,p) ((m) == &nvumd_mdl ? nvumd_user : NULL)
#define MmUnlockPages(m) CHECK((m) == &nvumd_mdl)
#define IoFreeMdl(m) CHECK((m) == &nvumd_mdl)
#endif
static KDEFERRED_ROUTINE osvgpu_wddm_completion_kick_dpc;
#if OSVGPU_INTERNAL_GPUMMU
#define MmFreeContiguousMemory host_free_page
#ifndef OSVGPU_TEST_CHURN
/* A virtual channel has no compute aliases. */
static NTSTATUS osvgpu_wddm_drop_compute_alias(osvgpu_wddm_adapter *a,
    osvgpu_wddm_allocation *allocation)
{
#ifdef OSVGPU_TEST_ALLOC_SCOPE
    if (allocation->nvumd) return STATUS_SUCCESS;
#endif
    (void)a; (void)allocation; CHECK(FALSE); return STATUS_UNSUCCESSFUL;
}
static void osvgpu_wddm_detach_compute_owner(osvgpu_wddm_allocation *allocation)
{
#ifdef OSVGPU_TEST_ALLOC_SCOPE
    if (allocation->nvumd) return;
#endif
    (void)allocation; CHECK(FALSE);
}
#endif
#endif
/* The replay does not check the tag record (card #255). */
#if OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG
static void osvgpu_wddm_va_tags_note(osvgpu_wddm_adapter *adapter, ULONGLONG last_use)
{
    (void)adapter;
    (void)last_use;
}
#endif

static void osvgpu_wddm_escape_unlock(osvgpu_wddm_adapter *adapter)
{
    ExReleaseFastMutex(&adapter->escape_mutex);
}
