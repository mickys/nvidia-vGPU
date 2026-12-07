/* SPDX-License-Identifier: MIT */
/* Opt-in C6 replay using the current extracted Render, Patch and Submit bodies. */
#include <ntddk.h>
#include <dispmprt.h>
#include "osvgpu/rpc_poll.h"
#include "osvgpu/draw.h"
#include "osvgpu/spirv_graphics.h"
#include "osvgpu/wddm_compute_general.h"
#include "osvgpu/wddm_compute_store_profile.h"
#include "osvgpu/escape.h"
#include "osvgpu/wire.h"
#include "osvgpu/texture.h"
#include "../src/osvgpu_rgba8_4x_resolve.h"
#include "../src/osvgpu_tessellation_draw.h"

__declspec(dllimport) void __stdcall ExitProcess(unsigned int);
int __cdecl printf(const char *, ...);
int __cdecl puts(const char *);
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); ExitProcess(1); } } while (0)
#if OSVGPU_INTERNAL_GPUMMU
#include "../src/kmd/osvgpu_wddm_gpuva.inc"
#endif
#include "c6-types.inc"

static UINT locks, allocations, frees, doorbells, deletions, notifications, rearms;
static BOOLEAN fail_notify, fail_fault, scheduler_matrix;
static UINT fault_notifications, timeouts, host_frees, channel_setups;
static UINT reported_in_case;
static BOOLEAN scheduler_compute;
static BOOLEAN fail_host_free;
static void (*before_fault_sync)(void);
static ULONGLONG now;
static volatile LONG osvgpu_wddm_engine_status_call_count;
static UINT sync_calls, notified_fence, faulted_fence;
static LONG64 breadcrumbs[3];
static ULONG timeout_events;
static UCHAR pool[128][32768];
static void *allocate_pool(SIZE_T bytes)
{
    CHECK(allocations < RTL_NUMBER_OF(pool) && bytes <= sizeof(pool[0]) && !locks);
    memset(pool[allocations],0,bytes);
    return pool[allocations++];
}
#define ExAllocatePool2(flags,bytes,tag) allocate_pool(bytes)
#define ExFreePoolWithTag(p,tag) do { CHECK(p && !locks); ++frees; } while (0)
#undef ExAcquireFastMutex
#undef ExReleaseFastMutex
static UINT mutex_depth;
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
/* Deterministic rundown model: an explicit callback completes the held
 * reference while the closing path is waiting. */
static UINT capture_refs, critical_depth;
static BOOLEAN rundown_closed, drain_signaled;
static void (*complete_capture_ref)(void);
static void mock_wait_rundown(void)
{
    CHECK(!mutex_depth && !rundown_closed && !drain_signaled);
    rundown_closed = TRUE;
    if (complete_capture_ref)
        complete_capture_ref();
    CHECK(!capture_refs);
}
static BOOLEAN mock_acquire_rundown(void)
{
    if (rundown_closed) return FALSE;
    ++capture_refs;
    return TRUE;
}
#undef KeEnterCriticalRegion
#undef KeLeaveCriticalRegion
#undef ExAcquireRundownProtection
#undef ExReleaseRundownProtection
#undef ExWaitForRundownProtectionRelease
#undef KeSetEvent
#undef KeWaitForSingleObject
#undef PsGetCurrentThread
#define KeEnterCriticalRegion() ((void)++critical_depth)
#define KeLeaveCriticalRegion() CHECK(critical_depth-- != 0)
#define ExAcquireRundownProtection(ref) ((void)(ref), mock_acquire_rundown())
#define ExReleaseRundownProtection(ref) do { (void)(ref); CHECK(capture_refs-- != 0); } while (0)
#define ExWaitForRundownProtectionRelease(ref) ((void)(ref), mock_wait_rundown())
#define KeSetEvent(event, increment, wait) do { (void)(event); CHECK(!capture_refs); drain_signaled = TRUE; } while (0)
#define KeWaitForSingleObject(event, reason, mode, alert, timeout) do { (void)(event); CHECK(drain_signaled); } while (0)
#define PsGetCurrentThread() ((PVOID)&capture_refs)
#endif
#define ExAcquireFastMutex(lock) ((void)(lock), (void)++mutex_depth)
#define ExReleaseFastMutex(lock) \
    do { (void)(lock); CHECK(mutex_depth-- != 0); } while (0)
/* wddm.c's release, which also writes a waiting failure record
 * (tests/host/test_wddm_rpc_failure.c runs that). */
#define osvgpu_wddm_escape_unlock(adapter) \
    ExReleaseFastMutex(&(adapter)->escape_mutex)
#undef KeAcquireSpinLock
#undef KeReleaseSpinLock
#define KeAcquireSpinLock(lock,old) do { CHECK(lock && !locks); *(old)=0; ++locks; } while (0)
#define KeReleaseSpinLock(lock,old) do { CHECK(lock && locks==1 && !(old)); --locks; } while (0)
#define ExSetTimer(timer,due,period,params) (++rearms, TRUE)
#define ExDeleteTimer(timer,cancel,wait,params) (++deletions, TRUE)
/* The completion DPC is run by hand; stalls advance the mock clock. */
static UINT kicks, stalls, finish_after_stalls;
static PKDPC kicked;
static BOOLEAN queue_kick(PKDPC dpc, PVOID first, PVOID second)
{
    CHECK(locks == 1 && !first && !second);
    kicked = dpc;
    ++kicks;
    return TRUE;
}
#undef KeInsertQueueDpc
#define KeInsertQueueDpc queue_kick
/* Processors and the setup of the completion DPC objects. */
static ULONG active_processors = 4, current_processor, targetable = ~0u;
static struct { PKDPC dpc; PKDEFERRED_ROUTINE routine; PVOID context; int target, importance; } dpc_setup[80];
static UINT dpc_setups;
static UINT dpc_slot(PKDPC dpc)
{
    UINT i = 0;
    while (i < dpc_setups && dpc_setup[i].dpc != dpc) ++i;
    CHECK(i < RTL_NUMBER_OF(dpc_setup));
    if (i == dpc_setups) { dpc_setup[i].dpc = dpc; ++dpc_setups; }
    return i;
}
static void initialize_dpc(PKDPC dpc, PKDEFERRED_ROUTINE routine, PVOID context)
{
    const UINT i = dpc_slot(dpc);
    dpc_setup[i].routine = routine; dpc_setup[i].context = context;
    dpc_setup[i].target = dpc_setup[i].importance = -1;
}
static NTSTATUS set_dpc_target(PKDPC dpc, PPROCESSOR_NUMBER processor)
{
    if (processor->Number >= targetable) return STATUS_INVALID_PARAMETER;
    dpc_setup[dpc_slot(dpc)].target = processor->Number;
    return STATUS_SUCCESS;
}
static NTSTATUS processor_from_index(ULONG index, PPROCESSOR_NUMBER processor)
{
    memset(processor, 0, sizeof(*processor));
    processor->Number = (UCHAR)index;
    return index < active_processors ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}
#undef KeInitializeDpc
#define KeInitializeDpc initialize_dpc
#undef KeSetTargetProcessorDpcEx
#define KeSetTargetProcessorDpcEx set_dpc_target
#undef KeSetImportanceDpc
#define KeSetImportanceDpc(dpc,level) ((void)(dpc_setup[dpc_slot(dpc)].importance = (level)))
#undef KeQueryActiveProcessorCountEx
#define KeQueryActiveProcessorCountEx(group) (active_processors)
#undef KeGetProcessorNumberFromIndex
#define KeGetProcessorNumberFromIndex processor_from_index
#undef KeGetCurrentProcessorNumberEx
#define KeGetCurrentProcessorNumberEx(processor) (current_processor)
static void stall(ULONG microseconds);
#undef KeStallExecutionProcessor
#define KeStallExecutionProcessor(us) stall(us)
#undef WRITE_REGISTER_ULONG
static void doorbell(ULONG token);
#define WRITE_REGISTER_ULONG(reg,value) do { CHECK(locks && value); doorbell(value); } while (0)
/* Kernel clocks and IRQL are supplied by the CPU-only harness. */
static LARGE_INTEGER query_performance_counter(PLARGE_INTEGER frequency)
{
    CHECK(!frequency);
    return (LARGE_INTEGER){.QuadPart = 1};
}

static void query_system_time(PLARGE_INTEGER time)
{
    CHECK(locks == 1);
    time->QuadPart = 2;
}

static ULONGLONG query_interrupt_time(PULONGLONG qpc)
{
    *qpc = now;
    return now;
}
#define KeQueryInterruptTimePrecise query_interrupt_time
/* The one sleep the harness allows is the free wait's, of 1 ms, and only where a
 * case asks for it: each moves the clock on and is counted. Any other sleep ends
 * the process, as before, and so does a count far past the wait's limit: a wait
 * that lost its limit then fails the replay instead of hanging it. */
static BOOLEAN drain_sleeps_allowed;
static UINT drain_sleeps;
/* What else happens while the wait sleeps, run once, in the sleep whose number
 * is drain_hook_sleep (card #295). The wait holds no lock while it sleeps. */
static void (*drain_hook)(void);
static UINT drain_hook_sleep;
static __attribute__((unused)) NTSTATUS c6_delay(LONGLONG interval)
{
    if (!drain_sleeps_allowed || interval != -10000 || drain_sleeps >= 10000)
        ExitProcess(1);
    ++drain_sleeps;
    now += 10000;
    if (drain_hook != NULL && drain_sleeps == drain_hook_sleep) {
        void (*run)(void) = drain_hook;
        drain_hook = NULL;
        run();
    }
    return STATUS_SUCCESS;
}
#define KeDelayExecutionThread(mode,alertable,delay) c6_delay((delay)->QuadPart)
#define KeQueryPerformanceCounter query_performance_counter
#define KeQuerySystemTimePrecise query_system_time
#undef KeGetCurrentIrql
#define KeGetCurrentIrql() (locks ? DISPATCH_LEVEL : PASSIVE_LEVEL)

#if OSVGPU_INTERNAL_GPUMMU
#include "c6_virtual_host.inc"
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

static void osvgpu_wddm_record_binary(PCWSTR name, const void *data, SIZE_T bytes)
{
    if (!wcscmp(name, L"Bc3DrawTicTrace") && bytes == sizeof(bc3_traced_tic))
        memcpy(bc3_traced_tic, data, bytes);
}
static NTSTATUS osvgpu_wddm_mode_result(UINT op, NTSTATUS status)
{ (void)op; return status; }
static NTSTATUS twod_status;
static NTSTATUS osvgpu_wddm_setup_twod(osvgpu_wddm_adapter *a)
{ CHECK(a && !locks); return twod_status; }
#define __try
#define __except(x) if (0)
#undef PsGetCurrentProcessId
#define PsGetCurrentProcessId() ((HANDLE)0)
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
#define OSVGPU_WDDM_CLEAR_REFERENCE_KIND 2u
#define OSVGPU_WDDM_CLEAR_PATCH_ID 1u
#define OSVGPU_WDDM_CLEAR_PATCH_CONFIRMED 0x43503643u

static BOOLEAN osvgpu_wddm_clear_reference_shape(
    const osvgpu_wddm_allocation *a)
{
    return !a->is_standard && !a->owns_backing_pages &&
        a->desc.format == OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM &&
        a->desc.flags == (OSVGPU_UMD_RESOURCE_TILED_MIPS |
                         (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT));
}

static BOOLEAN osvgpu_wddm_clear_reference_fixed(
    const osvgpu_wddm_allocation *a)
{
    return osvgpu_wddm_clear_reference_shape(a) && a->backing_mdl &&
        a->memory_registered && a->virtual_reserved && a->memory_handle &&
        a->virtual_handle && a->gpu_virtual_address;
}

static BOOLEAN osvgpu_wddm_clear_reference_register(
    osvgpu_wddm_adapter *adapter, osvgpu_wddm_allocation *a)
{
    KIRQL irql;
    if (!osvgpu_wddm_clear_reference_fixed(a))
        return FALSE;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
    if (adapter->clear_reference_sequence != (ULONGLONG)-1) {
        a->clear_reference_id = ++adapter->clear_reference_sequence;
        InsertTailList(&adapter->clear_reference_allocations,
                       &a->clear_reference_link);
    }
    KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
    return a->clear_reference_id != 0;
}

static VOID osvgpu_wddm_clear_reference_detach(
    osvgpu_wddm_adapter *adapter, osvgpu_wddm_allocation *a)
{
    KIRQL irql;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
    if (a->clear_reference_id) {
        RemoveEntryList(&a->clear_reference_link);
        a->clear_reference_id = 0;
    }
    KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
}

/* Hold graphics_submit_lock. Never dereference a recorded allocation
 * pointer: only objects still linked in this adapter are examined. */
static const osvgpu_wddm_allocation *osvgpu_wddm_clear_reference_lookup(
    const osvgpu_wddm_adapter *adapter, const osvgpu_wddm_dma_private *data)
{
    const ULONGLONG id = data->clear_reference.generation;
    const ULONGLONG va = data->clear_reference.host_va;
    const ULONG word = OSVGPU_NV9097_CLEAR_ADDRESS_DWORD;
    if (!id || !va || data->dma_bytes != OSVGPU_NV9097_CLEAR_DWORDS * sizeof(ULONG) ||
        data->has_textures)
        return NULL;
    const ULONG *dma = data->clear_reference.dma;
    if (dma[word - 1] != 0x20020200u || dma[word] != (ULONG)(va >> 32) ||
        dma[word + 1] != (ULONG)va)
        return NULL;
    const LIST_ENTRY *head = &adapter->clear_reference_allocations;
    for (const LIST_ENTRY *entry = head->Flink; entry != head; entry = entry->Flink) {
        const osvgpu_wddm_allocation *a =
            CONTAINING_RECORD(entry, osvgpu_wddm_allocation, clear_reference_link);
        if (a->clear_reference_id == id)
            return a->gpu_virtual_address == va && osvgpu_wddm_clear_reference_fixed(a)
                ? a : NULL;
    }
    return NULL;
}
#endif

static void osvgpu_wddm_record_qai(ULONG sequence, PCWSTR name, ULONGLONG value)
{
    (void)sequence;
    (void)name;
    (void)value;
}
#if OSVGPU_INTERNAL_PROCESS_COMPUTE && OSVGPU_INTERNAL_SPIRV_COMPUTE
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
#define ExGetPreviousMode() capture_mode
#undef SeSinglePrivilegeCheck
#define SeSinglePrivilegeCheck capture_privilege
#undef RtlCompareMemory
#define RtlCompareMemory(a, b, size) (memcmp((a), (b), (size)) ? 0u : (size))
#endif
#include "c6-render.inc"
#if OSVGPU_INTERNAL_SCREEN_CAPTURE && OSVGPU_INTERNAL_CAPTURE_SETUP_PROBE && \
    OSVGPU_INTERNAL_PROCESS_COMPUTE && OSVGPU_INTERNAL_SPIRV_COMPUTE
#undef ExGetPreviousMode
#define ExGetPreviousMode() binding_mode
#endif
static KDEFERRED_ROUTINE osvgpu_wddm_completion_kick_dpc;
#if OSVGPU_INTERNAL_GPUMMU
#define MmFreeContiguousMemory host_free_page
/* No process here was bound to a caller. */
#undef ObDereferenceObject
#define ObDereferenceObject(object) CHECK(!(object))
/* A virtual channel has no compute aliases. */
static NTSTATUS osvgpu_wddm_drop_compute_alias(osvgpu_wddm_adapter *a,
    osvgpu_wddm_allocation *allocation)
{ (void)a; (void)allocation; CHECK(FALSE); return STATUS_UNSUCCESSFUL; }
static void osvgpu_wddm_detach_compute_owner(osvgpu_wddm_allocation *allocation)
{ (void)allocation; CHECK(FALSE); }
#endif
/* The replay does not check the tag record (card #255). */
#if OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG
#define osvgpu_wddm_va_tags_note(adapter, last_use) ((void)0)
#endif
#include "c6-queue.inc"

static osvgpu_wddm_adapter adapter;
static osvgpu_wddm_device device={.magic=OSVGPU_WDDM_DEVICE_MAGIC,.adapter=&adapter};
static osvgpu_wddm_context context={.magic=OSVGPU_WDDM_CONTEXT_MAGIC,.device=&device};
static ULONG push[1024], userd[1024], fifo[OSVGPU_CHANNEL_ENTRIES*2];
static PEX_TIMER timer=(PEX_TIMER)1;
static ULONG *sema=(ULONG *)((PUCHAR)push+OSVGPU_GRAPHICS_SEMA_CPU_OFF+0x20);
static ULONG *gpget=(ULONG *)((PUCHAR)userd+OSVGPU_USERD_GPGET_OFF);
static ULONG *gpput=(ULONG *)((PUCHAR)userd+OSVGPU_USERD_GPPUT_OFF);

char *__cdecl getenv(const char *);


enum { MAX_WORDS=OSVGPU_GRAPHICS_SEMA_CPU_OFF/4, STOCK_BYTES=2644, LEGACY_BYTES=2508 };
static struct test_submission {
    uint32_t dma[MAX_WORDS], expected[MAX_WORDS];
    osvgpu_wddm_dma_private private, expected_private;
    ULONG bytes;
} packets[8];
static struct osvgpu_texture_pools pool_image;
static osvgpu_wddm_allocation texture={
    .backing_system_address=&pool_image,.owns_backing_pages=TRUE,
    .gpu_virtual_address=0x3f00000000ULL,.desc={.allocation_bytes=sizeof(pool_image)}
};
static osvgpu_wddm_allocation backing[9];
static MDL mdls[9];
static DXGK_ALLOCATIONLIST refs[9];
static struct osvgpu_draw_allocation views[9];
static struct osvgpu_wddm_indexed_draw command;
static D3DDDI_PATCHLOCATIONLIST sites[12], sentinel[12];
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
static struct osvgpu_rgba8_4x_resolve_storage resolve_storage, expected_resolve[2];
static osvgpu_wddm_allocation resolve_images[2], resolve_backing;
static struct test_submission resolve_packets[2];
static UINT resolve_doorbells, resolve_expected[3] = {0, 1, 0};
#endif
static UINT published;
#if OSVGPU_INTERNAL_GPUMMU
static ULONG rung_token;
#endif
static void doorbell(ULONG token)
{
#if OSVGPU_INTERNAL_GPUMMU
    if (virtual_host) {
        rung_token = token;
        ++doorbells;
        return;
    }
#endif
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
    if (adapter.graphics_queue[adapter.graphics_queue_head].diagnostic_kind ==
        OSVGPU_WDDM_RESOLVE_KIND) {
        CHECK(resolve_doorbells < RTL_NUMBER_OF(resolve_expected));
        const UINT index = resolve_expected[resolve_doorbells++];
        const struct test_submission *packet = &resolve_packets[index];
        CHECK(!memcmp(&resolve_storage, &expected_resolve[index], sizeof(resolve_storage)));
        CHECK(!memcmp(push, packet->expected, packet->bytes));
        CHECK(resolve_images[0].resolve_pins && resolve_images[1].resolve_pins);
        ++doorbells;
        return;
    }
#endif
    if (adapter.graphics_queue[adapter.graphics_queue_head].diagnostic_kind ==
        OSVGPU_WDDM_D16_KIND)
        CHECK(token == 0x61 && adapter.ce_busy);
    if (scheduler_matrix ||
        (OSVGPU_INTERNAL_SPIRV_COMPUTE && adapter.graphics_queue[adapter.graphics_queue_head].
         diagnostic_kind == OSVGPU_WDDM_COMPUTE_KIND)) { ++doorbells; return; }
    CHECK(published<RTL_NUMBER_OF(packets));
    const struct test_submission *p=&packets[published++];
    CHECK(p->bytes && !memcmp(push,p->expected,p->bytes));
    if(p->expected_private.has_textures)
        CHECK(!memcmp(&pool_image,&p->expected_private.textures,sizeof(pool_image)));
    ++doorbells;
}
static ULONG compute_push[PAGE_SIZE / sizeof(ULONG)], compute_userd[PAGE_SIZE / sizeof(ULONG)];
static ULONG compute_fifo[OSVGPU_CHANNEL_ENTRIES * 2];

static PVOID *scheduler_fifo_slot(void)
{
    return scheduler_compute ? &adapter.shared_compute.gpfifo_page : &adapter.graphics_gpfifo_page;
}

static ULONG scheduler_release(void)
{
    return scheduler_compute ? OSVGPU_COMPUTE_RELEASE_VALUE : OSVGPU_HOST_SEMA_C;
}

static UINT scheduler_first_kind(void)
{
    return scheduler_compute ? OSVGPU_WDDM_COMPUTE_KIND : 0;
}

static UINT scheduler_past_kind(void)
{
    return scheduler_compute ? OSVGPU_WDDM_COMPUTE_KIND + 1 :
        OSVGPU_INTERNAL_VULKAN_BUFFER_COPY ? 3u : 2u;
}

static void complete(void)
{
    *sema=scheduler_release();
    *gpget=*gpput;
    osvgpu_wddm_graphics_completion_timer(timer,&adapter);
}
static void stall(ULONG microseconds)
{
    CHECK(locks == 1 && microseconds == 1);
    now += 10;
    if (++stalls == finish_after_stalls) {
        *sema = scheduler_release();
        *gpget = *gpput;
    }
}
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
/* A ready screen capture channel beside the scheduled one (card #342). No
 * packet of the scheduler runs on it, so a reset and the restart behind it
 * must leave its state and its three pages as they were. */
static UCHAR capture_idle_pages[3][PAGE_SIZE];
static osvgpu_wddm_compute_channel capture_idle_state;
static UINT capture_idle_checks;
static void capture_idle_install(osvgpu_wddm_adapter *a)
{
    memset(capture_idle_pages, 0xa5, sizeof(capture_idle_pages));
    memset(&a->capture_compute, 0, sizeof(a->capture_compute));
    a->capture_compute.tsg_handle = OSVGPU_TSG_H_OBJECT;
    a->capture_compute.share_handle = OSVGPU_CTXSHARE_H_OBJECT;
    a->capture_compute.channel_handle = OSVGPU_CAPTURE_CHANNEL_H_OBJECT;
    a->capture_compute.class_handle = OSVGPU_CAPTURE_CLASS_H_OBJECT;
    a->capture_compute.stage = 9;
    a->capture_compute.work_token = 0x5a;
    a->capture_compute.userd_page = capture_idle_pages[0];
    a->capture_compute.gpfifo_page = capture_idle_pages[1];
    a->capture_compute.push_page = capture_idle_pages[2];
    a->capture_compute.gpfifo_gpu_va = 0x3400000000ULL;
    a->capture_compute.push_gpu_va = 0x3400001000ULL;
    capture_idle_state = a->capture_compute;
}
static void capture_idle_check(const osvgpu_wddm_adapter *a)
{
    CHECK(!memcmp(&a->capture_compute, &capture_idle_state, sizeof(capture_idle_state)));
    for (UINT page = 0; page < 3; ++page)
        for (UINT i = 0; i < PAGE_SIZE; ++i)
            CHECK(capture_idle_pages[page][i] == 0xa5);
    ++capture_idle_checks;
}
#endif
static DXGKARG_SUBMITCOMMAND scheduler_submit_head(UINT kind)
{
    static ULONG message[PAGE_SIZE / sizeof(ULONG)];
    static osvgpu_wddm_dma_private dma;
    scheduler_matrix = TRUE;
    dma.magic = OSVGPU_WDDM_DMA_PRIVATE_MAGIC;
    dma.size = sizeof(dma);
    dma.dma_bytes = 2 * sizeof(ULONG);
    dma.dma_buffer = dma.buffer_copy_dma;
    reported_in_case = 0;
    memset(&adapter, 0, sizeof(adapter));
    adapter.graphics_completion_timer = timer;
    adapter.graphics_accepting_submissions = TRUE;
    adapter.graphics_push_page = push;
    adapter.graphics_userd_page = userd;
    adapter.graphics_gpfifo_page = fifo;
    adapter.graphics_push_gpu_va = 0x3200000000ULL;
    adapter.graphics_work_token = 1;
    adapter.graphics_stage = 12;
    adapter.message_page = message;
    adapter.bar0 = (PVOID)1;
    adapter.dxgk.DxgkCbSynchronizeExecution = synchronize;
    adapter.dxgk.DxgkCbNotifyInterrupt = notify;
    adapter.dxgk.DxgkCbQueueDpc = queue_dpc;
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
    capture_idle_install(&adapter);
#endif
    if (scheduler_compute) {
        adapter.memory_stage = 3;
        adapter.shared_compute.tsg_handle = OSVGPU_TSG_H_OBJECT;
        adapter.shared_compute.channel_handle = OSVGPU_COMPUTE_CHANNEL_H_OBJECT;
        adapter.shared_compute.stage = 9;
        adapter.shared_compute.work_token = 1;
        adapter.shared_compute.push_page = compute_push;
        adapter.shared_compute.userd_page = compute_userd;
        adapter.shared_compute.gpfifo_page = compute_fifo;
        adapter.shared_compute.gpfifo_gpu_va = 0x3300000000ULL;
        adapter.shared_compute.push_gpu_va = 0x3300001000ULL;
        sema = (ULONG *)((PUCHAR)compute_push + OSVGPU_COMPUTE_CONTROL_OFFSET +
            FIELD_OFFSET(struct osvgpu_wddm_compute_control, completion));
        gpget = (ULONG *)((PUCHAR)compute_userd + OSVGPU_USERD_GPGET_OFF);
        gpput = (ULONG *)((PUCHAR)compute_userd + OSVGPU_USERD_GPPUT_OFF);
        dma.compute.push_dwords = 6;
    }
    *gpget = *gpput = *sema = 0;
    now = 1;
    fail_notify = fail_fault = FALSE;
    const UINT bytes = scheduler_compute ? sizeof(dma.compute) :
        kind == 2 ? sizeof(dma.buffer_copy_dma) : 2 * sizeof(ULONG);
    dma.reserved = kind == 2 ? OSVGPU_WDDM_BUFFER_COPY_KIND : kind;
    dma.dma_bytes = bytes;
    DXGKARG_SUBMITCOMMAND submit = {
        .hContext = &context, .DmaBufferSize = bytes,
        .DmaBufferSubmissionEndOffset = bytes, .pDmaBufferPrivateData = &dma,
        .DmaBufferPrivateDataSize = sizeof(dma),
        .DmaBufferPrivateDataSubmissionEndOffset = sizeof(dma),
        .SubmissionFenceId = 63,
    };
    /* The queued packet carries its DMA buffer's number (card #201), not what
     * the ring slot held before. */
    dma.dma_epoch = 0x201000u + kind;
    for (UINT i = 0; i < RTL_NUMBER_OF(adapter.graphics_queue); ++i)
        adapter.graphics_queue[i].dma_epoch = 9;
    CHECK(osvgpu_wddm_submit_command(&adapter, &submit) == STATUS_SUCCESS);
    CHECK(adapter.graphics_queue_count &&
          adapter.graphics_queue[(adapter.graphics_queue_head +
              adapter.graphics_queue_count - 1u) %
              RTL_NUMBER_OF(adapter.graphics_queue)].dma_epoch == 0x201000u + kind);
    return submit;
}

static BOOLEAN scheduler_responsive(void)
{
    DXGKARG_QUERYENGINESTATUS query = {0};
    CHECK(osvgpu_wddm_query_engine_status(&adapter, &query) == STATUS_SUCCESS);
    return query.EngineStatus.Responsive;
}

static void scheduler_report_during_escalation(void)
{
    DXGKARG_QUERYCURRENTFENCE query = {0};
    if (adapter.graphics_submit_active && adapter.graphics_pending_fence_id == 63) {
        *sema = scheduler_release();
        *gpget = *gpput;
    }
    fail_notify = FALSE;
    CHECK(osvgpu_wddm_query_fence(&adapter, &query) == STATUS_SUCCESS);
    CHECK(query.CurrentFence == 63);
}

static void scheduler_review_probes(const char *probe)
{
    const ULONGLONG deadline = 1 + OSVGPU_HEAD_TIMEOUT_100NS;
    for (UINT kind = scheduler_first_kind(); kind < scheduler_past_kind(); ++kind) {
        if (!strcmp(probe, "acceptance-deadline") || !strcmp(probe, "unpublished-reset")) {
            for (UINT publish = 0; publish < 2; ++publish) {
                if (publish && !strcmp(probe, "unpublished-reset"))
                    continue;
                for (UINT paid = 0; paid < 2; ++paid) {
                    if (!paid && !strcmp(probe, "acceptance-deadline"))
                        continue;
                    DXGKARG_SUBMITCOMMAND submit = scheduler_submit_head(kind);
                    submit.SubmissionFenceId = 64;
                    CHECK(osvgpu_wddm_submit_command(&adapter, &submit) == STATUS_SUCCESS);
                    if (!publish)
                        *scheduler_fifo_slot() = NULL;
                    fail_notify = !paid;
                    now = deadline - paid;
                    complete();
                    *scheduler_fifo_slot() = scheduler_compute ? compute_fifo : fifo;
                    CHECK(adapter.graphics_queue_count == 1);
                    CHECK(!!adapter.graphics_submit_active == !!publish);
                    if (!strcmp(probe, "acceptance-deadline")) {
                        CHECK(adapter.graphics_last_reported_fence_id == 63);
                        for (; now <= deadline + 1; ++now)
                            CHECK(scheduler_responsive() == (now < deadline));
                    } else {
                        DXGKARG_RESETENGINE reset = {0};
                        const UINT free_before = host_frees, notify_before = notifications;
                        CHECK(osvgpu_wddm_reset_engine(&adapter, &reset) == STATUS_SUCCESS);
                        CHECK(reset.LastAbortedFenceId == 63 && host_frees == free_before);
                        CHECK(notifications == notify_before);
                    }
                }
            }
        } else if (!strcmp(probe, "concurrent-report")) {
            for (UINT markers = 0; markers < 4; ++markers)
            for (UINT delivery = 0; delivery < 2; ++delivery)
            for (UINT successor = 0; successor < 2; ++successor) {
                DXGKARG_SUBMITCOMMAND submit = scheduler_submit_head(kind);
                if (successor) {
                    submit.SubmissionFenceId = 64;
                    CHECK(osvgpu_wddm_submit_command(&adapter, &submit) == STATUS_SUCCESS);
                }
                if (markers & 1) *sema = scheduler_release();
                if (markers & 2) *gpget = *gpput;
                fail_notify = fail_fault = TRUE;
                now = deadline;
                const UINT notify_before = notifications;
                for (UINT attempt = 1; attempt < OSVGPU_HEAD_ESCALATION_ATTEMPTS; ++attempt) {
                    CHECK(!scheduler_responsive());
                    osvgpu_wddm_graphics_completion_timer(timer, &adapter);
                    CHECK(adapter.graphics_accepting_submissions);
                }
                fail_fault = !delivery;
                before_fault_sync = scheduler_report_during_escalation;
                osvgpu_wddm_graphics_completion_timer(timer, &adapter);
                CHECK(!before_fault_sync && notifications == notify_before + 1);
                CHECK(adapter.graphics_accepting_submissions);
                CHECK(adapter.graphics_queue_count == successor);
                CHECK(!!adapter.graphics_submit_active == !!successor);
                CHECK(scheduler_responsive() == !successor);
                if (successor) {
                    /* The outcome for 63 cannot close the queue for overdue 64.
                     * Give 64 its own escalation attempt on the next tick. */
                    const UINT timeout_before = timeouts;
                    fail_fault = FALSE;
                    osvgpu_wddm_graphics_completion_timer(timer, &adapter);
                    CHECK(timeouts == timeout_before + 1 && !adapter.graphics_accepting_submissions);
                }
            }
        } else {
            CHECK(!strcmp(probe, "terminal-query"));
            for (UINT markers = 0; markers < 2; ++markers) {
                (void)scheduler_submit_head(kind);
                if (markers) {
                    *sema = scheduler_release();
                    *gpget = *gpput;
                }
                now = deadline;
                fail_notify = TRUE;
                osvgpu_wddm_graphics_completion_timer(timer, &adapter);
                CHECK(!adapter.graphics_accepting_submissions);
                const UINT arms = rearms, notify_before = notifications;
                scheduler_report_during_escalation();
                CHECK(notifications == notify_before + 1 && scheduler_responsive());
                CHECK(rearms == arms && !adapter.graphics_accepting_submissions);
            }
        }
    }
    printf("scheduler review probe %s: PASS\n", probe);
    ExitProcess(0);
}

#if OSVGPU_INTERNAL_SCREEN_CAPTURE
/* One reset in every run, as the stall matrix below needs an environment
 * variable: a graphics head that never completes makes ResetEngine free that
 * channel and restart it, with a ready capture channel beside it (card #342).
 * Last in the run: it leaves the scheduler's globals as its own. */
static void capture_idle_reset(void)
{
    const UINT checks = capture_idle_checks;
    (void)scheduler_submit_head(scheduler_first_kind());
    CHECK(adapter.graphics_submit_active && adapter.graphics_queue_count == 1);
    const UINT host_before = host_frees;
    fail_host_free = FALSE;
    DXGKARG_RESETENGINE reset = {0};
    CHECK(osvgpu_wddm_reset_engine(&adapter, &reset) == STATUS_SUCCESS);
    CHECK(host_frees == host_before + 1 && !adapter.graphics_queue_count &&
          adapter.graphics_accepting_submissions);
    capture_idle_check(&adapter);
    CHECK(capture_idle_checks == checks + 1);
    printf("Screen capture channel: a ResetEngine that frees the scheduled head's channel "
           "leaves it and its pages unchanged\n");
}
#endif

/* Marker bits represent neither, either proof alone, and both. An
 * unpublished head can only have zero relevant markers. A successor
 * publication failure is reachable only after the head has both. */
static void scheduler_stall_matrix(void)
{
    UINT cases = 0;
    for (UINT kind = scheduler_first_kind(); kind < scheduler_past_kind(); ++kind)
    for (UINT active = 0; active < 2; ++active)
    for (UINT markers = 0; markers < 4; ++markers)
    for (UINT report = 0; report < 3; ++report)
    for (UINT successor = 0; successor < 3; ++successor)
    for (UINT sync_ok = 0; sync_ok < 2; ++sync_ok) {
        if ((!active && markers) || (successor == 2 && (!active || markers != 3)))
            continue;

        const UINT alloc_before = allocations, free_before = frees;
        const UINT notify_before = notifications, fault_before = fault_notifications;
        const UINT timeout_before = timeouts;
        const UINT host_before = host_frees;
        DXGKARG_SUBMITCOMMAND submit = scheduler_submit_head(kind);
        submit.SubmissionFenceId = 64;
        if (!active || successor)
            CHECK(osvgpu_wddm_submit_command(&adapter, &submit) == STATUS_SUCCESS);
        if (!active) {
            /* First reproduction: fence 63 retires but GPFIFO reservation
             * for fence 64 fails before GPPUT. Inject with the page absent. */
            PVOID page = *scheduler_fifo_slot();
            *scheduler_fifo_slot() = NULL;
            fail_fault = !sync_ok;
            complete();
            *scheduler_fifo_slot() = page;
            CHECK(adapter.graphics_queue_count == 1 && !adapter.graphics_submit_active);
            if (successor) {
                submit.SubmissionFenceId = 65;
                CHECK(osvgpu_wddm_submit_command(&adapter, &submit) == STATUS_SUCCESS);
            }
        } else {
            if (markers & 1) *sema = scheduler_release();
            if (markers & 2) *gpget = *gpput;
            if (successor == 2) *scheduler_fifo_slot() = NULL;
        }

        /* Second reproduction: both completion markers are visible, but
         * synchronization refuses to deliver the notification persistently. */
        fail_notify = report != 1;
        fail_fault = !sync_ok || report == 2;
        if (!sync_ok) adapter.dxgk.DxgkCbSynchronizeExecution = NULL;
        const ULONGLONG step = OSVGPU_HEAD_TIMEOUT_100NS / 10;
        const ULONGLONG deadline = 1 + OSVGPU_HEAD_TIMEOUT_100NS;
        const UINT budget = 10 + OSVGPU_HEAD_ESCALATION_ATTEMPTS + 2;
        for (UINT tick = 0; tick < budget; ++tick) {
            now += step;
            osvgpu_wddm_graphics_completion_timer(timer, &adapter);
            const BOOLEAN unpaid = adapter.graphics_queue_count != 0 ||
                adapter.graphics_completed_fence_id != adapter.graphics_last_reported_fence_id;
            CHECK(scheduler_responsive() == (now < deadline || !unpaid));
            if (now == deadline && report == 2) {
                if (active && markers == 3 && sync_ok) {
                    CHECK(adapter.graphics_report_deadline &&
                          adapter.graphics_completed_fence_id == 63 &&
                          adapter.graphics_last_reported_fence_id != 63);
                }
                fail_notify = FALSE;
                fail_fault = !sync_ok;
            }
            if (active && markers == 3 && successor == 1 &&
                adapter.graphics_submit_active && adapter.graphics_pending_fence_id == 64) {
                *sema = scheduler_release();
                *gpget = *gpput;
            }
        }
        *scheduler_fifo_slot() = scheduler_compute ? compute_fifo : fifo;
        DXGKARG_QUERYENGINESTATUS query = {0};
        CHECK(osvgpu_wddm_query_engine_status(&adapter, &query) == STATUS_SUCCESS);
        const BOOLEAN progressed = active && markers == 3 && report && sync_ok && successor != 2;
        if (progressed) {
            CHECK(notified_fence == (successor ? 64 : 63));
            CHECK(!adapter.graphics_report_deadline);
        }
        if (progressed) {
            CHECK(query.EngineStatus.Responsive && !adapter.graphics_queue_count &&
                  !adapter.graphics_submit_active && adapter.graphics_accepting_submissions);
        } else {
            CHECK(!query.EngineStatus.Responsive && !adapter.graphics_accepting_submissions);
            const UINT arms = rearms;
            for (UINT tick = 0; tick < 8; ++tick)
                osvgpu_wddm_graphics_completion_timer(timer, &adapter);
            CHECK(rearms == arms && !adapter.graphics_timer_running);
            CHECK(osvgpu_wddm_submit_command(&adapter, &submit) == STATUS_DEVICE_NOT_READY);
            CHECK(adapter.graphics_push_page == push && *scheduler_fifo_slot() == (scheduler_compute ? compute_fifo : fifo));
            if (active && markers == 3)
                CHECK(adapter.graphics_completed_fence_id == 63 ||
                      adapter.graphics_completed_fence_id == 64);
        }
        CHECK(!adapter.graphics_submit_active || adapter.graphics_queue_count != 0);
        CHECK(notifications - notify_before <= 2 && fault_notifications - fault_before <= 1 &&
              timeouts - timeout_before <= 1);

        /* Graphics-head TDR: failed FREE keeps the live head and pages.
         * Adapter retry must accept the same head and restart can reopen. */
        DXGKARG_RESETENGINE reset = {0};
        if (adapter.graphics_submit_active && !adapter.graphics_publication.matched &&
            *sema != scheduler_release()) {
            fail_host_free = TRUE;
            CHECK(osvgpu_wddm_reset_engine(&adapter, &reset) == STATUS_UNSUCCESSFUL);
            CHECK(!adapter.graphics_accepting_submissions && adapter.graphics_queue_count &&
                  adapter.graphics_submit_active && host_frees == host_before + 1);
            fail_host_free = FALSE;
            CHECK(osvgpu_wddm_reset_from_timeout(&adapter) == STATUS_SUCCESS);
            CHECK(osvgpu_wddm_restart_from_timeout(&adapter) == STATUS_SUCCESS);
        } else {
            CHECK(osvgpu_wddm_reset_engine(&adapter, &reset) == STATUS_SUCCESS);
        }
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
        capture_idle_check(&adapter);
#endif
        const UINT after_reset = notifications;
        fail_notify = fail_fault = FALSE;
        adapter.dxgk.DxgkCbSynchronizeExecution = synchronize;
        CHECK(osvgpu_wddm_notify_completed_fence(&adapter, NULL) == STATUS_SUCCESS);
        CHECK(notifications == after_reset && allocations == alloc_before &&
              frees == free_before && !adapter.graphics_queue_count &&
              !adapter.graphics_submit_active && adapter.graphics_accepting_submissions);
        ++cases;
    }
    printf("scheduler stall matrix: %u reachable cases (%s heads)\n",
        cases, scheduler_compute ? "compute" : "graphics/copy");
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
    CHECK(capture_idle_checks == cases);
    printf("screen capture channel and its pages unchanged by the reset of all %u cases\n",
        capture_idle_checks);
#endif
    printf("accepted-unpublished successor, markers-matched report failure, graphics-head TDR: PASS\n");
    ExitProcess(0);
}
static void ordinary(void)
{
    static const UCHAR recorded_clear[] = {0x4f, 0x56, 0x47, 0x43, 0x01, 0x00, 0x00, 0x00, 0x38, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0x03, 0x00, 0x00, 0x58, 0x02, 0x00, 0x00, 0x80, 0x0c, 0x00, 0x00, 0x1c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xbb, 0x15, 0xb1, 0x3e, 0xbb, 0x15, 0xb1, 0x3e, 0x26, 0x9d, 0x31, 0x3f, 0x00, 0x00, 0x80, 0x3f, 0x01, 0x00, 0x00, 0x00, 0xd5, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x4f, 0x47, 0x56, 0x52, 0x01, 0x00, 0x00, 0x00, 0x38, 0x00, 0x00, 0x00, 0x20, 0x03, 0x00, 0x00, 0x58, 0x02, 0x00, 0x00, 0x80, 0x0c, 0x00, 0x00, 0x1c, 0x00, 0x00, 0x00, 0x02, 0x01, 0x00, 0x00, 0x00, 0x50, 0x1d, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xbe, 0x05, 0x4f, 0x7f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    osvgpu_wddm_command c;
    osvgpu_wddm_allocation a={.magic=OSVGPU_WDDM_ALLOCATION_MAGIC,
        .backing_mdl=&mdls[0],.gpu_virtual_address=0x3200000000ULL};
    UINT count,id,write;
    CHECK(sizeof(recorded_clear)==sizeof(c)+12+sizeof(a.desc));
    memcpy(&c,recorded_clear,sizeof(c));
    memcpy(&count,recorded_clear+sizeof(c),4);
    memcpy(&id,recorded_clear+sizeof(c)+4,4);
    memcpy(&write,recorded_clear+sizeof(c)+8,4);
    memcpy(&a.desc,recorded_clear+sizeof(c)+12,sizeof(a.desc));
    CHECK(count==1 && write);
    DXGK_ALLOCATIONLIST list={.hDeviceSpecificAllocation=&a,.WriteOperation=1};
    CHECK(c.width==800 && c.height==600 && c.format==28 && !c.reserved &&
        a.desc.flags==(OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT)));
    a.backing_mdl->ByteCount=a.desc.allocation_bytes;
    a.memory_registered=a.virtual_reserved=TRUE;
    a.memory_handle=10; a.virtual_handle=20;
    list.SegmentId=1;
    list.PhysicalAddress.QuadPart=0xc0123000;
    struct test_submission *p=&packets[0];
    DXGKARG_RENDER args={.pCommand=&c,.CommandLength=sizeof(c),.pDmaBuffer=p->dma,
        .DmaSize=MAX_WORDS*4,.pDmaBufferPrivateData=&p->private,
        .DmaBufferPrivateDataSize=sizeof(p->private),.pAllocationList=&list,
        .AllocationListSize=1,.pPatchLocationListOut=sites,.PatchLocationListOutSize=12};
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
    CHECK(osvgpu_wddm_render_clear(&context,&args)==STATUS_INVALID_PARAMETER &&
          !p->private.magic && args.pDmaBuffer==p->dma && args.pPatchLocationListOut==sites);
    CHECK(osvgpu_wddm_clear_reference_register(&adapter,&a));
    memset(p->dma,0xa5,sizeof(p->dma));
    memset(sites,0x5a,sizeof(sites));
    memcpy(sentinel,sites,sizeof(sites));
    args.PatchLocationListOutSize=0;
    CHECK(osvgpu_wddm_render_clear(&context,&args)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);
    args.PatchLocationListOutSize=1;
    args.DmaSize=436;
    CHECK(osvgpu_wddm_render_clear(&context,&args)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);
    CHECK(!p->private.magic && args.pDmaBuffer==p->dma && args.pPatchLocationListOut==sites &&
        !args.MultipassOffset && p->dma[0]==0xa5a5a5a5 && !memcmp(sites,sentinel,sizeof(sites)));
    args.DmaSize=440;
    args.pPatchLocationListOut=NULL;
    CHECK(osvgpu_wddm_render_clear(&context,&args)==STATUS_INVALID_PARAMETER);
    args.pPatchLocationListOut=sites;
    list.WriteOperation=0;
    CHECK(osvgpu_wddm_render_clear(&context,&args)==STATUS_INVALID_PARAMETER);
    list.WriteOperation=1;
    a.is_standard=TRUE;
    args.PatchLocationListOutSize=0;
    CHECK(osvgpu_wddm_render_clear(&context,&args)==STATUS_SUCCESS &&
        args.pPatchLocationListOut==sites && !memcmp(sites,sentinel,sizeof(sites)));
    a.is_standard=FALSE;
    args.pDmaBuffer=p->dma;
    args.PatchLocationListOutSize=1;
#else
    args.PatchLocationListOutSize=0;
#endif
    CHECK(osvgpu_wddm_render_clear(&context,&args)==STATUS_SUCCESS && p->private.reserved == (OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE ? 2u : 0u) &&
        !p->private.has_textures && p->private.dma_bytes==440);
    p->bytes=p->private.dma_bytes;
    memcpy(p->expected,p->dma,p->bytes);
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
    CHECK(args.pPatchLocationListOut==sites+1 && sites[0].AllocationIndex==0 &&
          sites[0].SlotId==2 && sites[0].PatchOffset==OSVGPU_NV9097_CLEAR_ADDRESS_DWORD*4 &&
          !sites[0].AllocationOffset && !sites[0].SplitOffset && sites[0].DriverId==1);
    const UINT word=sites[0].PatchOffset/4;
    CHECK(p->dma[word-1]==0x20020200 && p->dma[word]==(ULONG)(a.gpu_virtual_address>>32) &&
          p->dma[word+1]==(ULONG)a.gpu_virtual_address);
    DXGKARG_PATCH patch={
        .hContext=&context,.pDmaBuffer=p->dma,.DmaBufferSize=p->bytes,
        .pDmaBufferPrivateData=&p->private,.DmaBufferPrivateDataSize=sizeof(p->private),
        .DmaBufferPrivateDataSubmissionEndOffset=sizeof(p->private),
        .DmaBufferSubmissionEndOffset=p->bytes,.pAllocationList=&list,
        .AllocationListSize=1,.pPatchLocationList=sites,.PatchLocationListSize=1,
        .PatchLocationListSubmissionLength=1
    };
    DXGKARG_SUBMITCOMMAND early_submit={
        .hContext=&context,.DmaBufferSize=p->bytes,.DmaBufferSubmissionEndOffset=p->bytes,
        .pDmaBufferPrivateData=&p->private,.DmaBufferPrivateDataSize=sizeof(p->private),
        .DmaBufferPrivateDataSubmissionEndOffset=sizeof(p->private),.SubmissionFenceId=1
    };
    CHECK(!NT_SUCCESS(osvgpu_wddm_submit_command(&adapter,&early_submit)));
    CHECK(!doorbells && !adapter.graphics_queue_count);
    list.WriteOperation=0;
    CHECK(osvgpu_wddm_patch_dma_buffer(&adapter,&patch)==STATUS_INVALID_PARAMETER);
    list.WriteOperation=1;
    for(UINT j=0;j<2;++j) {
        list.PhysicalAddress.QuadPart+=4096;
        NTSTATUS ps=osvgpu_wddm_patch_dma_buffer(&adapter,&patch);
        printf("patch status=%lx cmp=%d marker=%lx\n",(unsigned long)ps,memcmp(p->dma,p->expected,p->bytes),(unsigned long)p->private.clear_reference.patch_confirmed);
        CHECK(ps==STATUS_SUCCESS && !memcmp(p->dma,p->expected,p->bytes));
    }
    /* VidSch may supply a different CPU alias and a nonzero DMA start. */
    ULONG alternate[OSVGPU_NV9097_CLEAR_DWORDS + 4] = {0};
    memcpy(alternate + 4, p->dma, p->bytes);
    patch.pDmaBuffer = alternate;
    patch.DmaBufferSize = p->bytes + 16;
    patch.DmaBufferSubmissionStartOffset = 16;
    patch.DmaBufferSubmissionEndOffset = p->bytes + 16;
    sites[0].PatchOffset += 16;
    CHECK(osvgpu_wddm_patch_dma_buffer(&adapter, &patch) == STATUS_SUCCESS);
    CHECK(!memcmp(alternate + 4, p->expected, p->bytes));
    alternate[4 + word] ^= 1;
    CHECK(osvgpu_wddm_patch_dma_buffer(&adapter, &patch) == STATUS_INVALID_PARAMETER);
    CHECK(!NT_SUCCESS(osvgpu_wddm_submit_command(&adapter, &early_submit)));
    sites[0].PatchOffset -= 16;
    patch.pDmaBuffer = p->dma;
    patch.DmaBufferSize = p->bytes;
    patch.DmaBufferSubmissionStartOffset = 0;
    patch.DmaBufferSubmissionEndOffset = p->bytes;
    CHECK(osvgpu_wddm_patch_dma_buffer(&adapter, &patch) == STATUS_SUCCESS);
    ++sites[0].PatchOffset;
    CHECK(osvgpu_wddm_patch_dma_buffer(&adapter,&patch)==STATUS_INVALID_PARAMETER);
    --sites[0].PatchOffset;
    CHECK(!NT_SUCCESS(osvgpu_wddm_submit_command(&adapter,&early_submit)));
    CHECK(!doorbells && !adapter.graphics_queue_count);
    CHECK(osvgpu_wddm_patch_dma_buffer(&adapter,&patch)==STATUS_SUCCESS);
    patch.PatchLocationListSubmissionStart = patch.PatchLocationListSize + 1;
    CHECK(osvgpu_wddm_patch_dma_buffer(&adapter,&patch)==STATUS_INVALID_PARAMETER);
    patch.PatchLocationListSubmissionStart = 0;
    CHECK(!NT_SUCCESS(osvgpu_wddm_submit_command(&adapter,&early_submit)));
    CHECK(!doorbells && !adapter.graphics_queue_count);
    CHECK(osvgpu_wddm_patch_dma_buffer(&adapter,&patch)==STATUS_SUCCESS);
    printf("Malformed Patch retry invalidated previous confirmation\n");
#endif
    DXGKARG_SUBMITCOMMAND submit={
        .hContext=&context,.DmaBufferSize=p->bytes,.DmaBufferSubmissionEndOffset=p->bytes,
        .pDmaBufferPrivateData=&p->private,.DmaBufferPrivateDataSize=sizeof(p->private),
        .DmaBufferPrivateDataSubmissionEndOffset=sizeof(p->private),.SubmissionFenceId=1
    };
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
    osvgpu_wddm_clear_reference_detach(&adapter,&a);
    CHECK(osvgpu_wddm_clear_reference_register(&adapter,&a));
    CHECK(osvgpu_wddm_patch_dma_buffer(&adapter,&patch)==STATUS_INVALID_PARAMETER);
    CHECK(!NT_SUCCESS(osvgpu_wddm_submit_command(&adapter,&submit)));
    CHECK(!doorbells && !adapter.graphics_queue_count);
    a.gpu_virtual_address += 0x200000;
    args.pDmaBuffer=p->dma;
    args.pPatchLocationListOut=sites;
    CHECK(osvgpu_wddm_render_clear(&context,&args)==STATUS_SUCCESS);
    CHECK(p->private.clear_reference.generation == a.clear_reference_id &&
          p->dma[word] == (ULONG)(a.gpu_virtual_address >> 32) &&
          p->dma[word + 1] == (ULONG)a.gpu_virtual_address);
    memcpy(p->expected, p->dma, p->bytes);
    p->dma[word+1]^=32;
    CHECK(!NT_SUCCESS(osvgpu_wddm_submit_command(&adapter,&submit)));
    CHECK(!doorbells && !adapter.graphics_queue_count);
    p->dma[word+1]^=32;
    CHECK(!NT_SUCCESS(osvgpu_wddm_submit_command(&adapter,&submit)));
    CHECK(!doorbells && !adapter.graphics_queue_count);
    CHECK(osvgpu_wddm_patch_dma_buffer(&adapter,&patch)==STATUS_SUCCESS);
#endif
    CHECK(osvgpu_wddm_submit_command(&adapter,&submit)==STATUS_SUCCESS);
    CHECK(doorbells==1 && adapter.graphics_queue_count==1);
    complete();
    CHECK(notified_fence==1 && !faulted_fence && !adapter.graphics_queue_count &&
          allocations==frees);
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
    osvgpu_wddm_clear_reference_detach(&adapter,&a);
#endif
    printf("opening clear: mode=%u bytes=440 patch=%u full DMA and fence matched; active retry, repeated Patch, stale generation and prepatch-only Submit controls passed where enabled\n",
        OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE, OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE);
}

/* Exercise the same Render entry assigned to DxgkDdiRender by DriverEntry. */
static void check_render_failure(DXGKARG_RENDER *args, NTSTATUS expected)
{
    const DXGKARG_RENDER before = *args;
    struct test_submission *p = CONTAINING_RECORD(args->pDmaBufferPrivateData,
        struct test_submission, private);
    memset(p->dma, 0xa5, sizeof(p->dma));
    memset(&p->private, 0x5a, sizeof(p->private));
    memset(sites, 0x3c, sizeof(sites));
    memcpy(sentinel, sites, sizeof(sites));
    CHECK(osvgpu_wddm_render_clear(&context, args) == expected);
    CHECK(args->pCommand == before.pCommand && args->CommandLength == before.CommandLength &&
        args->pDmaBuffer == before.pDmaBuffer && args->DmaSize == before.DmaSize &&
        args->pDmaBufferPrivateData == before.pDmaBufferPrivateData &&
        args->DmaBufferPrivateDataSize == before.DmaBufferPrivateDataSize &&
        args->MultipassOffset == before.MultipassOffset &&
        args->pPatchLocationListOut == before.pPatchLocationListOut &&
        args->PatchLocationListOutSize == before.PatchLocationListOutSize);
    for (size_t i = 0; i < RTL_NUMBER_OF(p->dma); ++i)
        CHECK(p->dma[i] == 0xa5a5a5a5);
    for (size_t i = 0; i < sizeof(p->private); ++i)
        CHECK(((const UCHAR *)&p->private)[i] == 0x5a);
    CHECK(!memcmp(sites, sentinel, sizeof(sites)));
}

/* Card #301: the miniport's tessellation draw command through its whole
 * Render. Allocation 0 is the target, 1 and 2 the vertex and pixel images, 3
 * the vertex buffer, 4 and 5 the hull and domain images; 6 is a spare for the
 * list-length case. The program words are the ones the encoder asks for; no
 * compiled shader is needed, as neither the encoder nor the miniport reads an
 * image. */
static struct osvgpu_wddm_tessellation_draw tess_packet;
static DXGKARG_RENDER tess_args;

#if OSVGPU_INTERNAL_TESSELLATION_DRAW
static void tess_refused_at(int line, NTSTATUS expected)
{
    printf("tessellation refusal at line %d\n", line);
    check_render_failure(&tess_args, expected);
}
/* Change one value, expect the refusal, put it back. */
#define TESS_BAD(value, bad, expected) do { \
    const __typeof__(value) kept = (value); \
    (value) = (bad); \
    tess_refused_at(__LINE__, expected); \
    (value) = kept; \
    ++refusals; \
} while (0)
#endif

static void tessellation_draw(void)
{
    const UINT pool_before = allocations, frees_before = frees;
    tess_packet = (struct osvgpu_wddm_tessellation_draw){
        .draw = {
            .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
            .size = sizeof(tess_packet), .operation = OSVGPU_WDDM_COMMAND_TESSELLATION_DRAW,
            .target = 0, .vs = 1, .ps = 2, .vs_bytes = 112, .ps_bytes = 256,
            .vs_gprs = 24, .ps_gprs = 24, .width = 32, .height = 16, .pitch = 128,
            .format = 28, .topology = OSVGPU_TESS_PATCH_LIST_3, .count = 3, .instances = 1,
            .buffer_count = 1, .attribute_count = 1,
            .viewport_scale = {0x41800000, 0xc1000000, 0x3f800000},
            .viewport_offset = {0x41800000, 0x41000000, 0},
            .depth_max = 0x3f800000, .blend = {.write_mask = 15},
            .buffers = {{.allocation = 3, .stride = 16}},
            .attributes = {{.format = 2}},
        },
        .hs = 4, .ds = 5,
        .hull = {304, 8, {0x81u | (2u << 10), 6u << 24, 3u << 24, 0}},
        .domain = {320, 8, {0x81u | (3u << 10), 0, 0, 0}},
        .input_control_points = 3, .output_control_points = 3,
        .control_point_register = 0, .control_point_mask = 15,
        .outer_factor_count = 3, .inner_factor_count = 1,
        .tessellator_domain = 2, .partitioning = 1, .output_primitive = 3,
    };
    static const ULONG widths[7] = {32, 240, 384, 48, 128 + 304, 128 + 320, 4096};
    for (UINT i = 0; i < 7; ++i) {
        backing[i].magic = OSVGPU_WDDM_ALLOCATION_MAGIC;
        backing[i].backing_mdl = &mdls[i];
        backing[i].gpu_virtual_address = 0x130010000ULL + i * 4096;
        backing[i].desc.allocation_bytes = mdls[i].ByteCount = 4096;
        backing[i].desc.flags = i ? OSVGPU_UMD_RESOURCE_BUFFER : 0;
        backing[i].desc.width = widths[i];
        backing[i].desc.height = i ? 1 : 16;
        backing[i].desc.pitch = i ? widths[i] : 128;
        backing[i].desc.format = i ? 0 : 28;
        refs[i].hDeviceSpecificAllocation = &backing[i];
        refs[i].WriteOperation = i == 0;
        views[i] = (struct osvgpu_draw_allocation){
            backing[i].gpu_virtual_address, backing[i].desc.allocation_bytes,
            backing[i].desc.flags, backing[i].desc.width, backing[i].desc.height,
            backing[i].desc.pitch, backing[i].desc.format,
        };
    }
    struct test_submission *p = &packets[1];
    tess_args = (DXGKARG_RENDER){
        .pCommand = &tess_packet, .CommandLength = sizeof(tess_packet),
        .pDmaBuffer = p->dma, .DmaSize = sizeof(p->dma),
        .pDmaBufferPrivateData = &p->private, .DmaBufferPrivateDataSize = sizeof(p->private),
        .pAllocationList = refs, .AllocationListSize = 6,
        .pPatchLocationListOut = sites, .PatchLocationListOutSize = RTL_NUMBER_OF(sites),
    };
#if !OSVGPU_INTERNAL_TESSELLATION_DRAW
    check_render_failure(&tess_args, STATUS_INVALID_PARAMETER);
    printf("tessellation draw: default gate rejected packet and preserved cursors\n");
#else
    /* The encoder, called here with the same values, is the expected output. */
    static struct osvgpu_tessellation_pair pair;
    const struct osvgpu_wddm_tessellation_program *sent[] = {&tess_packet.hull, &tess_packet.domain};
    struct osvgpu_compiled_program *programs[] = {&pair.hull, &pair.domain};
    for (UINT i = 0; i < 2; ++i) {
        programs[i]->size = sizeof(*programs[i]);
        programs[i]->abi = OSVGPU_COMPILER_ABI;
        programs[i]->stage = i ? OSVGPU_TESS_DOMAIN : OSVGPU_TESS_HULL;
        programs[i]->sm = 89;
        programs[i]->code_bytes = sent[i]->code_bytes;
        programs[i]->gprs = sent[i]->gprs;
        memcpy(programs[i]->sph, sent[i]->sph, sizeof(sent[i]->sph));
        programs[i]->code = &pair;
    }
    pair.input_control_points = pair.output_control_points = 3;
    pair.control_point_mask = 15;
    pair.outer_factor_count = 3;
    pair.inner_factor_count = 1;
    pair.tessellator_domain = 2;
    pair.partitioning = 1;
    pair.output_primitive = 3;
    struct osvgpu_wddm_draw plain = tess_packet.draw;
    plain.size = sizeof(plain);
    plain.operation = OSVGPU_WDDM_COMMAND_DRAW;
    size_t words;
    CHECK(!osvgpu_encode_c997_tessellation_draw(&plain, &pair, 4, 5, views, 6, 1,
        p->expected, RTL_NUMBER_OF(p->expected), &words));
    unsigned refusals = 0;
    /* The packet's own shape. */
    TESS_BAD(tess_args.CommandLength, sizeof(tess_packet) - 1, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_args.CommandLength, sizeof(tess_packet) + 4, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.draw.size, sizeof(struct osvgpu_wddm_draw), STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.draw.magic, 0, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_args.AllocationListSize, 5, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_args.AllocationListSize, 7, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.draw.flags, OSVGPU_DRAW_BATCHED_BACKING, STATUS_INVALID_PARAMETER);
    /* Allocation indices, none of which may reach the allocation list. */
    static const uint32_t far_off[] = {6, 63, 500, 0x40000000u, 0xffffffffu};
    for (UINT i = 0; i < RTL_NUMBER_OF(far_off); ++i) {
        TESS_BAD(tess_packet.draw.target, far_off[i], STATUS_INVALID_PARAMETER);
        TESS_BAD(tess_packet.draw.vs, far_off[i], STATUS_INVALID_PARAMETER);
        TESS_BAD(tess_packet.draw.ps, far_off[i], STATUS_INVALID_PARAMETER);
        TESS_BAD(tess_packet.draw.buffers[0].allocation, far_off[i], STATUS_INVALID_PARAMETER);
        TESS_BAD(tess_packet.hs, far_off[i], STATUS_INVALID_PARAMETER);
        TESS_BAD(tess_packet.ds, far_off[i], STATUS_INVALID_PARAMETER);
    }
    TESS_BAD(tess_packet.hs, 5, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.ds, 4, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.hs, 1, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.ds, 0, STATUS_INVALID_PARAMETER);
    /* The draw outside the encoder's one profile. */
    TESS_BAD(tess_packet.draw.topology, 4, STATUS_NOT_SUPPORTED);
    TESS_BAD(tess_packet.draw.topology, 99, STATUS_NOT_SUPPORTED);
    TESS_BAD(tess_packet.draw.count, 6, STATUS_NOT_SUPPORTED);
    TESS_BAD(tess_packet.draw.first, 1, STATUS_NOT_SUPPORTED);
    TESS_BAD(tess_packet.draw.instances, 2, STATUS_NOT_SUPPORTED);
    TESS_BAD(tess_packet.draw.first_instance, 1, STATUS_NOT_SUPPORTED);
    TESS_BAD(tess_packet.draw.blend.write_mask, 7, STATUS_NOT_SUPPORTED);
    TESS_BAD(tess_packet.draw.flags, OSVGPU_DRAW_WIREFRAME, STATUS_NOT_SUPPORTED);
    TESS_BAD(tess_packet.draw.buffers[0].stride, 32, STATUS_NOT_SUPPORTED);
    TESS_BAD(tess_packet.draw.attributes[0].per_instance, 1, STATUS_NOT_SUPPORTED);
    TESS_BAD(tess_packet.draw.width, 33, STATUS_INVALID_PARAMETER);
    /* The pair and the two program descriptions. */
    TESS_BAD(tess_packet.input_control_points, 4, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.output_control_points, 32, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.control_point_register, 1, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.control_point_mask, 7, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.outer_factor_count, 4, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.inner_factor_count, 0, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.tessellator_domain, 3, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.partitioning, 2, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.output_primitive, 4, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.hull.gprs, 0, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.hull.gprs, 256, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.domain.gprs, 0xffffffffu, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.hull.code_bytes, 0, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.hull.code_bytes, 288, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.hull.code_bytes, 320, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.domain.code_bytes, 0xfffffff0u, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.hull.sph[0], tess_packet.domain.sph[0], STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.hull.sph[1], 4u << 24, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.hull.sph[2], 4u << 24, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.domain.sph[0], tess_packet.domain.sph[0] | 0x10000u,
        STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.domain.sph[1], 16, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_packet.domain.sph[3], 1, STATUS_INVALID_PARAMETER);
    /* What the allocation list and the allocations say. */
    static const UINT written[] = {0, 4, 5};
    for (UINT i = 0; i < RTL_NUMBER_OF(written); ++i) {
        /* The target not marked as written, then a shader image marked so. */
        refs[written[i]].WriteOperation ^= 1;
        tess_refused_at(__LINE__, STATUS_INVALID_PARAMETER);
        refs[written[i]].WriteOperation ^= 1;
        ++refusals;
    }
    TESS_BAD(backing[4].gpu_virtual_address, backing[1].gpu_virtual_address,
        STATUS_INVALID_PARAMETER);
    TESS_BAD(backing[5].gpu_virtual_address, backing[0].gpu_virtual_address,
        STATUS_INVALID_PARAMETER);
    TESS_BAD(backing[4].gpu_virtual_address, 0, STATUS_INVALID_PARAMETER);
    TESS_BAD(backing[4].desc.flags, 0, STATUS_INVALID_PARAMETER);
    TESS_BAD(backing[5].desc.width, 128 + 320 - 16, STATUS_INVALID_PARAMETER);
    TESS_BAD(backing[5].backing_mdl, NULL, STATUS_INVALID_PARAMETER);
    TESS_BAD(tess_args.DmaSize, (UINT)(words * 4 - 1), STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);
    tess_args.pDmaBuffer = p->dma;
    memset(p->dma, 0xa5, sizeof(p->dma));
    memset(&p->private, 0, sizeof(p->private));
    CHECK(osvgpu_wddm_render_clear(&context, &tess_args) == STATUS_SUCCESS);
    CHECK(p->private.magic == OSVGPU_WDDM_DMA_PRIVATE_MAGIC &&
        p->private.size == sizeof(p->private) && p->private.dma_buffer == p->dma &&
        p->private.dma_bytes == words * 4 && !p->private.has_textures && !p->private.reserved);
    CHECK(!memcmp(p->dma, p->expected, words * 4) && p->dma[words] == 0xa5a5a5a5);
    CHECK(tess_args.pDmaBuffer == p->dma + words && tess_args.pCommand == &tess_packet &&
        !tess_args.MultipassOffset && tess_args.pPatchLocationListOut == sites);
    printf("tessellation draw: %zu DMA bytes matched the encoder's; %u refusals preserved "
        "cursors\n", words * 4, refusals);
#endif
    CHECK(allocations == frees);
    allocations = pool_before;
    frees = frees_before;
}

static void geometry_draw(void)
{
    struct osvgpu_wddm_geometry_draw packet = {
        .draw = {
            .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
            .size = sizeof(packet), .operation = OSVGPU_WDDM_COMMAND_GEOMETRY_DRAW,
            .width = 32, .height = 16, .pitch = 128, .format = 28,
            .vs = 1, .ps = 2, .vs_bytes = 80, .ps_bytes = 112, .vs_gprs = 8, .ps_gprs = 8,
            .topology = 4, .count = 3, .instances = 1, .blend = {.write_mask = 15},
            .viewport_scale = {0x41800000, 0xc1000000, 0x3f800000},
            .viewport_offset = {0x41800000, 0x41000000}, .depth_max = 0x3f800000,
            .buffer_count = 1, .attribute_count = 1,
            .buffers = {{3, 0, 16, 0}}, .attributes = {{0, 0, 0, 2, 0, 0}},
        },
        .gs = 4, .gs_bytes = 304, .gs_gprs = 8,
    };
    for (UINT i = 0; i < 5; ++i) {
        backing[i].magic = OSVGPU_WDDM_ALLOCATION_MAGIC;
        backing[i].backing_mdl = &mdls[i];
        backing[i].gpu_virtual_address = 0x130010000ULL + i * 4096;
        backing[i].desc.allocation_bytes = mdls[i].ByteCount = 4096;
        backing[i].desc.flags = i ? OSVGPU_UMD_RESOURCE_BUFFER : 0;
        backing[i].desc.width = i ? 128 + (i == 4 ? packet.gs_bytes : 256) : 32;
        backing[i].desc.height = i ? 1 : 16;
        backing[i].desc.pitch = i ? backing[i].desc.width : 128;
        backing[i].desc.format = i ? 0 : 28;
        refs[i].hDeviceSpecificAllocation = &backing[i];
        refs[i].WriteOperation = i == 0;
        views[i] = (struct osvgpu_draw_allocation){
            backing[i].gpu_virtual_address, backing[i].desc.allocation_bytes,
            backing[i].desc.flags, backing[i].desc.width, backing[i].desc.height,
            backing[i].desc.pitch, backing[i].desc.format,
        };
    }
    struct test_submission *p = &packets[1];
    DXGKARG_RENDER args = {
        .pCommand = &packet, .CommandLength = sizeof(packet),
        .pDmaBuffer = p->dma, .DmaSize = sizeof(p->dma),
        .pDmaBufferPrivateData = &p->private, .DmaBufferPrivateDataSize = sizeof(p->private),
        .pAllocationList = refs, .AllocationListSize = 5,
        .pPatchLocationListOut = sites, .PatchLocationListOutSize = RTL_NUMBER_OF(sites),
    };
    struct osvgpu_wddm_draw plain = packet.draw;
    plain.operation = OSVGPU_WDDM_COMMAND_DRAW;
    plain.size = sizeof(plain);
    size_t plain_words;
    CHECK(!osvgpu_encode_c997_draw(&plain, views, 4, p->expected,
        RTL_NUMBER_OF(p->expected), &plain_words));
    args.pCommand = &plain;
    args.CommandLength = sizeof(plain);
    args.AllocationListSize = 4;
    CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
    CHECK(p->private.dma_bytes == plain_words * 4 && !memcmp(p->dma, p->expected, plain_words * 4));
    printf("ordinary draw: %zu DMA bytes matched\n", plain_words * 4);
    args.pCommand = &packet;
    args.CommandLength = sizeof(packet);
    args.AllocationListSize = 5;
    args.pDmaBuffer = p->dma;
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
    size_t words;
    CHECK(!osvgpu_encode_c997_geometry_draw(&packet, sizeof(packet), views, 5, 1,
        p->expected, RTL_NUMBER_OF(p->expected), &words));
    CHECK(words > plain_words);
    args.CommandLength--;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    args.CommandLength++;
    packet.draw.size--;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    packet.draw.size++;
    args.AllocationListSize--;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    args.AllocationListSize++;
    packet.gs = 5;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    packet.gs = 4;
    backing[4].desc.width -= 16;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    backing[4].desc.width += 16;
    refs[4].WriteOperation = 1;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    refs[4].WriteOperation = 0;
    backing[4].gpu_virtual_address = backing[1].gpu_virtual_address;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    backing[4].gpu_virtual_address = views[4].gpu_va;
    args.DmaSize = words * 4 - 1;
    check_render_failure(&args, STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);
    args.DmaSize++;
    CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
    CHECK(p->private.magic == OSVGPU_WDDM_DMA_PRIVATE_MAGIC &&
        p->private.size == sizeof(p->private) && p->private.dma_buffer == p->dma &&
        p->private.dma_bytes == words * 4 && !p->private.has_textures && !p->private.reserved);
    CHECK(!memcmp(p->dma, p->expected, words * 4) && p->dma[words] == 0xa5a5a5a5);
    CHECK(args.pDmaBuffer == p->dma + words && args.pCommand == &packet &&
        !args.MultipassOffset && args.pDmaBufferPrivateData == &p->private &&
        args.pPatchLocationListOut == sites && !memcmp(sites, sentinel, sizeof(sites)));
    printf("geometry draw: %zu DMA bytes matched; packet length, reference count, GS index, "
        "shader span, write role, alias and DMA capacity rejections preserved cursors\n", words * 4);
#else
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    printf("geometry draw: default gate rejected packet and preserved cursors\n");
#endif
    CHECK(allocations == frees);
}

/* Cards #195, #260 and #294: linear BC1_UNORM, BC1_UNORM_SRGB and BC3_UNORM
 * views through the miniport's whole textured Render, on both stages, at slots
 * and with samplers the narrow profiles refused.
 * Allocation 0 is the target, 1 to 3 the programs and vertices, 4 the texture. */
static struct osvgpu_wddm_textured_draw bc_packet;
static void counted_setup(UINT i, ULONGLONG va, ULONG bytes, ULONG flags, ULONG width,
    ULONG height, ULONG pitch, ULONG format, BOOLEAN write);
static NTSTATUS bc_render(DXGKARG_RENDER *args, UINT stage, UINT slot, ULONG format,
    ULONG samplers, ULONG unbound_slot0_index)
{
    memset(&bc_packet.textures, 0, sizeof(bc_packet.textures));
    bc_packet.textures.srv_mask[stage][slot / 32] = 1u << (slot % 32);
    bc_packet.textures.allocations[stage][slot] = 4;
    bc_packet.textures.views[stage][slot] = (struct osvgpu_buffer_view){format, 0, 1};
    bc_packet.textures.sampler_mask[stage] = samplers;
    if (samplers)
        bc_packet.textures.samplers[stage][0] =
            (struct osvgpu_texture_sampler){0, 0, 3, 3, 3, 0, 0, 0, 0};
    if (stage != 1 || slot)
        bc_packet.textures.allocations[1][0] = unbound_slot0_index;
    struct test_submission *p = &packets[1];
    memset(&p->private, 0, sizeof(p->private));
    args->pDmaBuffer = p->dma;
    /* The mock pool never reuses a slot. A render frees what it takes, so its
     * slots are given back. */
    const UINT allocated_before = allocations, freed_before = frees;
    const NTSTATUS status = osvgpu_wddm_render_clear(&context, args);
    CHECK(allocations - allocated_before == frees - freed_before);
    allocations = allocated_before;
    frees = freed_before;
    return status;
}

static void bc_texture(UINT i, ULONG format)
{
    const ULONG storage = osvgpu_bc_block_bytes(format) == 8 ?
        OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB : OSVGPU_UMD_RESOURCE_LINEAR_BC3;
    struct osvgpu_mip_layout layout;
    CHECK(!osvgpu_bc_layout_make_storage(format, 4, 4, 1, storage, &layout));
    counted_setup(i, 0x130040000ULL, osvgpu_bc3_allocation_bytes(&layout),
        storage | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT), 4, 4,
        layout.levels[0].row_bytes, format, FALSE);
    backing[i].desc.version = OSVGPU_UMD_RESOURCE_VERSION;
}

static void bc_draws(void)
{
    memset(&bc_packet, 0, sizeof(bc_packet));
    bc_packet.draw = (struct osvgpu_wddm_draw){
        .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = sizeof(bc_packet), .operation = OSVGPU_WDDM_COMMAND_TEXTURED_DRAW,
        .width = 32, .height = 16, .pitch = 128, .format = 28,
        .vs = 1, .ps = 2, .vs_bytes = 80, .ps_bytes = 112, .vs_gprs = 8, .ps_gprs = 8,
        .topology = 4, .count = 3, .instances = 1, .blend = {.write_mask = 15},
        .viewport_scale = {0x41800000, 0xc1000000, 0x3f800000},
        .viewport_offset = {0x41800000, 0x41000000}, .depth_max = 0x3f800000,
        .buffer_count = 1, .attribute_count = 1,
        .buffers = {{3, 0, 16, 0}}, .attributes = {{0, 0, 0, 2, 0, 0}},
    };
    for (UINT i = 0; i < 4; ++i)
        counted_setup(i, 0x130010000ULL + i * 4096, 4096, i ? OSVGPU_UMD_RESOURCE_BUFFER : 0,
            i ? 384 : 32, i ? 1 : 16, i ? 384 : 128, i ? 0 : 28, i == 0);
    DXGKARG_RENDER args = {
        .pCommand = &bc_packet, .CommandLength = sizeof(bc_packet),
        .DmaSize = sizeof(packets[1].dma),
        .pDmaBufferPrivateData = &packets[1].private,
        .DmaBufferPrivateDataSize = sizeof(packets[1].private),
        .pAllocationList = refs, .AllocationListSize = 5,
        .pPatchLocationListOut = sites, .PatchLocationListOutSize = RTL_NUMBER_OF(sites),
    };
    static const struct { UINT slot; ULONG samplers; } admitted[] = {
        {0, 1}, {0, 0}, {1, 0}, {7, 0}, {7, 1}, {127, 0},
    };
    /* What the unbound slot 0 may hold: the target, one past the list, one past
     * the 63-entry array, and an index far outside mapped memory. */
    static const ULONG unbound[] = {0, 5, 500, 0x40000000u};
    static const ULONG formats[] = {OSVGPU_DXGI_FORMAT_BC1_UNORM, OSVGPU_DXGI_FORMAT_BC3_UNORM,
        OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB};
    for (UINT f = 0; f < RTL_NUMBER_OF(formats); ++f) {
        const ULONG format = formats[f];
        bc_texture(4, format);
        for (UINT c = 0; c < RTL_NUMBER_OF(admitted); ++c)
            for (UINT u = 0; u < RTL_NUMBER_OF(unbound); ++u) {
                bc3_traced_va = 0;
                bc3_traces = 0;
                memset(bc3_traced_tic, 0, sizeof(bc3_traced_tic));
                bc1_traced_va = 0;
                bc1_traces = 0;
                CHECK(bc_render(&args, 1, admitted[c].slot, format, admitted[c].samplers,
                    unbound[u]) == STATUS_SUCCESS);
                CHECK(packets[1].private.has_textures == 1);
                /* The BC1 sRGB trace is for slot 0 alone, and only when bound. */
                if (format == OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB && !admitted[c].slot)
                    CHECK(bc1_traces == 1 && bc1_traced_va == backing[4].gpu_virtual_address);
                else
                    CHECK(!bc1_traces);
                if (format != OSVGPU_DXGI_FORMAT_BC3_UNORM) {
                    CHECK(!bc3_traces);
                    continue;
                }
                /* The BC3 traces name the slot that is bound, never slot 0's
                 * unchecked index. */
                CHECK(bc3_traces == 1 && bc3_traced_va == backing[4].gpu_virtual_address);
                CHECK(!memcmp(bc3_traced_tic,
                    packets[1].private.textures.textures[128 + admitted[c].slot],
                    sizeof(bc3_traced_tic)) && bc3_traced_tic[0]);
            }
        /* The vertex stage, at the same slots (card #294). Pixel slot 0 is
         * unbound here, so its unchecked index takes every value again; no
         * trace is written, as both read the pixel pool. */
        for (UINT c = 0; c < RTL_NUMBER_OF(admitted); ++c)
            for (UINT u = 0; u < RTL_NUMBER_OF(unbound); ++u) {
                bc3_traces = 0;
                bc1_traces = 0;
                CHECK(bc_render(&args, 0, admitted[c].slot, format, admitted[c].samplers,
                    unbound[u]) == STATUS_SUCCESS);
                CHECK(packets[1].private.has_textures == 1);
                CHECK(!bc3_traces && !bc1_traces);
                /* Vertex slot n has pool entry n; it names this texture. */
                const ULONG *tic = packets[1].private.textures.textures[admitted[c].slot];
                CHECK(tic[0] && tic[1] == (ULONG)backing[4].gpu_virtual_address);
            }
    }
    /* The miniport's own rule for a linear BC1 texture, UNORM or sRGB: one the
     * list marks as written, and an allocation in the list that no slot binds,
     * are refused. */
    static const ULONG bc1_formats[] = {OSVGPU_DXGI_FORMAT_BC1_UNORM,
        OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB};
    for (UINT f = 0; f < RTL_NUMBER_OF(bc1_formats); ++f) {
        bc_texture(4, bc1_formats[f]);
        refs[4].WriteOperation = 1;
        CHECK(bc_render(&args, 1, 7, bc1_formats[f], 0, 0) == STATUS_NOT_SUPPORTED);
        CHECK(bc_render(&args, 0, 7, bc1_formats[f], 0, 0) == STATUS_NOT_SUPPORTED);
        refs[4].WriteOperation = 0;
        memset(&bc_packet.textures, 0, sizeof(bc_packet.textures));
        packets[1].private.magic = 0;
        args.pDmaBuffer = packets[1].dma;
        CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_NOT_SUPPORTED);
    }
    printf("BC1 UNORM and sRGB, BC3 UNORM miniport draws: vertex and pixel slots 0, 1, 7 and 127, "
        "with and without a sampler, accepted; unchecked pixel slot-0 indices never read; refusals kept\n");
}

/* Card #302: an anisotropic sampler over an A8 or R8 view through the
 * miniport's whole textured Render. `views` binds that many slots, from
 * `slot`, to allocation 4. */
static NTSTATUS aniso_render(DXGKARG_RENDER *args, UINT stage, UINT slot, UINT views_bound,
    ULONG mode, ULONG unbound_slot0_index)
{
    memset(&bc_packet.textures, 0, sizeof(bc_packet.textures));
    for (UINT i = slot; i < slot + views_bound; ++i) {
        bc_packet.textures.srv_mask[stage][i / 32] |= 1u << (i % 32);
        bc_packet.textures.allocations[stage][i] = 4;
    }
    bc_packet.textures.sampler_mask[stage] = 1;
    bc_packet.textures.samplers[stage][0] =
        (struct osvgpu_texture_sampler){1, 1, 3, 3, 3, mode, 0, 4095, 0};
    if (stage != 1 || slot)
        bc_packet.textures.allocations[1][0] = unbound_slot0_index;
    struct test_submission *p = &packets[1];
    memset(&p->private, 0, sizeof(p->private));
    args->pDmaBuffer = p->dma;
    const UINT allocated_before = allocations, freed_before = frees;
    const NTSTATUS status = osvgpu_wddm_render_clear(&context, args);
    CHECK(allocations - allocated_before == frees - freed_before);
    allocations = allocated_before;
    frees = freed_before;
    return status;
}

static void byte_aniso_draws(void)
{
    /* bc_draws has left bc_packet's draw and allocations 0 to 3 set up. */
    DXGKARG_RENDER args = {
        .pCommand = &bc_packet, .CommandLength = sizeof(bc_packet),
        .DmaSize = sizeof(packets[1].dma),
        .pDmaBufferPrivateData = &packets[1].private,
        .DmaBufferPrivateDataSize = sizeof(packets[1].private),
        .pAllocationList = refs, .AllocationListSize = 5,
        .pPatchLocationListOut = sites, .PatchLocationListOutSize = RTL_NUMBER_OF(sites),
    };
    static const ULONG formats[] = {OSVGPU_ESCAPE_FORMAT_A8_UNORM,
        OSVGPU_ESCAPE_FORMAT_R8_UNORM};
    static const ULONG unbound[] = {0, 5, 500, 0x40000000u};
    static const UINT slots[] = {0, 7, 127};
    /* 4x: the third of the extended modes. */
    const ULONG four = OSVGPU_SAMPLER_ANISO_BASE + 2;
    for (UINT f = 0; f < RTL_NUMBER_OF(formats); ++f) {
        counted_setup(4, 0x130040000ULL, 4096, 0, 64, 64, 64, formats[f], FALSE);
        backing[4].desc.version = OSVGPU_UMD_RESOURCE_VERSION;
        for (UINT c = 0; c < RTL_NUMBER_OF(slots); ++c)
            for (UINT u = 0; u < RTL_NUMBER_OF(unbound); ++u) {
                CHECK(aniso_render(&args, 1, slots[c], 1, four, unbound[u]) == STATUS_SUCCESS);
                const ULONG *tic = packets[1].private.textures.textures[128 + slots[c]];
                CHECK(packets[1].private.has_textures == 1 && tic[0] &&
                      tic[1] == (ULONG)backing[4].gpu_virtual_address);
                /* The ratio reaches the sampler the GPU reads. */
                CHECK(((packets[1].private.textures.samplers[16][0] >> 20) & 7u) == 2u);
            }
        CHECK(aniso_render(&args, 1, 0, 1, OSVGPU_SAMPLER_MIP_LINEAR_ANISO_16, 0) ==
              STATUS_SUCCESS);
        /* Two views and the vertex stage stay refused; two views with a
         * trilinear sampler do not. */
        CHECK(!NT_SUCCESS(aniso_render(&args, 1, 0, 2, four, 0)));
        CHECK(!NT_SUCCESS(aniso_render(&args, 1, 0, 2, OSVGPU_SAMPLER_MIP_LINEAR_ANISO_16, 0)));
        CHECK(!NT_SUCCESS(aniso_render(&args, 0, 0, 1, four, 0)));
        CHECK(aniso_render(&args, 1, 0, 2, 2, 0) == STATUS_SUCCESS);
    }
    /* BGRX8 storage is sampled, but takes no anisotropic sampler here. */
    counted_setup(4, 0x130040000ULL, 16384, 0, 64, 64, 256, OSVGPU_DXGI_FORMAT_BGRX8_UNORM,
        FALSE);
    backing[4].desc.version = OSVGPU_UMD_RESOURCE_VERSION;
    CHECK(aniso_render(&args, 1, 0, 1, 2, 0) == STATUS_SUCCESS);
    CHECK(!NT_SUCCESS(aniso_render(&args, 1, 0, 1, four, 0)));
    puts("A8 and R8 anisotropic miniport draws: one pixel view at slots 0, 7 and 127 accepted, "
         "4x and the pitch-linear 16x; two views, the vertex stage and BGRX8 refused");
}

/* Card #335: the cube view of an FP16 six-face allocation through the
 * miniport's whole textured Render. cube_render binds pixel slot `slot` to
 * allocation `index` with `view`; the slot's neighbours stay unbound. */
static NTSTATUS cube_render(DXGKARG_RENDER *args, UINT stage, UINT slot, ULONG index,
    struct osvgpu_buffer_view view, ULONG unbound_slot0_index)
{
    memset(&bc_packet.textures, 0, sizeof(bc_packet.textures));
    bc_packet.textures.srv_mask[stage][slot / 32] = 1u << (slot % 32);
    bc_packet.textures.allocations[stage][slot] = index;
    bc_packet.textures.views[stage][slot] = view;
    bc_packet.textures.sampler_mask[stage] = 1;
    bc_packet.textures.samplers[stage][0] =
        (struct osvgpu_texture_sampler){1, 1, 3, 3, 3, 2, 0, 4095, 0};
    if (stage != 1 || slot)
        bc_packet.textures.allocations[1][0] = unbound_slot0_index;
    struct test_submission *p = &packets[1];
    memset(&p->private, 0, sizeof(p->private));
    args->pDmaBuffer = p->dma;
    const UINT allocated_before = allocations, freed_before = frees;
    const NTSTATUS status = osvgpu_wddm_render_clear(&context, args);
    CHECK(allocations - allocated_before == frees - freed_before);
    allocations = allocated_before;
    frees = freed_before;
    return status;
}

static void cube_view_draws(void)
{
    /* bc_draws has left bc_packet's draw and allocations 0 to 3 set up. */
    DXGKARG_RENDER args = {
        .pCommand = &bc_packet, .CommandLength = sizeof(bc_packet),
        .DmaSize = sizeof(packets[1].dma),
        .pDmaBufferPrivateData = &packets[1].private,
        .DmaBufferPrivateDataSize = sizeof(packets[1].private),
        .pAllocationList = refs, .AllocationListSize = 5,
        .pPatchLocationListOut = sites, .PatchLocationListOutSize = RTL_NUMBER_OF(sites),
    };
    struct osvgpu_mip_layout layout;
    uint32_t bytes = 0;
    /* Six faces take at most five levels: an array has at most 32 subresources. */
    CHECK(!osvgpu_color_array_layout_make(OSVGPU_DXGI_FORMAT_RGBA16_FLOAT, 64, 64, 5, 6,
        &layout, &bytes));
    const ULONG storage = OSVGPU_UMD_RESOURCE_TILED_MIPS | OSVGPU_UMD_RESOURCE_TILED_ARRAY |
        (6u << OSVGPU_UMD_RESOURCE_LAYER_SHIFT) | (5u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    counted_setup(4, 0x130040000ULL, bytes, storage, 64, 64, layout.levels[0].row_bytes,
        OSVGPU_DXGI_FORMAT_RGBA16_FLOAT, FALSE);
    backing[4].desc.version = OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION;
    const struct osvgpu_buffer_view whole = {OSVGPU_TEXTURE_FP16_CUBE_VIEW, 0, 5};
    static const UINT slots[] = {0, 7, 127};
    static const ULONG unbound[] = {0, 4, 5, 500, 0x40000000u};
#if OSVGPU_INTERNAL_FP16_CUBE_STORAGE
    for (UINT c = 0; c < RTL_NUMBER_OF(slots); ++c)
        for (UINT u = 0; u < RTL_NUMBER_OF(unbound); ++u) {
            CHECK(cube_render(&args, 1, slots[c], 4, whole, unbound[u]) == STATUS_SUCCESS);
            const ULONG *tic = packets[1].private.textures.textures[128 + slots[c]];
            /* This texture, as a cube (type 3) with mips 0 to 4. */
            CHECK(packets[1].private.has_textures == 1 &&
                  tic[1] == (ULONG)backing[4].gpu_virtual_address &&
                  ((tic[4] >> 23) & 15u) == 3u && tic[7] == (4u << 4));
        }
    /* A narrowed mip range keeps the level-zero address. */
    CHECK(cube_render(&args, 1, 0, 4, (struct osvgpu_buffer_view)
        {OSVGPU_TEXTURE_FP16_CUBE_VIEW, 2, 3}, 0) == STATUS_SUCCESS);
    CHECK(packets[1].private.textures.textures[128][1] ==
          (ULONG)backing[4].gpu_virtual_address &&
          packets[1].private.textures.textures[128][7] == (2u | (4u << 4)));
    /* The miniport's own rule: the cube is only read, and only where a bound
     * pixel slot names it through the cube view. */
    refs[4].WriteOperation = 1;
    CHECK(cube_render(&args, 1, 0, 4, whole, 0) == STATUS_NOT_SUPPORTED);
    refs[4].WriteOperation = 0;
    CHECK(cube_render(&args, 0, 0, 4, whole, 0) == STATUS_NOT_SUPPORTED);
    CHECK(cube_render(&args, 1, 0, 4, (struct osvgpu_buffer_view){0}, 0) ==
          STATUS_NOT_SUPPORTED);
    CHECK(cube_render(&args, 1, 0, 4, (struct osvgpu_buffer_view)
        {OSVGPU_TEXTURE_ARRAY_VIEW, 0, (1u << 16) | 1u}, 0) == STATUS_NOT_SUPPORTED);
    /* In the list, bound by no slot: an unbound slot that holds its index and
     * the cube view does not count. */
    memset(&bc_packet.textures, 0, sizeof(bc_packet.textures));
    bc_packet.textures.allocations[1][3] = 4;
    bc_packet.textures.views[1][3] = whole;
    memset(&packets[1].private, 0, sizeof(packets[1].private));
    args.pDmaBuffer = packets[1].dma;
    CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_NOT_SUPPORTED);
    /* What the shared validator refuses behind that rule: levels outside the
     * chain, a cube view of something else, a second view of the cube that is
     * no cube view, and a cube view in the vertex stage beside the pixel one. */
    static const struct osvgpu_buffer_view bad[] = {
        {OSVGPU_TEXTURE_FP16_CUBE_VIEW, 0, 0}, {OSVGPU_TEXTURE_FP16_CUBE_VIEW, 0, 6},
        {OSVGPU_TEXTURE_FP16_CUBE_VIEW, 5, 1}, {OSVGPU_TEXTURE_FP16_CUBE_VIEW, 0xffffffffu, 2},
        {OSVGPU_TEXTURE_FP16_CUBE_VIEW, 1, 0xffffffffu}};
    for (UINT i = 0; i < RTL_NUMBER_OF(bad); ++i)
        CHECK(cube_render(&args, 1, 0, 4, bad[i], 0) == STATUS_INVALID_PARAMETER);
    for (UINT other = 0; other < 3; ++other) {
        (void)cube_render(&args, 1, 0, 4, whole, 0);
        const UINT stage = other == 2 ? 0u : 1u, slot = other == 2 ? 0u : 9u;
        bc_packet.textures.srv_mask[stage][0] |= 1u << slot;
        bc_packet.textures.allocations[stage][slot] = other == 0 ? 1u : 4u;
        bc_packet.textures.views[stage][slot] = other == 1 ?
            (struct osvgpu_buffer_view){0} : whole;
        memset(&packets[1].private, 0, sizeof(packets[1].private));
        args.pDmaBuffer = packets[1].dma;
        CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_INVALID_PARAMETER);
    }
    /* In a batched draw the last allocation is the miniport's copy target, not
     * one of the draw's. The rule itself refuses a cube there; the validator
     * behind it would answer STATUS_INVALID_PARAMETER (card #353). */
    bc_packet.draw.flags |= OSVGPU_DRAW_BATCHED_BACKING;
    CHECK(cube_render(&args, 1, 0, 4, whole, 0) == STATUS_NOT_SUPPORTED);
    bc_packet.draw.flags &= ~OSVGPU_DRAW_BATCHED_BACKING;
    CHECK(cube_render(&args, 1, 0, 4, whole, 0) == STATUS_SUCCESS);
    /* A cube view names nothing but the FP16 cube: not a 2D texture, and not
     * six faces of RGBA8. */
    counted_setup(4, 0x130040000ULL, 4096, 0, 32, 32, 128, 28, FALSE);
    backing[4].desc.version = OSVGPU_UMD_RESOURCE_VERSION;
    CHECK(cube_render(&args, 1, 0, 4, (struct osvgpu_buffer_view){0}, 0) == STATUS_SUCCESS);
    CHECK(cube_render(&args, 1, 0, 4, whole, 0) == STATUS_INVALID_PARAMETER);
    CHECK(!osvgpu_color_array_layout_make(28, 64, 64, 5, 6, &layout, &bytes));
    counted_setup(4, 0x130040000ULL, bytes, storage, 64, 64, layout.levels[0].row_bytes,
        28, FALSE);
    backing[4].desc.version = OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION;
    CHECK(cube_render(&args, 1, 0, 4, whole, 0) == STATUS_INVALID_PARAMETER);
    puts("FP16 cube view miniport draws: pixel slots 0, 7 and 127 and a narrowed mip range "
         "accepted; writes, the vertex stage, other views and unbound slots refused");
#else
    for (UINT c = 0; c < RTL_NUMBER_OF(slots); ++c)
        for (UINT u = 0; u < RTL_NUMBER_OF(unbound); ++u)
            CHECK(cube_render(&args, 1, slots[c], 4, whole, unbound[u]) == STATUS_NOT_SUPPORTED);
    /* Nor does the shared validator make a header for the view. */
    counted_setup(4, 0x130040000ULL, 4096, 0, 32, 32, 128, 28, FALSE);
    backing[4].desc.version = OSVGPU_UMD_RESOURCE_VERSION;
    CHECK(cube_render(&args, 1, 0, 4, (struct osvgpu_buffer_view){0}, 0) == STATUS_SUCCESS);
    CHECK(cube_render(&args, 1, 0, 4, whole, 0) == STATUS_INVALID_PARAMETER);
    puts("FP16 cube view miniport draws: refused without the storage switch");
#endif
}

/* Card #353: the miniport's rule for a BGRA8 tiled array in a textured draw.
 * Without both array switches it refuses the allocation. With them the draw may
 * only read it, as the array view in pixel slot 0, the one pixel binding. */
static void bgra_array_draws(void)
{
    /* bc_draws has left bc_packet's draw and allocations 0 to 3 set up. */
    DXGKARG_RENDER args = {
        .pCommand = &bc_packet, .CommandLength = sizeof(bc_packet),
        .DmaSize = sizeof(packets[1].dma),
        .pDmaBufferPrivateData = &packets[1].private,
        .DmaBufferPrivateDataSize = sizeof(packets[1].private),
        .pAllocationList = refs, .AllocationListSize = 5,
        .pPatchLocationListOut = sites, .PatchLocationListOutSize = RTL_NUMBER_OF(sites),
    };
    struct osvgpu_mip_layout layout;
    uint32_t bytes = 0;
    CHECK(!osvgpu_color_array_layout_make(OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM, 64, 64, 1, 2,
        &layout, &bytes));
    counted_setup(4, 0x130040000ULL, bytes, OSVGPU_UMD_RESOURCE_TILED_MIPS |
        OSVGPU_UMD_RESOURCE_TILED_ARRAY | (2u << OSVGPU_UMD_RESOURCE_LAYER_SHIFT) |
        (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT), 64, 64, layout.levels[0].row_bytes,
        OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM, FALSE);
    backing[4].desc.version = OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION;
    /* In the list and bound by no slot, read or written: only this rule looks
     * at such an allocation. */
    for (UINT write = 0; write < 2; ++write) {
        memset(&bc_packet.textures, 0, sizeof(bc_packet.textures));
        memset(&packets[1].private, 0, sizeof(packets[1].private));
        args.pDmaBuffer = packets[1].dma;
        refs[4].WriteOperation = write;
        CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_NOT_SUPPORTED);
    }
    refs[4].WriteOperation = 0;
    const struct osvgpu_buffer_view whole = osvgpu_array_view(0, 2, 0, 1);
#if OSVGPU_BGRA_SRGB_ARRAY_SAMPLE_BUILD
    CHECK(cube_render(&args, 1, 0, 4, whole, 0) == STATUS_SUCCESS);
    CHECK(packets[1].private.has_textures == 1 &&
          packets[1].private.textures.textures[128][1] ==
              (ULONG)backing[4].gpu_virtual_address);
    refs[4].WriteOperation = 1;
    CHECK(cube_render(&args, 1, 0, 4, whole, 0) == STATUS_NOT_SUPPORTED);
    refs[4].WriteOperation = 0;
    CHECK(cube_render(&args, 1, 7, 4, whole, 0) == STATUS_NOT_SUPPORTED);
    CHECK(cube_render(&args, 0, 0, 4, whole, 0) == STATUS_NOT_SUPPORTED);
    CHECK(cube_render(&args, 1, 0, 4, (struct osvgpu_buffer_view){0}, 0) ==
          STATUS_NOT_SUPPORTED);
    /* The binding names another allocation: the listed array is unread. */
    CHECK(cube_render(&args, 1, 0, 1, whole, 0) == STATUS_NOT_SUPPORTED);
    /* The right slot 0 beside a second pixel binding. */
    (void)cube_render(&args, 1, 0, 4, whole, 0);
    bc_packet.textures.srv_mask[1][0] |= 1u << 7;
    bc_packet.textures.allocations[1][7] = 1;
    memset(&packets[1].private, 0, sizeof(packets[1].private));
    args.pDmaBuffer = packets[1].dma;
    CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_NOT_SUPPORTED);
    /* As for the cube: the rule itself refuses a batched draw's copy target. */
    bc_packet.draw.flags |= OSVGPU_DRAW_BATCHED_BACKING;
    CHECK(cube_render(&args, 1, 0, 4, whole, 0) == STATUS_NOT_SUPPORTED);
    bc_packet.draw.flags &= ~OSVGPU_DRAW_BATCHED_BACKING;
    CHECK(cube_render(&args, 1, 0, 4, whole, 0) == STATUS_SUCCESS);
    puts("BGRA8 array miniport draws: the one-pixel-binding array view accepted; unbound "
         "listing, writes, other slots, a second pixel binding, the vertex stage, a plain view "
         "and a batched copy target refused");
#else
    CHECK(cube_render(&args, 1, 0, 4, whole, 0) == STATUS_NOT_SUPPORTED);
    puts("BGRA8 array miniport draws: refused without the array switches");
#endif
}

/* Card #246: a smaller level of a linear BGRA8 chain through the miniport's
 * whole textured Render. The level is the packet's only word; the address in
 * the pool comes from the miniport's own record of the allocation. */
static NTSTATUS level_render(DXGKARG_RENDER *args, UINT stage, ULONG index, ULONG level,
    ULONG count)
{
    memset(&bc_packet.textures, 0, sizeof(bc_packet.textures));
    bc_packet.textures.srv_mask[stage][0] = 1;
    bc_packet.textures.allocations[stage][0] = index;
    bc_packet.textures.views[stage][0] = (struct osvgpu_buffer_view){
        OSVGPU_TEXTURE_LINEAR_LEVEL_VIEW, level, count};
    bc_packet.textures.sampler_mask[stage] = 1;
    bc_packet.textures.samplers[stage][0] =
        (struct osvgpu_texture_sampler){0, 0, 3, 3, 3, 0, 0, 0, 0};
    struct test_submission *p = &packets[1];
    memset(&p->private, 0, sizeof(p->private));
    args->pDmaBuffer = p->dma;
    return osvgpu_wddm_render_clear(&context, args);
}

static void level_view_draws(void)
{
    /* bc_draws has left bc_packet's draw and allocations 0 to 3 set up. */
    DXGKARG_RENDER args = {
        .pCommand = &bc_packet, .CommandLength = sizeof(bc_packet),
        .DmaSize = sizeof(packets[1].dma),
        .pDmaBufferPrivateData = &packets[1].private,
        .DmaBufferPrivateDataSize = sizeof(packets[1].private),
        .pAllocationList = refs, .AllocationListSize = 5,
        .pPatchLocationListOut = sites, .PatchLocationListOutSize = RTL_NUMBER_OF(sites),
    };
    /* The pool never hands a slot out twice: give these draws' slots back at
     * the end, once all of them have been freed. */
    const UINT allocated_before = allocations, freed_before = frees;
    /* 65x9: levels at 4608 (32x4), 5632 (16x2), ... 6912 (1x1). */
    counted_setup(4, 0x130040000ULL, 8192, 0, 65, 9, 512,
        OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM, FALSE);
    backing[4].desc.version = OSVGPU_UMD_RESOURCE_VERSION;
#if !OSVGPU_INTERNAL_D3D9_HAL
    /* The default miniport takes no level view, on any stage; the same draw
     * with the plain view of level 0 is what shows the rest of it is good. */
    for (ULONG level = 1; level < 7; ++level)
        CHECK(level_render(&args, 1, 4, level, 1) == STATUS_NOT_SUPPORTED);
    CHECK(level_render(&args, 0, 4, 1, 1) == STATUS_NOT_SUPPORTED);
    memset(&bc_packet.textures, 0, sizeof(bc_packet.textures));
    bc_packet.textures.srv_mask[1][0] = 1;
    bc_packet.textures.allocations[1][0] = 4;
    bc_packet.textures.sampler_mask[1] = 1;
    bc_packet.textures.samplers[1][0] =
        (struct osvgpu_texture_sampler){0, 0, 3, 3, 3, 0, 0, 0, 0};
    memset(&packets[1].private, 0, sizeof(packets[1].private));
    args.pDmaBuffer = packets[1].dma;
    CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
    puts("linear level view miniport draws: refused without the D3D9 switch; "
         "the plain view of the same chain draws");
#else
    static const ULONG offsets[7] = {0, 4608, 5632, 6144, 6400, 6656, 6912};
    for (ULONG level = 1; level < 7; ++level) {
        CHECK(level_render(&args, 1, 4, level, 1) == STATUS_SUCCESS);
        CHECK(packets[1].private.has_textures == 1);
        CHECK(packets[1].private.textures.textures[128][1] ==
              (ULONG)(backing[4].gpu_virtual_address + offsets[level]));
        CHECK((packets[1].private.textures.textures[128][4] & 0xffffu) ==
              (65u >> level) - 1u);
    }
    /* What the packet may not do. */
    CHECK(!NT_SUCCESS(level_render(&args, 1, 4, 0, 1)));
    CHECK(!NT_SUCCESS(level_render(&args, 1, 4, 7, 1)));
    CHECK(!NT_SUCCESS(level_render(&args, 1, 4, 0xffffffffu, 1)));
    CHECK(!NT_SUCCESS(level_render(&args, 1, 4, 1, 2)));
    CHECK(!NT_SUCCESS(level_render(&args, 0, 4, 1, 1)));
    CHECK(!NT_SUCCESS(level_render(&args, 1, 0, 1, 1)));  /* the target */
    CHECK(!NT_SUCCESS(level_render(&args, 1, 5, 1, 1)));  /* past the list */
    CHECK(!NT_SUCCESS(level_render(&args, 1, 0x40000000u, 1, 1)));
    CHECK(!NT_SUCCESS(level_render(&args, 1, 3, 1, 1)));  /* a buffer */
    /* An allocation that ends inside the level, and one that is not BGRA8. */
    counted_setup(4, 0x130040000ULL, 4608, 0, 65, 9, 512,
        OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM, FALSE);
    backing[4].desc.version = OSVGPU_UMD_RESOURCE_VERSION;
    CHECK(!NT_SUCCESS(level_render(&args, 1, 4, 1, 1)));
    counted_setup(4, 0x130040000ULL, 8192, 0, 65, 9, 512, 28, FALSE);
    backing[4].desc.version = OSVGPU_UMD_RESOURCE_VERSION;
    CHECK(!NT_SUCCESS(level_render(&args, 1, 4, 1, 1)));
    printf("linear level view miniport draws: levels 1 to 6 at the miniport's own offsets; "
        "other levels, counts, stages, targets and allocations refused\n");
#endif
    CHECK(allocations - allocated_before == frees - freed_before);
    allocations = allocated_before;
    frees = freed_before;
}

/* OSVGPU_WDDM_COMMAND_COUNTED_DRAW: an occlusion query's draw. The miniport
 * must send the draw's own methods unchanged, with the counter's around them. */
static void counted_setup(UINT i, ULONGLONG va, ULONG bytes, ULONG flags, ULONG width,
    ULONG height, ULONG pitch, ULONG format, BOOLEAN write)
{
    memset(&backing[i], 0, sizeof(backing[i]));
    backing[i].magic = OSVGPU_WDDM_ALLOCATION_MAGIC;
    backing[i].backing_mdl = &mdls[i];
    backing[i].gpu_virtual_address = va;
    backing[i].desc.allocation_bytes = mdls[i].ByteCount = bytes;
    backing[i].desc.flags = flags;
    backing[i].desc.width = width;
    backing[i].desc.height = height;
    backing[i].desc.pitch = pitch;
    backing[i].desc.format = format;
    refs[i].hDeviceSpecificAllocation = &backing[i];
    refs[i].WriteOperation = write;
    views[i] = (struct osvgpu_draw_allocation){va, bytes, flags, width, height, pitch, format};
}

static void counted_draw(void)
{
    struct {
        struct osvgpu_wddm_counted_draw header;
        struct osvgpu_wddm_draw draw;
    } packet = {
        .header = {OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION,
                   sizeof(packet), OSVGPU_WDDM_COMMAND_COUNTED_DRAW, 48, 0},
        .draw = {
            .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
            .size = sizeof(packet.draw), .operation = OSVGPU_WDDM_COMMAND_DRAW,
            .width = 32, .height = 16, .pitch = 128, .format = 28,
            .vs = 1, .ps = 2, .vs_bytes = 80, .ps_bytes = 112, .vs_gprs = 8, .ps_gprs = 8,
            .topology = 4, .count = 3, .instances = 1, .blend = {.write_mask = 15},
            .viewport_scale = {0x41800000, 0xc1000000, 0x3f800000},
            .viewport_offset = {0x41800000, 0x41000000}, .depth_max = 0x3f800000,
            .buffer_count = 1, .attribute_count = 1,
            .buffers = {{3, 0, 16, 0}}, .attributes = {{0, 0, 0, 2, 0, 0}},
        },
    };
    for (UINT i = 0; i < 4; ++i)
        counted_setup(i, 0x130010000ULL + i * 4096, 4096, i ? OSVGPU_UMD_RESOURCE_BUFFER : 0,
            i ? 384 : 32, i ? 1 : 16, i ? 384 : 128, i ? 0 : 28, i == 0);
    counted_setup(4, 0x130028000ULL, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 4096, 1, 4096, 0, TRUE);
    osvgpu_wddm_allocation *report = &backing[4];
    struct test_submission *p = &packets[1];
    DXGKARG_RENDER args = {
        .pCommand = &packet, .CommandLength = sizeof(packet),
        .pDmaBuffer = p->dma, .DmaSize = sizeof(p->dma),
        .pDmaBufferPrivateData = &p->private, .DmaBufferPrivateDataSize = sizeof(p->private),
        .pAllocationList = refs, .AllocationListSize = 5,
        .pPatchLocationListOut = sites, .PatchLocationListOutSize = RTL_NUMBER_OF(sites),
    };
#if !OSVGPU_INTERNAL_D3D9_HAL
    (void)report;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    printf("COUNTED_DRAW_DISABLED=PASS\n");
#else
    size_t draw_words;
    CHECK(!osvgpu_encode_c997_draw(&packet.draw, views, 4, p->expected,
        RTL_NUMBER_OF(p->expected), &draw_words));
    const size_t total = draw_words + OSVGPU_C997_SAMPLE_DWORDS;
    /* Header, then the draw's operation and the lengths. */
    packet.header.reserved = 1;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    packet.header.reserved = 0;
    packet.header.version++;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    packet.header.version--;
    packet.header.size--;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    packet.header.size++;
    packet.draw.operation = OSVGPU_WDDM_COMMAND_INDEXED_DRAW;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    packet.draw.operation = OSVGPU_WDDM_COMMAND_COUNTED_DRAW; /* no nesting */
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    packet.draw.operation = OSVGPU_WDDM_COMMAND_DRAW;
    packet.draw.size--; /* the draw path's own check */
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    packet.draw.size++;
    args.CommandLength = sizeof(packet.header) + 8;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    args.CommandLength = sizeof(packet);
    args.AllocationListSize = 1;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    args.AllocationListSize = 5;
    args.MultipassOffset = 1;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    args.MultipassOffset = 0;
    /* The report. */
    packet.header.report_offset = 8;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    packet.header.report_offset = 4096;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    packet.header.report_offset = 0xfffffff0u;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    packet.header.report_offset = 48;
    refs[4].WriteOperation = 0;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    refs[4].WriteOperation = 1;
    report->is_primary = TRUE;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    report->is_primary = FALSE;
    report->is_standard = TRUE;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    report->is_standard = FALSE;
    report->desc.flags = 0;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    report->desc.flags = OSVGPU_UMD_RESOURCE_BUFFER;
    report->desc.width = 8192; /* past the allocation */
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    report->desc.width = 4096;
    mdls[4].ByteCount = 2048;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    mdls[4].ByteCount = 4096;
    report->gpu_virtual_address += 8;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    report->gpu_virtual_address -= 8;
    refs[3].hDeviceSpecificAllocation = report;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    refs[3].hDeviceSpecificAllocation = &backing[3];
    /* One byte short of the draw and the counter around it. */
    args.DmaSize = (UINT)total * 4 - 1;
    check_render_failure(&args, STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);
    args.DmaSize = OSVGPU_C997_SAMPLE_DWORDS * 4 - 1;
    check_render_failure(&args, STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);
    args.DmaSize = (UINT)total * 4;

    memset(p->dma, 0xa5, sizeof(p->dma));
    memset(&p->private, 0, sizeof(p->private));
    CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
    const uint32_t begin[] = {0x20010000u, 0xc997u, 0x8001054cu, 0x80010545u};
    const uint32_t end[] = {0x80000044u, 0x200406c0u, 0x1u, 0x30028030u, 0,
        0x0a80f002u, 0x80000545u};
    CHECK(p->private.magic == OSVGPU_WDDM_DMA_PRIVATE_MAGIC &&
        p->private.size == sizeof(p->private) && p->private.dma_buffer == p->dma &&
        p->private.dma_bytes == total * 4 && !p->private.has_textures && !p->private.reserved);
    CHECK(!memcmp(p->dma, begin, sizeof(begin)));
    CHECK(!memcmp(p->dma + 4, p->expected, draw_words * 4));
    CHECK(!memcmp(p->dma + 4 + draw_words, end, sizeof(end)) && p->dma[total] == 0xa5a5a5a5);
    CHECK(args.pDmaBuffer == p->dma + total && args.pCommand == &packet &&
        args.CommandLength == sizeof(packet) && args.AllocationListSize == 5 &&
        !args.MultipassOffset && !memcmp(sites, sentinel, sizeof(sites)));
    printf("counted draw: %zu DMA bytes, the draw's %zu unchanged inside\n",
        total * 4, draw_words * 4);

    /* The layout of a depth-tested Direct3D 9 draw: a tiled colour target,
     * the depth buffer, and the linear target the miniport copies back to,
     * which stays the draw's last allocation. */
    struct osvgpu_mip_layout colour;
    struct osvgpu_mip_level depth_level;
    CHECK(!osvgpu_color_mip_layout_make(28, 64, 16, 1, &colour));
    CHECK(!osvgpu_depth_layout_make(OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT, 64, 16, &depth_level));
    const ULONG tiled_bytes = (colour.bytes + 4095u) & ~4095u;
    const ULONG depth_bytes = (depth_level.bytes + 4095u) & ~4095u;
    counted_setup(0, 0x130100000ULL, tiled_bytes,
        OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
        colour.levels[0].width, colour.levels[0].height, colour.levels[0].row_bytes, 28, TRUE);
    counted_setup(4, 0x130140000ULL, depth_bytes, OSVGPU_UMD_RESOURCE_DEPTH, 64, 16,
        depth_level.row_bytes, OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT, TRUE);
    counted_setup(5, 0x130180000ULL, 4096, 0, 64, 16, 256, 28, TRUE);
    counted_setup(6, 0x130028000ULL, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 4096, 1, 4096, 0, TRUE);
    packet.draw.width = 64;
    packet.draw.pitch = colour.levels[0].row_bytes;
    packet.draw.depth_control = 5u | (4u << OSVGPU_DRAW_DEPTH_COMPARE_SHIFT);
    packet.draw.viewport_scale[0] = 0x42000000; /* 32 */
    packet.draw.viewport_offset[0] = 0x42000000;
    struct osvgpu_wddm_draw plain = packet.draw;
    packet.draw.flags = OSVGPU_DRAW_BATCHED_BACKING;
    args.pDmaBuffer = p->dma;
    args.DmaSize = sizeof(p->dma);
    args.AllocationListSize = 7;
    CHECK(!osvgpu_encode_c997_draw(&plain, views, 5, p->expected,
        RTL_NUMBER_OF(p->expected), &draw_words));
    memset(p->dma, 0xa5, sizeof(p->dma));
    CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
    const size_t batched_words = p->private.dma_bytes / 4;
    CHECK(batched_words > draw_words + OSVGPU_C997_SAMPLE_DWORDS &&
        batched_words * 4 <= OSVGPU_GRAPHICS_SEMA_CPU_OFF);
    CHECK(!memcmp(p->dma, begin, sizeof(begin)) &&
        !memcmp(p->dma + batched_words - 7, end, sizeof(end)) &&
        p->dma[batched_words] == 0xa5a5a5a5 && p->private.dma_buffer == p->dma &&
        args.pDmaBuffer == p->dma + batched_words);
    BOOLEAN found = FALSE;
    for (size_t i = 4; i + draw_words <= batched_words - 7 && !found; ++i)
        found = !memcmp(p->dma + i, p->expected, draw_words * 4);
    CHECK(found);
    printf("counted batched draw: %zu DMA bytes\n", batched_words * 4);
    printf("COUNTED_DRAW_RENDER=PASS\n");
#endif
    CHECK(allocations == frees);
}

static void spirv_draw(void)
{
    struct osvgpu_wddm_spirv_draw packet = {
        .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = sizeof(packet), .operation = OSVGPU_WDDM_COMMAND_SPIRV_DRAW,
        .vertex_bytes = 64, .fragment_bytes = 288, .vertex_gprs = 8, .fragment_gprs = 8,
        .vertex_inputs = 1, .vertex_outputs = 1, .fragment_inputs = 1,
        .state = {
            .scale = {0x41400000, 0x41000000, 0x3f800000},
            .offset = {0x41600000, 0x41300000},
            .scissor = {3, 4, 25, 18}, .vertex_count = 3, .stride = 16,
        },
    };
    const UINT widths[] = {32, 192, 416, 48};
    for (UINT i = 0; i < 4; ++i) {
        backing[i].magic = OSVGPU_WDDM_ALLOCATION_MAGIC;
        backing[i].backing_mdl = &mdls[i];
        backing[i].gpu_virtual_address = 0x130020000ULL + i * 4096;
        backing[i].desc.allocation_bytes = mdls[i].ByteCount = 4096;
        backing[i].desc.flags = i ? OSVGPU_UMD_RESOURCE_BUFFER : 0;
        backing[i].desc.width = widths[i];
        backing[i].desc.height = i ? 1 : 24;
        backing[i].desc.pitch = i ? widths[i] : 128;
        backing[i].desc.format = i ? 0 : 28;
        refs[i].hDeviceSpecificAllocation = &backing[i];
        refs[i].WriteOperation = i == 0;
        views[i] = (struct osvgpu_draw_allocation){
            backing[i].gpu_virtual_address, 4096, backing[i].desc.flags, widths[i],
            backing[i].desc.height, backing[i].desc.pitch, backing[i].desc.format,
        };
    }
    struct test_submission *p = &packets[1];
    DXGKARG_RENDER args = {
        .pCommand = &packet, .CommandLength = sizeof(packet),
        .pDmaBuffer = p->dma, .DmaSize = sizeof(p->dma),
        .pDmaBufferPrivateData = &p->private, .DmaBufferPrivateDataSize = sizeof(p->private),
        .pAllocationList = refs, .AllocationListSize = 4,
    };
#if OSVGPU_INTERNAL_SPIRV_SUBMIT
    size_t words;
    CHECK(!osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet), views, 4, 1,
        p->expected, RTL_NUMBER_OF(p->expected), &words));
    p->bytes = (UINT)(words * sizeof(UINT));
    packet.version++;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    packet.version--;
    context.magic = 0;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    context.magic = OSVGPU_WDDM_CONTEXT_MAGIC;
    refs[0].WriteOperation = 0;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    refs[0].WriteOperation = 1;
    refs[1].WriteOperation = 1;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    refs[1].WriteOperation = 0;
    refs[1].hDeviceSpecificAllocation = &backing[2];
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    refs[1].hDeviceSpecificAllocation = &backing[1];
    mdls[3].ByteCount--;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    mdls[3].ByteCount++;
    args.DmaSize = p->bytes - 1;
    check_render_failure(&args, STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);
    args.DmaSize++;
    CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
    CHECK(p->private.dma_bytes == p->bytes && !memcmp(p->dma, p->expected, p->bytes));
    CHECK(args.pDmaBuffer == p->dma + words && notified_fence == 1 && doorbells == 1);
    const UINT private_bytes = (UINT)((const BYTE *)args.pDmaBufferPrivateData -
        (const BYTE *)&p->private);
    CHECK(private_bytes == sizeof(p->private));
    memset(&p->expected_private, 0, sizeof(p->expected_private));
    DXGKARG_SUBMITCOMMAND submit = {
        .hContext = &context, .DmaBufferSize = p->bytes,
        .DmaBufferSubmissionEndOffset = p->bytes,
        .pDmaBufferPrivateData = &p->private, .DmaBufferPrivateDataSize = sizeof(p->private),
        .DmaBufferPrivateDataSubmissionEndOffset = private_bytes, .SubmissionFenceId = 2,
    };
    CHECK(osvgpu_wddm_submit_command(&adapter, &submit) == STATUS_SUCCESS);
    CHECK(doorbells == 2 && adapter.graphics_queue_count == 1 && notified_fence == 1);
    complete();
    CHECK(notified_fence == 2 && !faulted_fence && !adapter.graphics_queue_count);
    printf("SPIR-V offline: %lu DMA bytes, identity controls and fence 2 passed\n", p->bytes);

    struct osvgpu_wddm_spirv_legacy_pass pass = {
        .draw = {
            .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
            .size = sizeof(pass), .operation = OSVGPU_WDDM_COMMAND_SPIRV_RENDER_PASS,
        },
        .rgba = {0, 0x3f800000, 0, 0x3f800000},
    };
    args.pCommand = &pass;
    args.CommandLength = sizeof(pass);
    args.AllocationListSize = 1;
    args.pDmaBuffer = p->dma;
    args.DmaSize = sizeof(p->dma);
    args.pDmaBufferPrivateData = &p->private;
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
    /* Replay the merged ICD's operation-21 triangle on the new adapter. */
    struct osvgpu_wddm_spirv_legacy_pass legacy_triangle = {
        .draw = packet, .rgba = {0x3f800000, 0, 0x3f800000, 0x3f800000},
    };
    C_ASSERT(sizeof(legacy_triangle) == 176);
    legacy_triangle.draw.size = sizeof(legacy_triangle);
    legacy_triangle.draw.operation = 21;
    args.pCommand = &legacy_triangle;
    args.CommandLength = sizeof(legacy_triangle);
    args.AllocationListSize = 4;
    CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
    CHECK(p->private.dma_bytes == p->bytes && !memcmp(p->dma, p->expected, p->bytes));
    args.pCommand = &pass;
    args.CommandLength = sizeof(pass);
    args.AllocationListSize = 1;
    args.pDmaBuffer = p->dma;
    args.pDmaBufferPrivateData = &p->private;

    struct osvgpu_wddm_spirv_render_pass instanced = {
        .draw = packet, .rgba = {0, 0, 0, 0x3f800000}, .instances = 2,
    };
    instanced.draw.size = sizeof(instanced);
    instanced.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_RENDER_PASS;
    CHECK(osvgpu_encode_c997_spirv_submission(&instanced.draw, sizeof(instanced),
        views, 4, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_DRAW_INVALID && !words);
    instanced.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_EXTENDED_PASS;
    instanced.draw.state.first_vertex = 1;
    instanced.draw.state.vertex_count = 6;
    CHECK(osvgpu_encode_c997_spirv_submission(&instanced.draw, sizeof(instanced),
        views, 4, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) != OSVGPU_OK);
    views[3].width = views[3].pitch = 7 * 16;
    CHECK(osvgpu_encode_c997_spirv_submission(&instanced.draw, sizeof(instanced),
        views, 4, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_OK);
    instanced.instances = 0;
    CHECK(osvgpu_encode_c997_spirv_submission(&instanced.draw, sizeof(instanced),
        views, 4, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_DRAW_INVALID && !words);
    instanced.instances = 2;
    CHECK(osvgpu_encode_c997_spirv_submission(&instanced.draw, sizeof(instanced),
        views, 4, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_OK);
    BOOL found_instances = FALSE, found_vertices = FALSE;
    for (size_t i = 0; i + 2 < words; ++i) {
        if (p->expected[i] == (0x20020000u | (0x0260u >> 2)))
            found_instances = p->expected[i + 2] == 2;
        if (p->expected[i] == (0x20020000u | (0x0270u >> 2)))
            found_vertices = p->expected[i + 1] == 1 && p->expected[i + 2] == 6;
    }
    CHECK(found_instances && found_vertices);
    struct osvgpu_draw_allocation indexed_views[5];
    memcpy(indexed_views, views, 4 * sizeof(views[0]));
    indexed_views[4] = views[3];
    indexed_views[4].gpu_va += views[3].bytes;
    struct osvgpu_wddm_spirv_indexed_pass indexed = {
        .pass = instanced,
        .index = {.offset = 4, .element_bytes = 4, .index_bytes = 32,
            .vertex_bytes = 96, .vertex_offset = -1},
    };
    indexed.pass.draw.size = sizeof(indexed);
    indexed.pass.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_INDEXED_PASS;
    CHECK(osvgpu_encode_c997_spirv_submission(&indexed.pass.draw, sizeof(indexed),
        indexed_views, 5, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_OK);
    struct osvgpu_draw_allocation uniform_views[5];
    memcpy(uniform_views, indexed_views, sizeof(uniform_views));
    uniform_views[4].width = 272;
    uniform_views[4].pitch = 4096;
    struct osvgpu_wddm_spirv_uniform_draw uniform = {
        .work.pass = instanced, .draw_refs = 4,
        .uniform[1] = {.allocation = 4, .slot = 0, .offset = 256, .range = 16},
    };
    uniform.work.pass.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_UNIFORM_DRAW;
    uniform.work.pass.draw.size = sizeof(uniform);
    CHECK(osvgpu_encode_c997_spirv_submission(&uniform.work.pass.draw, sizeof(uniform),
        uniform_views, 5, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_OK);
    const uint64_t uniform_va = uniform_views[4].gpu_va + 256;
    BOOL found_selector = FALSE, found_binding = FALSE;
    for (size_t i = 0; i + 3 < words; ++i) {
        if (p->expected[i] == (0x20030000u | (0x2380u >> 2)))
            found_selector |= p->expected[i + 1] == 256 &&
                p->expected[i + 2] == (UINT)(uniform_va >> 32) &&
                p->expected[i + 3] == (UINT)uniform_va;
        found_binding |= p->expected[i] == (0x80010000u | (0x2490u >> 2));
    }
    CHECK(found_selector && found_binding);
    uniform.uniform[0] = uniform.uniform[1];
    uniform.uniform[1] = (struct osvgpu_spirv_uniform_binding){0};
    CHECK(osvgpu_encode_c997_spirv_submission(&uniform.work.pass.draw, sizeof(uniform),
        uniform_views, 5, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_OK);
    BOOL found_vertex = FALSE, found_fragment = FALSE;
    found_selector = FALSE;
    for (size_t i = 0; i + 3 < words; ++i) {
        if (p->expected[i] == (0x20030000u | (0x2380u >> 2)))
            found_selector |= p->expected[i + 1] == 256 &&
                p->expected[i + 2] == (UINT)(uniform_va >> 32) &&
                p->expected[i + 3] == (UINT)uniform_va;
        found_vertex |= p->expected[i] == (0x80010000u | (0x2410u >> 2));
        found_fragment |= p->expected[i] == (0x80010000u | (0x2490u >> 2));
    }
    CHECK(found_selector && found_vertex && !found_fragment);
    uniform.uniform[1] = uniform.uniform[0];
    uniform.uniform[0] = (struct osvgpu_spirv_uniform_binding){0};
    uniform.uniform[1].range++;
    CHECK(osvgpu_encode_c997_spirv_submission(&uniform.work.pass.draw, sizeof(uniform),
        uniform_views, 5, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) ==
        OSVGPU_DRAW_INVALID && !words);
    uniform.uniform[1].range--;
    uniform.uniform[1].allocation = 3;
    CHECK(osvgpu_encode_c997_spirv_submission(&uniform.work.pass.draw, sizeof(uniform),
        uniform_views, 5, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) ==
        OSVGPU_DRAW_INVALID && !words);
    CHECK(osvgpu_encode_c997_spirv_submission(&indexed.pass.draw, sizeof(indexed),
        indexed_views, 5, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_OK);
    BOOL found_index = FALSE, found_base = FALSE, found_range = FALSE, found_size = FALSE;
    for (size_t i = 0; i + 2 < words; ++i) {
        if (p->expected[i] == (0x20020000u | (0x0268u >> 2)))
            found_index = p->expected[i + 1] == 1 && p->expected[i + 2] == 6;
        if (p->expected[i] == (0x20020000u | (0x1434u >> 2)))
            found_base = p->expected[i + 1] == UINT32_MAX;
        if (p->expected[i] == (0x20020000u | (0x0238u >> 2)))
            found_range = p->expected[i + 1] == 0 && p->expected[i + 2] == 28;
        if (p->expected[i] == (0x20020000u | (0x0600u >> 2)))
            found_size = p->expected[i + 1] == 0 && p->expected[i + 2] == 96;
    }
    CHECK(found_index && found_base && found_range && found_size);
    indexed.pass.instances = 0;
    CHECK(osvgpu_encode_c997_spirv_submission(&indexed.pass.draw, sizeof(indexed),
        indexed_views, 5, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) ==
        OSVGPU_DRAW_INVALID && !words);
    indexed.pass.instances = 2;
    struct osvgpu_wddm_spirv_indexed_pass shared = indexed;
    shared.index.offset = 84;
    shared.index.index_bytes = shared.index.vertex_bytes = views[3].width;
    backing[3].desc.width = views[3].width;
    backing[3].desc.pitch = 4096;
    DXGKARG_RENDER shared_args = args;
    shared_args.pCommand = &shared;
    shared_args.CommandLength = sizeof(shared);
    shared_args.AllocationListSize = 4;
    CHECK(osvgpu_wddm_render_clear(&context, &shared_args) == STATUS_SUCCESS);
    shared_args.pDmaBuffer = p->dma;
    shared_args.pDmaBufferPrivateData = &p->private;
    shared.index.index_bytes += 4;
    shared.index.vertex_bytes += 4;
    shared.index.offset += 4;
    check_render_failure(&shared_args, STATUS_INVALID_PARAMETER);
    shared_args.pCommand = &instanced;
    shared_args.CommandLength = sizeof(instanced);
    CHECK(osvgpu_wddm_render_clear(&context, &shared_args) == STATUS_SUCCESS);
    shared_args.pDmaBuffer = p->dma;
    shared_args.pDmaBufferPrivateData = &p->private;
    ++instanced.draw.state.vertex_count;
    check_render_failure(&shared_args, STATUS_INVALID_PARAMETER);
    --instanced.draw.state.vertex_count;
    --indexed.index.index_bytes;
    CHECK(osvgpu_encode_c997_spirv_submission(&indexed.pass.draw, sizeof(indexed),
        indexed_views, 5, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) ==
        OSVGPU_DRAW_INVALID && !words);
    ++indexed.index.index_bytes;
    indexed.index.vertex_bytes = views[3].width + 1;
    CHECK(osvgpu_encode_c997_spirv_submission(&indexed.pass.draw, sizeof(indexed),
        indexed_views, 5, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) ==
        OSVGPU_DRAW_INVALID && !words);
    printf("SPIR-V offline: indexed first=1 count=6 base=-1 and logical buffer bounds passed\n");

    struct osvgpu_wddm_spirv_render_pass extended_clear = {
        .draw = pass.draw, .rgba = {0, 0x3f800000, 0, 0x3f800000},
    };
    extended_clear.draw.size = sizeof(extended_clear);
    extended_clear.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_EXTENDED_PASS;
    struct osvgpu_draw_allocation boundary = views[0];
    /* A linear colour target reaches 4096 with the large render switch. */
    const uint32_t widest = OSVGPU_LARGE_RENDER_TARGET_ENABLED ?
        OSVGPU_LARGE_RENDER_MAX_DIMENSION : OSVGPU_SPIRV_RENDER_PASS_MAX_DIMENSION;
    boundary.width = widest;
    boundary.height = 1;
    boundary.pitch = (boundary.width * 4 + 255) & ~255u;
    boundary.bytes = widest * 8u;
    CHECK(osvgpu_encode_c997_spirv_submission(&extended_clear.draw, sizeof(extended_clear),
        &boundary, 1, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_OK);
    CHECK(osvgpu_encode_c997_spirv_submission(&pass.draw, sizeof(pass),
        &boundary, 1, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_DRAW_INVALID && !words);
    ++boundary.width;
    boundary.pitch = (boundary.width * 4 + 255) & ~255u;
    CHECK(osvgpu_encode_c997_spirv_submission(&extended_clear.draw, sizeof(extended_clear),
        &boundary, 1, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_DRAW_INVALID && !words);
    /* The other axis, then the whole square target with its whole backing. */
    boundary.width = 1;
    boundary.height = widest;
    boundary.pitch = 256;
    boundary.bytes = (widest + 1u) * 256u + 4096u - ((widest + 1u) * 256u) % 4096u;
    CHECK(osvgpu_encode_c997_spirv_submission(&extended_clear.draw, sizeof(extended_clear),
        &boundary, 1, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_OK);
    ++boundary.height;
    CHECK(osvgpu_encode_c997_spirv_submission(&extended_clear.draw, sizeof(extended_clear),
        &boundary, 1, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_DRAW_INVALID && !words);
    boundary.width = boundary.height = widest;
    boundary.pitch = widest * 4u;
    boundary.bytes = (uint64_t)boundary.pitch * widest;
    CHECK(osvgpu_encode_c997_spirv_submission(&extended_clear.draw, sizeof(extended_clear),
        &boundary, 1, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_OK);
    printf("SPIR-V offline: first vertex 1, vertex count 6, instance count 2 and bounds passed "
           "(widest target %u)\n", widest);

    struct osvgpu_wddm_spirv_indexed_pass work = {.pass = extended_clear};
    work.pass.draw.size = sizeof(work);
    work.pass.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK;
    work.pass.draw.state.scissor[0] = 2;
    work.pass.draw.state.scissor[1] = 3;
    work.pass.draw.state.scissor[2] = 5;
    work.pass.draw.state.scissor[3] = 7;
    CHECK(osvgpu_encode_c997_spirv_submission(&work.pass.draw, sizeof(work),
        views, 1, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_OK);
    BOOL found_rect = FALSE;
    for (size_t i = 0; i + 2 < words; ++i)
        if (p->expected[i] == (0x20020000u | (0x0d6cu >> 2)))
            found_rect = p->expected[i + 1] == 0x00050002u &&
                p->expected[i + 2] == 0x00070003u;
    CHECK(found_rect);
    work.pass.draw.state.scissor[3] = INT32_MAX;
    CHECK(osvgpu_encode_c997_spirv_submission(&work.pass.draw, sizeof(work),
        views, 1, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) != OSVGPU_OK && !words);
    work.pass.draw.state.scissor[3] = 7;
    CHECK(osvgpu_encode_c997_spirv_submission(&work.pass.draw, sizeof(work),
        views, 1, 0, p->expected, RTL_NUMBER_OF(p->expected), &words) != OSVGPU_OK && !words);
    work.pass.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_EXTENDED_PASS;
    CHECK(osvgpu_encode_c997_spirv_submission(&work.pass.draw, sizeof(work),
        views, 1, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) != OSVGPU_OK && !words);
    work.pass = instanced;
    work.pass.draw.size = sizeof(work);
    work.pass.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK;
    CHECK(osvgpu_encode_c997_spirv_submission(&work.pass.draw, sizeof(work),
        views, 4, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_OK);
    for (size_t i = 0; i < words; ++i)
        CHECK(p->expected[i] != (0x20020000u | (0x0d6cu >> 2)));
    work.pass.instances = 0;
    CHECK(osvgpu_encode_c997_spirv_submission(&work.pass.draw, sizeof(work),
        views, 4, 1, p->expected, RTL_NUMBER_OF(p->expected), &words) ==
        OSVGPU_DRAW_INVALID && !words);
    printf("SPIR-V offline: independent clear rectangle, no implicit draw clear, and negative controls passed\n");

    struct osvgpu_wddm_spirv_depth_draw depth_draw = {
        .draw = packet, .instances = 1, .compare = 2, .depth_write = 1,
    };
    depth_draw.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_DRAW;
    depth_draw.draw.size = sizeof(depth_draw);
    osvgpu_wddm_allocation tiled = backing[0], depth = backing[0], linear = backing[0];
    tiled.desc.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    depth.desc.flags = OSVGPU_UMD_RESOURCE_DEPTH;
    depth.desc.pitch = 64;
    depth.desc.format = OSVGPU_DXGI_FORMAT_D16_UNORM;
    depth.gpu_virtual_address += 4 * 4096;
    linear.gpu_virtual_address += 5 * 4096;
    DXGK_ALLOCATIONLIST depth_refs[] = {
        { .hDeviceSpecificAllocation = &tiled, .WriteOperation = 1 },
        refs[1], refs[2], refs[3],
        { .hDeviceSpecificAllocation = &depth, .WriteOperation = 1 },
        { .hDeviceSpecificAllocation = &linear, .WriteOperation = 1 },
    };
    DXGKARG_RENDER depth_args = args;
    depth_args.pCommand = &depth_draw;
    depth_args.CommandLength = sizeof(depth_draw);
    depth_args.pAllocationList = depth_refs;
    depth_args.AllocationListSize = RTL_NUMBER_OF(depth_refs);
    depth_refs[4].WriteOperation = 0;
    check_render_failure(&depth_args, STATUS_INVALID_PARAMETER);
    depth_refs[4].WriteOperation = 1;
    twod_status = STATUS_DEVICE_NOT_READY;
    check_render_failure(&depth_args, STATUS_DEVICE_NOT_READY);
    twod_status = STATUS_SUCCESS;
    CHECK(osvgpu_wddm_render_clear(&context, &depth_args) == STATUS_SUCCESS);
    CHECK(p->private.dma_bytes > 0 && depth_args.pDmaBuffer ==
        (BYTE *)p->dma + p->private.dma_bytes);
    CHECK((const BYTE *)depth_args.pDmaBufferPrivateData ==
        (const BYTE *)&p->private + sizeof(p->private));
    struct osvgpu_wddm_spirv_depth_uniform_draw depth_uniform = {
        .depth = depth_draw, .uniform = {{0}, {5, 2, 0, 16}},
    };
    depth_uniform.depth.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_UNIFORM_DRAW;
    depth_uniform.depth.draw.size = sizeof(depth_uniform);
    osvgpu_wddm_allocation depth_constant_buffer = backing[3];
    depth_constant_buffer.gpu_virtual_address = linear.gpu_virtual_address + 4096;
    depth_constant_buffer.desc.width = depth_constant_buffer.desc.pitch = 256;
    DXGK_ALLOCATIONLIST combined_refs[] = {depth_refs[0], depth_refs[1], depth_refs[2],
        depth_refs[3], depth_refs[4], {.hDeviceSpecificAllocation = &depth_constant_buffer}, depth_refs[5]};
    depth_args = args;
    depth_args.pCommand = &depth_uniform;
    depth_args.CommandLength = sizeof(depth_uniform);
    depth_args.pAllocationList = combined_refs;
    depth_args.AllocationListSize = RTL_NUMBER_OF(combined_refs);
    twod_status = STATUS_DEVICE_NOT_READY;
    check_render_failure(&depth_args, STATUS_DEVICE_NOT_READY);
    twod_status = STATUS_SUCCESS;
    CHECK(osvgpu_wddm_render_clear(&context, &depth_args) == STATUS_SUCCESS);
    BOOL bound_fragment_uniform = FALSE;
    const size_t depth_words = p->private.dma_bytes / sizeof(p->dma[0]);
    for (size_t i = 0; i < depth_words; ++i)
        if (p->dma[i] == (0x80000000u | (0x21u << 16) | (0x2490u >> 2)))
            bound_fragment_uniform = TRUE;
    CHECK(bound_fragment_uniform);
    struct osvgpu_wddm_spirv_depth_bias_draw biased_draw = {
        .draw = {.depth = depth_draw}, .bias = {0x40000000u, 0x3fc00000u, 0},
    };
    biased_draw.draw.depth.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_BIAS_DRAW;
    biased_draw.draw.depth.draw.size = sizeof(biased_draw);
    depth_args = args;
    depth_args.pCommand = &biased_draw;
    depth_args.CommandLength = sizeof(biased_draw);
    depth_args.pAllocationList = depth_refs;
    depth_args.AllocationListSize = RTL_NUMBER_OF(depth_refs);
    twod_status = STATUS_DEVICE_NOT_READY;
    check_render_failure(&depth_args, STATUS_DEVICE_NOT_READY);
    twod_status = STATUS_SUCCESS;
    CHECK(osvgpu_wddm_render_clear(&context, &depth_args) == STATUS_SUCCESS);
    BOOL programmed_bias = FALSE;
    const size_t bias_words = p->private.dma_bytes / sizeof(p->dma[0]);
    for (size_t i = 0; i + 1 < bias_words; ++i)
        if (p->dma[i] == (0x20010000u | (0x15bcu >> 2)) && p->dma[i + 1] == 0x40000000u)
            programmed_bias = TRUE;
    CHECK(programmed_bias);
    biased_draw.bias.constant = 0x7fc00000u;
    depth_args = args;
    depth_args.pCommand = &biased_draw;
    depth_args.CommandLength = sizeof(biased_draw);
    depth_args.pAllocationList = depth_refs;
    depth_args.AllocationListSize = RTL_NUMBER_OF(depth_refs);
    check_render_failure(&depth_args, STATUS_INVALID_PARAMETER);

    struct osvgpu_wddm_spirv_depth_clear depth_clear = {
        OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION, sizeof(depth_clear),
        OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_CLEAR, 0x3f800000u
    };
    depth_args = args;
    depth_args.pCommand = &depth_clear;
    depth_args.CommandLength = sizeof(depth_clear);
    depth_args.pAllocationList = &depth_refs[4];
    depth_args.AllocationListSize = 1;
    CHECK(osvgpu_wddm_render_clear(&context, &depth_args) == STATUS_SUCCESS);
    CHECK(p->dma[5] == 0x13 && p->dma[36] == depth_clear.value);
    printf("SPIR-V offline: D16 clear/draw dispatch, mandatory writes and 2D setup checked\n");

    backing[0].desc.width = 16;
    backing[0].desc.height = 40;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    backing[0].desc.height = 12;
    CHECK(osvgpu_encode_c997_linear_color_clear(backing[0].gpu_virtual_address, 128,
        16, 12, 28, pass.rgba, p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_OK);
    CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
    CHECK(p->private.dma_bytes == words * sizeof(UINT) &&
        !memcmp(p->dma, p->expected, p->private.dma_bytes));
    CHECK((const BYTE *)args.pDmaBufferPrivateData ==
        (const BYTE *)&p->private + sizeof(p->private));
    printf("SPIR-V offline: merged ICD triangle and 16x12 green clear-only packets accepted; backing bounds passed\n");
#else
    CHECK(osvgpu_encode_c997_spirv_submission(&pass.draw, sizeof(pass), views, 1, 1,
        p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_DRAW_INVALID && !words);
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    printf("SPIR-V offline: mixed switches rejected the extended packet in dispatcher and decoder\n");
#endif
#else
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    printf("SPIR-V offline: default gate rejected the packet\n");
#endif
    CHECK(allocations == frees);
}

/* OSVGPU_WDDM_COMMAND_TIMESTAMP through DxgkDdiRender. */
static void timestamp_packet(void)
{
    osvgpu_wddm_allocation *report = &backing[1];
    memset(report, 0, sizeof(*report));
    report->magic = OSVGPU_WDDM_ALLOCATION_MAGIC;
    report->backing_mdl = &mdls[1];
    report->gpu_virtual_address = 0x130021000ULL;
    report->desc.allocation_bytes = mdls[1].ByteCount = 4096;
    report->desc.flags = OSVGPU_UMD_RESOURCE_BUFFER;
    report->desc.width = report->desc.pitch = 4096;
    report->desc.height = 1;
    refs[0].hDeviceSpecificAllocation = report;
    refs[0].WriteOperation = 1;
    struct osvgpu_wddm_timestamp command = {OSVGPU_WDDM_COMMAND_MAGIC,
        OSVGPU_WDDM_COMMAND_VERSION, sizeof(command), OSVGPU_WDDM_COMMAND_TIMESTAMP,
        0x5151u, 0};
    struct test_submission *p = &packets[1];
    DXGKARG_RENDER args = {
        .pCommand = &command, .CommandLength = sizeof(command),
        .pDmaBuffer = p->dma, .DmaSize = sizeof(p->dma),
        .pDmaBufferPrivateData = &p->private, .DmaBufferPrivateDataSize = sizeof(p->private),
        .pAllocationList = refs, .AllocationListSize = 1,
    };
    if (!OSVGPU_TIMESTAMP_PACKET_ENABLED) {
        check_render_failure(&args, STATUS_INVALID_PARAMETER);
        printf("TIMESTAMP_DISABLED=PASS\n");
        return;
    }
    refs[0].WriteOperation = 0;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    refs[0].WriteOperation = 1;
    args.AllocationListSize = 2;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    args.AllocationListSize = 1;
    command.reserved = 1;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    command.reserved = 0;
    command.marker = 0;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    command.marker = 0x5151u;
    report->desc.width = 8;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    report->desc.width = 4096;
    report->gpu_virtual_address += 8; /* not on a 16-byte boundary */
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    report->gpu_virtual_address -= 8;
    report->is_primary = TRUE;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    report->is_primary = FALSE;
    memset(&p->private, 0, sizeof(p->private));
    CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
    const uint32_t expected[] = {0x20010000u, 0xc997u, 0x20010044u, 0,
        0x200406c0u, 0x1u, 0x30021000u, 0x5151u, 0xf000u};
    CHECK(p->private.magic == OSVGPU_WDDM_DMA_PRIVATE_MAGIC && !p->private.reserved &&
        p->private.dma_bytes == sizeof(expected) &&
        !memcmp(p->dma, expected, sizeof(expected)) &&
        args.pDmaBuffer == (PUCHAR)p->dma + sizeof(expected) &&
        args.pDmaBufferPrivateData == &p->private + 1);
    printf("TIMESTAMP_RENDER=PASS\n");
}

static void rectangle_fill(void)
{
    struct test_submission *p = &packets[published];
    osvgpu_wddm_rect_fill fill = {OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION,
        sizeof(fill), OSVGPU_WDDM_COMMAND_FILL_RECT, 1, 2, 5, 6, 0xff123456u};
    MDL pages = {.ByteCount = 4096};
    osvgpu_wddm_allocation allocation = {.magic = OSVGPU_WDDM_ALLOCATION_MAGIC,
        .backing_mdl = &pages, .gpu_virtual_address = 0x3200000000ull,
        .desc = {.width = 16, .height = 16, .pitch = 128, .allocation_bytes = 4096,
                 .format = OSVGPU_DXGI_FORMAT_BGRX8_UNORM}};
    DXGK_ALLOCATIONLIST ref = {.hDeviceSpecificAllocation = &allocation, .WriteOperation = 1};
    DXGKARG_RENDER args = {.pCommand = &fill, .CommandLength = sizeof(fill),
        .pDmaBuffer = p->dma, .DmaSize = sizeof(p->dma), .pDmaBufferPrivateData = &p->private,
        .DmaBufferPrivateDataSize = sizeof(p->private), .pAllocationList = &ref, .AllocationListSize = 1};
    ref.WriteOperation = 0;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    ref.WriteOperation = 1;
    allocation.desc.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    fill.color = 0x7b123456u;
    CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
    CHECK(p->private.dma_bytes == OSVGPU_TWOD_FILL_DWORDS * sizeof(ULONG));
    BOOL found_alpha_color = FALSE;
    for (UINT i = 0; i < OSVGPU_TWOD_FILL_DWORDS; ++i)
        if (p->dma[i] == 0x7b123456u) found_alpha_color = TRUE;
    CHECK(found_alpha_color);
    args.pDmaBuffer = p->dma;
    allocation.desc.format = OSVGPU_DXGI_FORMAT_BGRX8_UNORM;
    fill.color = 0xff123456u;
    CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
    CHECK(p->private.dma_bytes == OSVGPU_TWOD_FILL_DWORDS * sizeof(ULONG));
    CHECK(args.pDmaBuffer == (BYTE *)p->dma + p->private.dma_bytes);
}

/* The 2D colour copy: a tiled and a linear surface, or two linear ones. */
static void color_copy_primaries(void)
{
    struct test_submission *p = &packets[published];
    const osvgpu_wddm_color_copy copy = {
        OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION, sizeof(copy),
        OSVGPU_WDDM_COMMAND_COPY_COLOR, 3, 7, 1, 8, 33, 3,
    };
    MDL pages[2] = {{.ByteCount = 4096000}, {.ByteCount = 4096000}};
    osvgpu_wddm_allocation surfaces[2];
    memset(surfaces, 0, sizeof(surfaces));
    for (UINT i = 0; i < 2; ++i) {
        surfaces[i].magic = OSVGPU_WDDM_ALLOCATION_MAGIC;
        surfaces[i].backing_mdl = &pages[i];
        surfaces[i].gpu_virtual_address = 0x3400000000ull + i * 0x100000000ull;
        surfaces[i].is_primary = surfaces[i].is_standard = TRUE;
        surfaces[i].desc.width = 1280;
        surfaces[i].desc.height = 800;
        surfaces[i].desc.pitch = 5120;
        surfaces[i].desc.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
        surfaces[i].desc.allocation_bytes = 4096000;
    }
    DXGK_ALLOCATIONLIST list[2] = {{.hDeviceSpecificAllocation = &surfaces[0]},
        {.hDeviceSpecificAllocation = &surfaces[1], .WriteOperation = 1}};
    DXGKARG_RENDER args = {
        .pCommand = (VOID *)&copy, .CommandLength = sizeof(copy),
        .pDmaBuffer = p->dma, .DmaSize = sizeof(p->dma),
        .pDmaBufferPrivateData = &p->private, .DmaBufferPrivateDataSize = sizeof(p->private),
        .pAllocationList = list, .AllocationListSize = 2,
        .pPatchLocationListOut = sites, .PatchLocationListOutSize = RTL_NUMBER_OF(sites),
    };
    const ULONG tiled = OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    /* Both linear primaries, then one side tiled, primary or not, then two
     * linear surfaces that are not primaries. */
    for (UINT pair = 0; pair < 4; ++pair) {
        const UINT tiled_side = pair < 3 ? pair : 0;
        surfaces[0].desc.flags = tiled_side == 1 ? tiled : 0;
        surfaces[1].desc.flags = tiled_side == 2 ? tiled : 0;
        surfaces[0].is_primary = surfaces[1].is_primary = pair == 0;
        memset(p, 0, sizeof(*p));
        memset(p->dma, 0xa5, sizeof(p->dma));
        args.pDmaBuffer = p->dma;
        args.pDmaBufferPrivateData = &p->private;
        CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
        const osvgpu_twod_surface source = {surfaces[0].gpu_virtual_address, 5120, 1280, 800,
            0, tiled_side == 1, 4096000};
        const osvgpu_twod_surface destination = {surfaces[1].gpu_virtual_address, 5120, 1280, 800,
            0, tiled_side == 2, 4096000};
        size_t words = 0;
        CHECK(osvgpu_encode_twod_rect(&source, &destination, 3, 7, 1, 8, 33, 3, 0,
            p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_OK);
        CHECK(p->private.dma_bytes == words * sizeof(ULONG) &&
            !memcmp(p->dma, p->expected, p->private.dma_bytes) && p->dma[words] == 0xa5a5a5a5);
    }
    /* Two linear surfaces must differ and not overlap, by one page at either
     * end; two tiled ones are never copied. */
    const ULONGLONG apart = surfaces[1].gpu_virtual_address;
    for (UINT refusal = 0; refusal < 4; ++refusal) {
        surfaces[0].desc.flags = surfaces[1].desc.flags = refusal == 3 ? tiled : 0;
        surfaces[0].is_primary = surfaces[1].is_primary = FALSE;
        surfaces[1].gpu_virtual_address =
            refusal == 0 ? surfaces[0].gpu_virtual_address + 4096000 - 4096 :
            refusal == 1 ? surfaces[0].gpu_virtual_address - (4096000 - 4096) : apart;
        list[1].hDeviceSpecificAllocation = &surfaces[refusal == 2 ? 0 : 1];
        memset(p, 0, sizeof(*p));
        memset(p->dma, 0x6b, sizeof(p->dma));
        args.pDmaBuffer = p->dma;
        args.pDmaBufferPrivateData = &p->private;
        check_render_failure(&args, STATUS_INVALID_PARAMETER);
    }
    memset(p, 0, sizeof(*p));
    printf("Colour copy offline: separate linear pairs and tiled/linear accepted; "
           "overlapping, same and tiled pairs refused\n");

    /* A linear BGRX8 texture is written from a linear BGRA8 surface only, with
     * the same words as a BGRA8 destination (card #179). */
    surfaces[0].desc.flags = surfaces[1].desc.flags = 0;
    surfaces[0].is_primary = surfaces[1].is_primary = FALSE;
    surfaces[0].is_standard = surfaces[1].is_standard = FALSE;
    surfaces[1].gpu_virtual_address = apart;
    list[1].hDeviceSpecificAllocation = &surfaces[1];
    static const ULONG no_alpha[] = {OSVGPU_DXGI_FORMAT_BGRX8_UNORM,
                                     OSVGPU_DXGI_FORMAT_BGRX8_SRGB};
    for (UINT i = 0; i < RTL_NUMBER_OF(no_alpha); ++i) {
        surfaces[1].desc.format = no_alpha[i];
        memset(p, 0, sizeof(*p));
        memset(p->dma, 0xa5, sizeof(p->dma));
        args.pDmaBuffer = p->dma;
        args.pDmaBufferPrivateData = &p->private;
        CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
        const osvgpu_twod_surface source = {surfaces[0].gpu_virtual_address, 5120, 1280, 800,
            0, 0, 4096000};
        const osvgpu_twod_surface destination = {surfaces[1].gpu_virtual_address, 5120, 1280,
            800, 0, 0, 4096000};
        size_t words = 0;
        CHECK(osvgpu_encode_twod_rect(&source, &destination, 3, 7, 1, 8, 33, 3, 0,
            p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_OK);
        CHECK(p->private.dma_bytes == words * sizeof(ULONG) &&
            !memcmp(p->dma, p->expected, p->private.dma_bytes) && p->dma[words] == 0xa5a5a5a5);
    }
    surfaces[1].desc.format = OSVGPU_DXGI_FORMAT_BGRX8_UNORM;
    for (UINT refusal = 0; refusal < 8; ++refusal) {
        surfaces[0].desc.format = refusal == 0 ? OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM :
            refusal == 1 ? OSVGPU_DXGI_FORMAT_BGRX8_UNORM :
            OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
        surfaces[0].desc.flags = refusal == 2 ? tiled : 0;
        surfaces[1].desc.flags = refusal == 3 ? tiled : 0;
        /* A flagless texture of another format whose pitch is wide enough:
         * only the rule's format check refuses it (the review of card #179). */
        surfaces[1].desc.format = refusal == 7 ? OSVGPU_ESCAPE_FORMAT_R8_UNORM :
            OSVGPU_DXGI_FORMAT_BGRX8_UNORM;
        surfaces[1].is_standard = refusal == 4;
        surfaces[1].is_primary = refusal == 5;
        /* Overlapping the source by a page. */
        surfaces[1].gpu_virtual_address = refusal == 6 ?
            surfaces[0].gpu_virtual_address + 4096000 - 4096 : apart;
        memset(p, 0, sizeof(*p));
        memset(p->dma, 0x6b, sizeof(p->dma));
        args.pDmaBuffer = p->dma;
        args.pDmaBufferPrivateData = &p->private;
        check_render_failure(&args, STATUS_INVALID_PARAMETER);
    }
    /* BGRX8 is not a source of a copy into BGRA8 either. */
    surfaces[0].desc.format = OSVGPU_DXGI_FORMAT_BGRX8_UNORM;
    surfaces[1].desc.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    surfaces[0].desc.flags = surfaces[1].desc.flags = 0;
    surfaces[1].is_standard = surfaces[1].is_primary = FALSE;
    surfaces[1].gpu_virtual_address = apart;
    memset(p, 0, sizeof(*p));
    args.pDmaBuffer = p->dma;
    args.pDmaBufferPrivateData = &p->private;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    surfaces[0].desc.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    surfaces[0].is_standard = surfaces[1].is_standard = TRUE;
    memset(p, 0, sizeof(*p));
    printf("BGRX8 copy offline: from linear BGRA8 only, into a linear texture only\n");

    /* R8 to R8 is a pitch-linear NV902D Y8 rectangle: one byte per texel, with
     * no widened RGBA surface. Other formats, layouts and a 64-byte pitch keep
     * the refusal (card #367). */
    const osvgpu_wddm_allocation color_source = surfaces[0], color_target = surfaces[1];
    for (UINT i = 0; i < 2; ++i) {
        surfaces[i].is_primary = surfaces[i].is_standard = FALSE;
        surfaces[i].desc.flags = 0;
        surfaces[i].desc.format = OSVGPU_ESCAPE_FORMAT_R8_UNORM;
    }
    surfaces[0].desc.width = 512;
    surfaces[0].desc.height = 256;
    surfaces[0].desc.pitch = 512;
    surfaces[0].desc.allocation_bytes = 512 * 256;
    surfaces[1].desc.width = 640;
    surfaces[1].desc.height = 320;
    surfaces[1].desc.pitch = 640;
    surfaces[1].desc.allocation_bytes = 640 * 320;
    surfaces[1].gpu_virtual_address = apart;
    pages[0].ByteCount = surfaces[0].desc.allocation_bytes;
    pages[1].ByteCount = surfaces[1].desc.allocation_bytes;
    list[1].hDeviceSpecificAllocation = &surfaces[1];
    memset(p, 0, sizeof(*p));
    memset(p->dma, 0xa5, sizeof(p->dma));
    args.pDmaBuffer = p->dma;
    args.pDmaBufferPrivateData = &p->private;
    CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
    const osvgpu_twod_surface byte_source = {surfaces[0].gpu_virtual_address, 512, 512, 256,
        0, 0, 512 * 256};
    const osvgpu_twod_surface byte_destination = {apart, 640, 640, 320, 0, 0, 640 * 320};
    size_t byte_words = 0;
    CHECK(osvgpu_encode_twod_rect_y8(&byte_source, &byte_destination, 3, 7, 1, 8, 33, 3,
        p->expected, RTL_NUMBER_OF(p->expected), &byte_words) == OSVGPU_OK);
    CHECK(p->private.dma_bytes == byte_words * sizeof(ULONG) &&
        !memcmp(p->dma, p->expected, p->private.dma_bytes) &&
        p->dma[byte_words] == 0xa5a5a5a5 && p->dma[3] == 0xf3 && p->dma[22] == 0xf3);
    const osvgpu_wddm_allocation r8_source = surfaces[0], r8_target = surfaces[1];
    /* Matching A8 allocations take the same raw Y8 path. Mixed R8/A8 pairs in
     * the refusal loop still do not. */
    surfaces[0].desc.format = surfaces[1].desc.format = OSVGPU_ESCAPE_FORMAT_A8_UNORM;
    memset(p, 0, sizeof(*p));
    memset(p->dma, 0xa5, sizeof(p->dma));
    args.pDmaBuffer = p->dma;
    args.pDmaBufferPrivateData = &p->private;
    CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
    byte_words = 0;
    CHECK(osvgpu_encode_twod_rect_y8(&byte_source, &byte_destination, 3, 7, 1, 8, 33, 3,
        p->expected, RTL_NUMBER_OF(p->expected), &byte_words) == OSVGPU_OK);
    CHECK(p->private.dma_bytes == byte_words * sizeof(ULONG) &&
        !memcmp(p->dma, p->expected, p->private.dma_bytes) &&
        p->dma[byte_words] == 0xa5a5a5a5 && p->dma[3] == 0xf3 && p->dma[22] == 0xf3);
    surfaces[0] = r8_source;
    surfaces[1] = r8_target;
    for (UINT refusal = 0; refusal < 9; ++refusal) {
        surfaces[0] = r8_source;
        surfaces[1] = r8_target;
        switch (refusal) {
        case 0: surfaces[0].desc.format = OSVGPU_ESCAPE_FORMAT_A8_UNORM; break;
        case 1: surfaces[1].desc.format = OSVGPU_ESCAPE_FORMAT_A8_UNORM; break;
        case 2: surfaces[0].desc.flags = tiled; break;
        case 3: surfaces[1].desc.flags = tiled; break;
        case 4: surfaces[1].desc.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM; break;
        case 5: surfaces[1].desc.pitch = 640 - 64; break;
        case 6: surfaces[1].desc.allocation_bytes -= 128; break;
        case 7: surfaces[0].is_primary = TRUE; break;
        default: surfaces[1].is_standard = TRUE; break;
        }
        memset(p, 0, sizeof(*p));
        args.pDmaBuffer = p->dma;
        args.pDmaBufferPrivateData = &p->private;
        check_render_failure(&args, STATUS_INVALID_PARAMETER);
    }
    surfaces[0] = color_source;
    surfaces[1] = color_target;
    pages[0].ByteCount = pages[1].ByteCount = 4096000;

    /* The level copy: linear surface 0 into one level of the mip chain in
     * surface 1, 1280x800 with five levels (the last is 80x50). */
    struct osvgpu_mip_layout chain;
    CHECK(!osvgpu_color_mip_layout_make(OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM, 1280, 800, 5,
        &chain));
    const ULONG chain_flags = OSVGPU_UMD_RESOURCE_TILED_MIPS |
        (5u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    const ULONG chain_bytes = (chain.bytes + 4095u) & ~4095u;
    pages[1].ByteCount = chain_bytes;
    surfaces[0].desc.flags = 0;
    surfaces[1].desc.version = OSVGPU_UMD_RESOURCE_VERSION;
    surfaces[1].desc.flags = chain_flags;
    surfaces[1].desc.pitch = chain.levels[0].row_bytes;
    surfaces[1].desc.allocation_bytes = chain_bytes;
    surfaces[1].gpu_virtual_address = apart;
    list[1].hDeviceSpecificAllocation = &surfaces[1];
    osvgpu_wddm_level_copy leveled = {
        {OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION, sizeof(leveled),
         OSVGPU_WDDM_COMMAND_COPY_COLOR_LEVEL, 3, 7, 1, 8, 33, 3},
    };
    args.pCommand = &leveled;
    args.CommandLength = sizeof(leveled);
    for (UINT level = 0; level < 5; ++level) {
        leveled.destination_level = level;
        memset(p, 0, sizeof(*p));
        memset(p->dma, 0xa5, sizeof(p->dma));
        args.pDmaBuffer = p->dma;
        args.pDmaBufferPrivateData = &p->private;
        CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
        const osvgpu_twod_surface source = {surfaces[0].gpu_virtual_address, 5120, 1280, 800,
            0, 0, 4096000};
        const osvgpu_twod_surface destination = {
            apart + chain.levels[level].offset, chain.levels[level].row_bytes,
            chain.levels[level].width, chain.levels[level].height, 0, 1,
            chain.levels[level].bytes};
        size_t words = 0;
        CHECK(osvgpu_encode_twod_rect(&source, &destination, 3, 7, 1, 8, 33, 3, 0,
            p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_OK);
        CHECK(p->private.dma_bytes == words * sizeof(ULONG) &&
            !memcmp(p->dma, p->expected, p->private.dma_bytes) && p->dma[words] == 0xa5a5a5a5);
    }
    const osvgpu_wddm_level_copy accepted = leveled;
    const osvgpu_wddm_allocation linear_source = surfaces[0], chain_target = surfaces[1];
    for (UINT refusal = 0; refusal < 12; ++refusal) {
        leveled = accepted; /* level 4 */
        surfaces[0] = linear_source;
        surfaces[1] = chain_target;
        list[1].hDeviceSpecificAllocation = &surfaces[1];
        args.CommandLength = sizeof(leveled);
        switch (refusal) {
        case 0: leveled.destination_level = 5; break;
        case 1: leveled.destination_level = 0xffffffffu; break;
        case 2: leveled.copy.width = chain.levels[4].width; break; /* from x = 1 */
        case 3: leveled.copy.destination_y = chain.levels[4].height - 2; break;
        case 4: leveled.copy.operation = OSVGPU_WDDM_COMMAND_COPY_COLOR; break;
        case 5: leveled.copy.size = sizeof(leveled.copy); break;
        case 6: args.CommandLength = sizeof(leveled.copy); break;
        case 7: surfaces[1].desc.flags |= OSVGPU_UMD_RESOURCE_TILED_ARRAY; break;
        case 8: /* a descriptor whose size is below the layout's */
            surfaces[1].desc.allocation_bytes = chain_bytes - 4096; break;
        case 9: /* a tiled source */
            surfaces[0].desc.flags = tiled; break;
        case 10: surfaces[1].desc.format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM; break;
        default: /* a one-level destination takes COPY_COLOR, not this */
            surfaces[1] = linear_source;
            surfaces[1].gpu_virtual_address = apart;
            leveled.destination_level = 0;
            break;
        }
        memset(p, 0, sizeof(*p));
        memset(p->dma, 0x6b, sizeof(p->dma));
        args.pDmaBuffer = p->dma;
        args.pDmaBufferPrivateData = &p->private;
        check_render_failure(&args, STATUS_INVALID_PARAMETER);
    }
    /* For a tiled array the packet's level is the D3D subresource. Each layer's
     * mip chain starts at its own offset (card #367). */
    struct osvgpu_mip_layout array;
    uint32_t array_bytes32;
    CHECK(!osvgpu_color_array_layout_make(OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM,
        1280, 800, 5, 3, &array, &array_bytes32));
    pages[1].ByteCount = (ULONG)array_bytes32;
    surfaces[0] = linear_source;
    surfaces[1] = chain_target;
    surfaces[1].desc.magic = OSVGPU_UMD_RESOURCE_MAGIC;
    surfaces[1].desc.version = OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION;
    surfaces[1].desc.size = sizeof(surfaces[1].desc);
    surfaces[1].desc.flags = chain_flags | OSVGPU_UMD_RESOURCE_TILED_ARRAY |
        (3u << OSVGPU_UMD_RESOURCE_LAYER_SHIFT);
    surfaces[1].desc.pitch = array.levels[0].row_bytes;
    surfaces[1].desc.allocation_bytes = array_bytes32;
    list[1].hDeviceSpecificAllocation = &surfaces[1];
    for (UINT sub = 0; sub < 15; ++sub) {
        struct osvgpu_array_span span;
        CHECK(!osvgpu_array_span_make(&array, 3, array_bytes32, sub, &span));
        leveled = accepted;
        leveled.destination_level = sub;
        memset(p, 0, sizeof(*p));
        memset(p->dma, 0xa5, sizeof(p->dma));
        args.pDmaBuffer = p->dma;
        args.pDmaBufferPrivateData = &p->private;
        CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
        const struct osvgpu_mip_level *level = &array.levels[span.mip];
        const osvgpu_twod_surface source = {surfaces[0].gpu_virtual_address, 5120, 1280, 800,
            0, 0, 4096000};
        const osvgpu_twod_surface destination = {apart + span.begin, level->row_bytes,
            level->width, level->height, 0, 1, level->bytes};
        size_t words = 0;
        CHECK(osvgpu_encode_twod_rect(&source, &destination, 3, 7, 1, 8, 33, 3, 0,
            p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_OK);
        CHECK(p->private.dma_bytes == words * sizeof(ULONG) &&
            !memcmp(p->dma, p->expected, p->private.dma_bytes) && p->dma[words] == 0xa5a5a5a5);
    }
    leveled.destination_level = 15;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    surfaces[1].desc.allocation_bytes = array_bytes32 - 4096;
    leveled.destination_level = 14;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    pages[1].ByteCount = chain_bytes;

    /* A level of a BGRX8 UNORM chain is written from a linear BGRA8 surface,
     * with the same words as a level of a BGRA8 chain (card #250). */
    struct osvgpu_mip_layout opaque;
    CHECK(!osvgpu_color_mip_layout_make(OSVGPU_DXGI_FORMAT_BGRX8_UNORM, 1280, 800, 5,
        &opaque));
    CHECK(opaque.bytes == chain.bytes);
    surfaces[0] = linear_source;
    surfaces[1] = chain_target;
    surfaces[1].is_standard = surfaces[1].is_primary = FALSE;
    surfaces[1].desc.format = OSVGPU_DXGI_FORMAT_BGRX8_UNORM;
    const osvgpu_wddm_allocation opaque_target = surfaces[1];
    list[1].hDeviceSpecificAllocation = &surfaces[1];
    for (UINT level = 0; level < 5; ++level) {
        leveled = accepted;
        leveled.destination_level = level;
        memset(p, 0, sizeof(*p));
        memset(p->dma, 0xa5, sizeof(p->dma));
        args.pDmaBuffer = p->dma;
        args.pDmaBufferPrivateData = &p->private;
        CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
        const osvgpu_twod_surface source = {surfaces[0].gpu_virtual_address, 5120, 1280, 800,
            0, 0, 4096000};
        const osvgpu_twod_surface destination = {
            apart + opaque.levels[level].offset, opaque.levels[level].row_bytes,
            opaque.levels[level].width, opaque.levels[level].height, 0, 1,
            opaque.levels[level].bytes};
        size_t words = 0;
        CHECK(osvgpu_encode_twod_rect(&source, &destination, 3, 7, 1, 8, 33, 3, 0,
            p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_OK);
        CHECK(p->private.dma_bytes == words * sizeof(ULONG) &&
            !memcmp(p->dma, p->expected, p->private.dma_bytes) && p->dma[words] == 0xa5a5a5a5);
    }
    /* The last is a chain of another four-byte format with a layout of its own:
     * only the level copy's format check refuses it. */
    struct osvgpu_mip_layout ten;
    CHECK(!osvgpu_color_mip_layout_make(OSVGPU_DXGI_FORMAT_RGB10A2_UNORM, 1280, 800, 5,
        &ten) && ten.bytes == chain.bytes);
    for (UINT refusal = 0; refusal < 7; ++refusal) {
        leveled = accepted; /* level 4 */
        surfaces[0] = linear_source;
        surfaces[1] = opaque_target;
        switch (refusal) {
        case 0: surfaces[0].desc.format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM; break;
        case 1: surfaces[0].desc.format = OSVGPU_DXGI_FORMAT_BGRX8_UNORM; break;
        case 2: surfaces[1].desc.format = OSVGPU_DXGI_FORMAT_BGRX8_SRGB; break;
        case 3: surfaces[1].is_standard = TRUE; break;
        case 4: surfaces[1].is_primary = TRUE; break;
        case 5: surfaces[1].desc.flags |= OSVGPU_UMD_RESOURCE_TILED_ARRAY; break;
        default: surfaces[1].desc.format = OSVGPU_DXGI_FORMAT_RGB10A2_UNORM; break;
        }
        memset(p, 0, sizeof(*p));
        memset(p->dma, 0x6b, sizeof(p->dma));
        args.pDmaBuffer = p->dma;
        args.pDmaBufferPrivateData = &p->private;
        check_render_failure(&args, STATUS_INVALID_PARAMETER);
    }

    /* COPY_COLOR still refuses a chain with more than one level. */
    surfaces[0] = linear_source;
    surfaces[1] = chain_target;
    args.pCommand = (VOID *)&copy;
    args.CommandLength = sizeof(copy);
    memset(p, 0, sizeof(*p));
    memset(p->dma, 0x6b, sizeof(p->dma));
    args.pDmaBuffer = p->dma;
    args.pDmaBufferPrivateData = &p->private;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    memset(p, 0, sizeof(*p));
    printf("Level copy offline: all five levels accepted at their offsets; "
           "12 bad requests and a COPY_COLOR into the chain refused\n");
    printf("BGRX8 level copy offline: all five levels accepted from linear BGRA8; "
           "7 bad requests refused\n");

    /* The level copy from a smaller level of a linear BGRA8 chain (card #296):
     * surface 0 as a 1280x800 chain, its levels one after another from the
     * start, rows rounded up to 256 bytes. Level places are written out here,
     * not taken from the driver's helper; the allocation ends with level 4. */
    {
        static const struct { ULONG offset, pitch, width, height; } places[] = {
            {4096000, 2560, 640, 400}, {5120000, 1280, 320, 200},
            {5376000, 768, 160, 100}, {5452800, 512, 80, 50},
        };
        const ULONG source_bytes = 5478400;
        const ULONG linear_pages = pages[0].ByteCount;
        osvgpu_wddm_level_source_copy from = {accepted, 1};
        from.level.copy.size = sizeof(from);
        from.level.destination_level = 1;
        osvgpu_wddm_allocation chain_source = linear_source;
        /* A Direct3D 9 texture is neither (the BGRX copies above left both set). */
        chain_source.is_primary = chain_source.is_standard = FALSE;
        chain_source.desc.allocation_bytes = source_bytes;
        surfaces[0] = chain_source;
        surfaces[1] = chain_target;
        pages[0].ByteCount = source_bytes;
        list[1].hDeviceSpecificAllocation = &surfaces[1];
        /* Level 0 of such a chain goes through the level copy there was (card
         * #312): it takes the allocation that holds all the levels as its
         * linear source, at the start, with level 0's size and pitch. */
        {
            osvgpu_wddm_level_copy whole = accepted;
            whole.copy.source_x = whole.copy.source_y = 0;
            whole.copy.destination_x = whole.copy.destination_y = 0;
            whole.copy.width = 1280;
            whole.copy.height = 800;
            whole.destination_level = 0;
            memset(p, 0, sizeof(*p));
            memset(p->dma, 0xa5, sizeof(p->dma));
            args.pCommand = &whole;
            args.CommandLength = sizeof(whole);
            args.pDmaBuffer = p->dma;
            args.pDmaBufferPrivateData = &p->private;
            CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
            const osvgpu_twod_surface source = {chain_source.gpu_virtual_address, 5120,
                1280, 800, 0, 0, source_bytes};
            const osvgpu_twod_surface destination = {
                apart + chain.levels[0].offset, chain.levels[0].row_bytes,
                chain.levels[0].width, chain.levels[0].height, 0, 1,
                chain.levels[0].bytes};
            size_t words = 0;
            CHECK(osvgpu_encode_twod_rect(&source, &destination, 0, 0, 0, 0, 1280, 800, 0,
                p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_OK);
            CHECK(p->private.dma_bytes == words * sizeof(ULONG) &&
                !memcmp(p->dma, p->expected, p->private.dma_bytes) &&
                p->dma[words] == 0xa5a5a5a5);
            printf("Level copy offline: level 0 taken from a linear chain allocation\n");
        }
        args.pCommand = &from;
        args.CommandLength = sizeof(from);
#if OSVGPU_INTERNAL_D3D9_HAL
        for (UINT level = 1; level <= 4; ++level) {
            from.source_level = level;
            memset(p, 0, sizeof(*p));
            memset(p->dma, 0xa5, sizeof(p->dma));
            args.pDmaBuffer = p->dma;
            args.pDmaBufferPrivateData = &p->private;
            CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
            const osvgpu_twod_surface source = {
                chain_source.gpu_virtual_address + places[level - 1].offset,
                places[level - 1].pitch, places[level - 1].width,
                places[level - 1].height, 0, 0,
                (ULONGLONG)places[level - 1].pitch * places[level - 1].height};
            const osvgpu_twod_surface destination = {
                apart + chain.levels[1].offset, chain.levels[1].row_bytes,
                chain.levels[1].width, chain.levels[1].height, 0, 1,
                chain.levels[1].bytes};
            size_t words = 0;
            CHECK(osvgpu_encode_twod_rect(&source, &destination, 3, 7, 1, 8, 33, 3, 0,
                p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_OK);
            CHECK(p->private.dma_bytes == words * sizeof(ULONG) &&
                !memcmp(p->dma, p->expected, p->private.dma_bytes) &&
                p->dma[words] == 0xa5a5a5a5);
        }
        const osvgpu_wddm_level_source_copy named = from; /* source level 4 */
        for (UINT refusal = 0; refusal < 13; ++refusal) {
            from = named;
            surfaces[0] = chain_source;
            surfaces[1] = chain_target;
            pages[0].ByteCount = source_bytes;
            switch (refusal) {
            case 0: from.source_level = 0; break;
            /* 40x25 holds the rectangle, but the allocation ends before it. */
            case 1: from.source_level = 5; break;
            case 2: from.source_level = 31; break;
            case 3: from.source_level = 0xffffffffu; break;
            case 4: /* one byte short of level 4 */
                surfaces[0].desc.allocation_bytes = pages[0].ByteCount = source_bytes - 1;
                break;
            case 5: surfaces[0].desc.pitch = 5376; break; /* not the chain's */
            case 6: /* RGBA8 on both sides: only the source's format differs */
                surfaces[0].desc.format = surfaces[1].desc.format =
                    OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
                break;
            case 7: surfaces[0].is_primary = TRUE; break;
            case 8: surfaces[0].is_standard = TRUE; break;
            case 9: from.level.copy.source_x = 48; break; /* 33 wide, in 80 */
            case 10: from.level.copy.size = sizeof(from.level); break;
            case 11: from.level.copy.operation = OSVGPU_WDDM_COMMAND_COPY_COLOR; break;
            default: surfaces[0].desc.allocation_bytes = pages[0].ByteCount = places[3].offset - 1; break; /* ends before level 4 begins */
            }
            memset(p, 0, sizeof(*p));
            memset(p->dma, 0x6b, sizeof(p->dma));
            args.pDmaBuffer = p->dma;
            args.pDmaBufferPrivateData = &p->private;
            check_render_failure(&args, STATUS_INVALID_PARAMETER);
        }
        from = named; /* and the unchanged request is still taken */
        surfaces[0] = chain_source;
        surfaces[1] = chain_target;
        pages[0].ByteCount = source_bytes;
        memset(p, 0, sizeof(*p));
        args.pDmaBuffer = p->dma;
        args.pDmaBufferPrivateData = &p->private;
        CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
        printf("Level source copy offline: source levels 1 to 4 read at their places; "
               "13 bad requests refused\n");
#else
        (void)places;
        memset(p, 0, sizeof(*p));
        memset(p->dma, 0x6b, sizeof(p->dma));
        args.pDmaBuffer = p->dma;
        args.pDmaBufferPrivateData = &p->private;
        check_render_failure(&args, STATUS_INVALID_PARAMETER);
        printf("Level source copy offline: refused without the D3D9 switch\n");
#endif
        pages[0].ByteCount = linear_pages;
        memset(p, 0, sizeof(*p));
    }

    /* A command that names a shared surface VidMm has taken out of the
     * aperture (no backing pages, no GPU address) is refused while Render
     * builds it (card #96), as source and as destination. */
    surfaces[0] = linear_source;
    surfaces[1] = linear_source;
    surfaces[1].gpu_virtual_address = apart;
    surfaces[0].desc.flags = tiled;
    for (UINT side = 0; side < 2; ++side) {
        const osvgpu_wddm_allocation saved = surfaces[side];
        surfaces[side].section_backed = TRUE;
        surfaces[side].is_primary = surfaces[side].is_standard = FALSE;
        args.pCommand = (VOID *)&copy;
        args.CommandLength = sizeof(copy);
        memset(p, 0, sizeof(*p));
        args.pDmaBuffer = p->dma;
        args.pDmaBufferPrivateData = &p->private;
        list[1].hDeviceSpecificAllocation = &surfaces[1];
        CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
        surfaces[side].backing_mdl = NULL;
        surfaces[side].gpu_virtual_address = 0;
        memset(p, 0, sizeof(*p));
        memset(p->dma, 0x6b, sizeof(p->dma));
        args.pDmaBuffer = p->dma;
        args.pDmaBufferPrivateData = &p->private;
        check_render_failure(&args, STATUS_INVALID_PARAMETER);
        surfaces[side] = saved;
    }
    memset(p, 0, sizeof(*p));
    printf("Unmapped shared surface offline: a copy naming it is refused, "
           "as source and as destination\n");
}

static void vulkan_buffer_copy(void)
{
    struct test_submission *p = &packets[published];
    const UINT previous_fence = notified_fence;
    osvgpu_wddm_buffer_copy copy = {
        OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION, sizeof(copy),
        OSVGPU_WDDM_COMMAND_COPY_BUFFER, 64, 128, 256,
    };
    MDL pages[2] = {{.ByteCount = 8192}, {.ByteCount = 8192}};
    osvgpu_wddm_allocation buffers[2] = {
        {.magic = OSVGPU_WDDM_ALLOCATION_MAGIC, .backing_mdl = &pages[0],
         .backing_system_address = (PVOID)(ULONG_PTR)0x100000,
         .gpu_virtual_address = 0x3200000000ull,
         .desc = {.width = 8192, .height = 1, .pitch = 8192,
             .flags = OSVGPU_UMD_RESOURCE_BUFFER, .allocation_bytes = 8192,
             .user_address = 0x100000}},
        {.magic = OSVGPU_WDDM_ALLOCATION_MAGIC, .backing_mdl = &pages[1],
         .backing_system_address = (PVOID)(ULONG_PTR)0x200000,
         .gpu_virtual_address = 0x3300000000ull,
         .desc = {.width = 8192, .height = 1, .pitch = 8192,
             .flags = OSVGPU_UMD_RESOURCE_BUFFER, .allocation_bytes = 8192,
             .user_address = 0x200000}},
    };
    DXGK_ALLOCATIONLIST list[2] = {{.hDeviceSpecificAllocation = &buffers[0]},
        {.hDeviceSpecificAllocation = &buffers[1], .WriteOperation = 1}};
    DXGKARG_RENDER args = {
        .pCommand = &copy, .CommandLength = sizeof(copy),
        .pDmaBuffer = p->dma, .DmaSize = sizeof(p->dma),
        .pDmaBufferPrivateData = &p->private, .DmaBufferPrivateDataSize = sizeof(p->private),
        .pAllocationList = list, .AllocationListSize = 2,
        .pPatchLocationListOut = sites, .PatchLocationListOutSize = RTL_NUMBER_OF(sites),
    };
    memset(p, 0, sizeof(*p));
    if (!OSVGPU_INTERNAL_VULKAN_BUFFER_COPY) {
        check_render_failure(&args, STATUS_INVALID_PARAMETER);
        printf("Vulkan copy offline: default gate rejected the packet\n");
        return;
    }

    list[0].WriteOperation = 1;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    list[0].WriteOperation = 0;
    list[1].WriteOperation = 0;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    list[1].WriteOperation = 1;
    list[1].hDeviceSpecificAllocation = &buffers[0];
    copy.destination_offset = 512;
    args.pDmaBuffer = p->dma;
    args.DmaSize = sizeof(p->dma);
    memset(p->dma, 0xa5, sizeof(p->dma));
    CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
    CHECK(p->private.dma_bytes == OSVGPU_TWOD_COPY_DWORDS * sizeof(ULONG));
    const osvgpu_twod_buffer alias = { .gpu_va = buffers[0].gpu_virtual_address,
        .allocation_bytes = buffers[0].desc.allocation_bytes };
    size_t alias_words = 0;
    CHECK(osvgpu_encode_twod_bytes(&alias, &alias, 64, 512, 256, p->expected,
        RTL_NUMBER_OF(p->expected), &alias_words) == OSVGPU_OK);
    CHECK(p->private.dma_bytes == alias_words * sizeof(ULONG) &&
        !memcmp(p->dma, p->expected, p->private.dma_bytes) &&
        p->dma[alias_words] == 0xa5a5a5a5);
    copy.destination_offset = 128;
    copy.destination_offset = 100;
    args.pDmaBuffer = p->dma;
    args.pDmaBufferPrivateData = &p->private;
    memset(p->dma, 0x6b, sizeof(p->dma));
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    copy.destination_offset = 128;
    list[1].hDeviceSpecificAllocation = &buffers[1];
    buffers[1].desc.user_address = 0x102000;
    copy.source_offset = 1;
    copy.destination_offset = 5;
    copy.bytes = 3;
    args.pDmaBuffer = p->dma;
    args.DmaSize = sizeof(p->dma);
    memset(p->dma, 0xa5, sizeof(p->dma));
    CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
    osvgpu_twod_buffer byte_source = { .gpu_va = buffers[0].gpu_virtual_address,
        .allocation_bytes = buffers[0].desc.allocation_bytes };
    osvgpu_twod_buffer byte_destination = { .gpu_va = buffers[1].gpu_virtual_address,
        .allocation_bytes = buffers[1].desc.allocation_bytes };
    size_t byte_words = 0;
    CHECK(osvgpu_encode_twod_bytes(&byte_source, &byte_destination, 1, 5, 3,
        p->expected, RTL_NUMBER_OF(p->expected), &byte_words) == OSVGPU_OK);
    CHECK(p->private.dma_bytes == byte_words * sizeof(ULONG) &&
        !memcmp(p->dma, p->expected, p->private.dma_bytes) &&
        p->dma[byte_words] == 0xa5a5a5a5);
    buffers[1].desc.user_address = 0x100000;
    copy.source_offset = 0;
    copy.destination_offset = 0;
    args.pDmaBuffer = p->dma;
    args.pDmaBufferPrivateData = &p->private;
    memset(p->dma, 0x6b, sizeof(p->dma));
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    buffers[1].desc.user_address = 0x102000;
    copy.source_offset = 64;
    copy.destination_offset = 128;
    copy.bytes = 256;
    --pages[1].ByteCount;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    ++pages[1].ByteCount;
    copy.source_offset = 8191;
    copy.bytes = 2;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    copy.source_offset = 64;
    copy.bytes = 256;
    copy.destination_offset = 8192 - 4;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    copy.destination_offset = 128;
    /* Graphics and transfer buffers can have logical width below pitch. */
    buffers[0].desc.width = buffers[1].desc.width = 112;
    copy.source_offset = copy.destination_offset = 108;
    copy.bytes = 4;
    CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
    args.pDmaBuffer = p->dma;
    args.pDmaBufferPrivateData = &p->private;
    ++copy.source_offset;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    --copy.source_offset;
    ++copy.destination_offset;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    buffers[0].desc.width = buffers[1].desc.width = 8192;
    copy.source_offset = 64;
    copy.destination_offset = 128;
    copy.bytes = 256;
    printf("Vulkan copy offline: logical width permits final in-range copy and rejects padding\n");
    args.MultipassOffset = 1;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    args.MultipassOffset = 0;
    --args.DmaBufferPrivateDataSize;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    ++args.DmaBufferPrivateDataSize;
    args.DmaSize = 4;
    check_render_failure(&args, STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);
    args.DmaSize = sizeof(p->dma);
    twod_status = STATUS_DEVICE_NOT_READY;
    check_render_failure(&args, twod_status);
    twod_status = STATUS_SUCCESS;

    const osvgpu_twod_buffer source = { .gpu_va = buffers[0].gpu_virtual_address,
        .allocation_bytes = buffers[0].desc.allocation_bytes };
    osvgpu_twod_buffer destination = source;
    destination.gpu_va = buffers[1].gpu_virtual_address;
    size_t words;
    CHECK(osvgpu_encode_twod_bytes(&source, &destination, 64, 128, 256,
        p->expected, RTL_NUMBER_OF(p->expected), &words) == OSVGPU_OK);
    p->bytes = (ULONG)(words * sizeof(ULONG));
    args.DmaSize = p->bytes;
    CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
    CHECK(args.pDmaBuffer == p->dma + words && p->private.dma_bytes == p->bytes &&
        !memcmp(p->dma, p->expected, p->bytes) && !p->private.dma_buffer &&
        /* Render hands DxgKrnl the end of the private record; that is what
         * makes the submitted private-data range cover the copy's words. */
        args.pDmaBufferPrivateData == (PVOID)(&p->private + 1) &&
        args.DmaBufferPrivateDataSize == sizeof(p->private) &&
        args.DmaSize == p->bytes && !args.MultipassOffset &&
        args.pPatchLocationListOut == sites && !memcmp(sites, sentinel, sizeof(sites)) &&
        p->dma[words] == 0xa5a5a5a5);

    memset(p->dma, 0x6b, sizeof(p->dma));

    DXGKARG_SUBMITCOMMAND submit = {
        .hContext = &context, .DmaBufferSize = p->bytes, .DmaBufferSubmissionEndOffset = p->bytes,
        .pDmaBufferPrivateData = &p->private, .DmaBufferPrivateDataSize = sizeof(p->private),
        .DmaBufferPrivateDataSubmissionEndOffset = sizeof(p->private), .SubmissionFenceId = 57,
    };
    const UINT copy_end = FIELD_OFFSET(osvgpu_wddm_dma_private, buffer_copy_dma) +
        p->bytes;
    submit.DmaBufferPrivateDataSubmissionEndOffset = copy_end - 1;
    CHECK(osvgpu_wddm_submit_command(&adapter, &submit) == STATUS_INVALID_PARAMETER);
    submit.DmaBufferPrivateDataSubmissionEndOffset = sizeof(p->private) + 1;
    CHECK(osvgpu_wddm_submit_command(&adapter, &submit) == STATUS_INVALID_PARAMETER);
    submit.DmaBufferPrivateDataSubmissionEndOffset = copy_end;
    submit.DmaBufferPrivateDataSubmissionStartOffset = sizeof(ULONG);
    CHECK(osvgpu_wddm_submit_command(&adapter, &submit) == STATUS_INVALID_PARAMETER);
    submit.DmaBufferPrivateDataSubmissionStartOffset = 0;
    submit.DmaBufferSubmissionStartOffset = sizeof(ULONG);
    submit.DmaBufferSubmissionEndOffset += sizeof(ULONG);
    submit.DmaBufferSize += sizeof(ULONG);
    CHECK(osvgpu_wddm_submit_command(&adapter, &submit) == STATUS_INVALID_PARAMETER);
    submit.DmaBufferSubmissionStartOffset = 0;
    submit.DmaBufferSubmissionEndOffset = p->bytes - sizeof(ULONG);
    p->private.dma_bytes = submit.DmaBufferSubmissionEndOffset;
    CHECK(osvgpu_wddm_submit_command(&adapter, &submit) == STATUS_INVALID_PARAMETER);
    p->private.dma_bytes = submit.DmaBufferSubmissionEndOffset = p->bytes;
    submit.DmaBufferSize = p->bytes;
    CHECK(!adapter.graphics_queue_count && notified_fence == previous_fence);

    adapter.graphics_accepting_submissions = FALSE;
    CHECK(osvgpu_wddm_submit_command(&adapter, &submit) == STATUS_DEVICE_NOT_READY);
    CHECK(!adapter.graphics_queue_count && notified_fence == previous_fence);
    adapter.graphics_accepting_submissions = TRUE;
    CHECK(osvgpu_wddm_submit_command(&adapter, &submit) == STATUS_SUCCESS);
    CHECK(adapter.graphics_queue_count == 1 && notified_fence == previous_fence);
    *gpget = *gpput;
    osvgpu_wddm_graphics_completion_timer(timer, &adapter);
    CHECK(adapter.graphics_queue_count == 1 && notified_fence == previous_fence);
    complete();
    CHECK(!adapter.graphics_queue_count && notified_fence == 57 && !faulted_fence);
    printf("Vulkan copy offline: %lu DMA bytes, overwritten Render DMA, submission ranges and scheduler fence 57 passed\n", p->bytes);
}

/* ICDs up to 2026.11.27.357 put as many as 65472 bytes in one COPY_BUFFER
 * packet. This miniport must keep accepting every such packet, emit it as
 * surfaces on a 128-byte grid inside both allocations, and schedule it. This
 * is the "older ICD, this miniport" pairing through the production Render and
 * SubmitCommand callbacks. */
static void vulkan_buffer_copy_legacy(void)
{
    if (!OSVGPU_INTERNAL_VULKAN_BUFFER_COPY) return;
    enum { BYTES = 20 * 4096, RECT = OSVGPU_TWOD_COPY_DWORDS };
    struct test_submission *p = &packets[published];
    osvgpu_wddm_buffer_copy copy = {
        OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION, sizeof(copy),
        OSVGPU_WDDM_COMMAND_COPY_BUFFER, 0, 0, 0,
    };
    MDL pages[2] = {{.ByteCount = BYTES}, {.ByteCount = BYTES}};
    osvgpu_wddm_allocation buffers[2] = {
        {.magic = OSVGPU_WDDM_ALLOCATION_MAGIC, .backing_mdl = &pages[0],
         .backing_system_address = (PVOID)(ULONG_PTR)0x100000,
         .gpu_virtual_address = 0x3200000000ull,
         .desc = {.width = BYTES, .height = 1, .pitch = BYTES,
             .flags = OSVGPU_UMD_RESOURCE_BUFFER, .allocation_bytes = BYTES,
             .user_address = 0x100000}},
        {.magic = OSVGPU_WDDM_ALLOCATION_MAGIC, .backing_mdl = &pages[1],
         .backing_system_address = (PVOID)(ULONG_PTR)0x200000,
         .gpu_virtual_address = 0x3300000000ull,
         .desc = {.width = BYTES, .height = 1, .pitch = BYTES,
             .flags = OSVGPU_UMD_RESOURCE_BUFFER, .allocation_bytes = BYTES,
             .user_address = 0x200000}},
    };
    DXGK_ALLOCATIONLIST list[2] = {{.hDeviceSpecificAllocation = &buffers[0]},
        {.hDeviceSpecificAllocation = &buffers[1], .WriteOperation = 1}};
    DXGKARG_RENDER args = {
        .pCommand = &copy, .CommandLength = sizeof(copy),
        .pDmaBuffer = p->dma, .DmaSize = sizeof(p->dma),
        .pDmaBufferPrivateData = &p->private, .DmaBufferPrivateDataSize = sizeof(p->private),
        .pAllocationList = list, .AllocationListSize = 2,
        .pPatchLocationListOut = sites, .PatchLocationListOutSize = RTL_NUMBER_OF(sites),
    };
    static const ULONG sizes[] = {65280, 65281, 65408, 65471, 65472};
    static const ULONG offsets[][2] = {{0, 0}, {1, 0}, {0, 127}, {63, 5}, {64, 192},
        {127, 127}, {BYTES - 65472, BYTES - 65472}, {BYTES - 65472, 0}};
    ULONG packets_checked = 0;
    for (UINT i = 0; i < RTL_NUMBER_OF(sizes); ++i)
        for (UINT j = 0; j < RTL_NUMBER_OF(offsets); ++j) {
            copy.bytes = sizes[i];
            copy.source_offset = offsets[j][0];
            copy.destination_offset = offsets[j][1];
            memset(&p->private, 0, sizeof(p->private));
            memset(p->dma, 0xa5, sizeof(p->dma));
            args.pDmaBuffer = p->dma;
            args.pDmaBufferPrivateData = &p->private;
            CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
            const UINT rects = copy.bytes > OSVGPU_TWOD_BYTE_RECT_MAX ? 2u : 1u;
            const UINT words = rects * RECT;
            CHECK(p->private.dma_bytes == words * sizeof(ULONG) &&
                args.pDmaBuffer == p->dma + words && p->dma[words] == 0xa5a5a5a5 &&
                !memcmp(p->private.buffer_copy_dma, p->dma, p->private.dma_bytes));
            ULONG done = 0;
            for (UINT r = 0; r < rects; ++r) {
                ULONG regs[0x900 / 4];
                memset(regs, 0, sizeof(regs));
                const uint32_t *stream = p->dma + r * RECT;
                for (UINT at = 0; at < RECT;) {
                    const uint32_t header = stream[at++];
                    const UINT method = (header & 0x1fffu), count = (header >> 16) & 0x1fffu;
                    CHECK(method + count <= RTL_NUMBER_OF(regs) && count <= RECT - at);
                    for (UINT k = 0; k < count; ++k) regs[method + k] = stream[at++];
                }
                const ULONGLONG source_base = ((ULONGLONG)regs[0x250 / 4] << 32) | regs[0x254 / 4];
                const ULONGLONG destination_base =
                    ((ULONGLONG)regs[0x220 / 4] << 32) | regs[0x224 / 4];
                const ULONG source_pitch = regs[0x244 / 4], destination_pitch = regs[0x214 / 4];
                const ULONG count = regs[0x8b8 / 4];
                CHECK(source_base + regs[0x8d4 / 4] ==
                    buffers[0].gpu_virtual_address + copy.source_offset + done);
                CHECK(destination_base + regs[0x8b0 / 4] ==
                    buffers[1].gpu_virtual_address + copy.destination_offset + done);
                CHECK(!(source_base & 127) && !(destination_base & 127) &&
                    !(source_pitch & 127) && !(destination_pitch & 127) &&
                    source_pitch <= 65408 && destination_pitch <= 65408);
                CHECK(source_base >= buffers[0].gpu_virtual_address &&
                    source_base + source_pitch <= buffers[0].gpu_virtual_address + BYTES &&
                    destination_base >= buffers[1].gpu_virtual_address &&
                    destination_base + destination_pitch <=
                        buffers[1].gpu_virtual_address + BYTES);
                done += count;
            }
            CHECK(done == copy.bytes);
            ++packets_checked;
        }
    /* The protocol limit is unchanged: one byte more is still refused. */
    copy.source_offset = copy.destination_offset = 0;
    copy.bytes = 65473;
    args.pDmaBuffer = p->dma;
    args.pDmaBufferPrivateData = &p->private;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    /* A DMA buffer that holds one rectangle cannot take a two-rectangle copy. */
    copy.bytes = 65472;
    args.DmaSize = RECT * sizeof(ULONG);
    check_render_failure(&args, STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);

    const osvgpu_twod_buffer source = {buffers[0].gpu_virtual_address, BYTES};
    const osvgpu_twod_buffer destination = {buffers[1].gpu_virtual_address, BYTES};
    size_t words = 0;
    copy.source_offset = 63;
    copy.destination_offset = 5;
    memset(p, 0, sizeof(*p));
    CHECK(osvgpu_encode_twod_bytes(&source, &destination, 63, 5, 65472, p->expected,
        RTL_NUMBER_OF(p->expected), &words) == OSVGPU_OK && words == 2 * RECT);
    p->bytes = (ULONG)(words * sizeof(ULONG));
    args.pDmaBuffer = p->dma;
    args.pDmaBufferPrivateData = &p->private;
    args.DmaSize = p->bytes;
    CHECK(osvgpu_wddm_render_clear(&context, &args) == STATUS_SUCCESS);
    CHECK(p->private.dma_bytes == p->bytes && !memcmp(p->dma, p->expected, p->bytes));
    memset(p->dma, 0x6b, sizeof(p->dma)); /* SubmitCommand uses the private copy. */
    DXGKARG_SUBMITCOMMAND submit = {
        .hContext = &context, .DmaBufferSize = p->bytes,
        .DmaBufferSubmissionEndOffset = p->bytes,
        .pDmaBufferPrivateData = &p->private, .DmaBufferPrivateDataSize = sizeof(p->private),
        .SubmissionFenceId = 58,
    };
    const UINT copy_end = FIELD_OFFSET(osvgpu_wddm_dma_private, buffer_copy_dma) + p->bytes;
    CHECK(copy_end <= sizeof(p->private));
    submit.DmaBufferPrivateDataSubmissionEndOffset = copy_end - 1;
    CHECK(osvgpu_wddm_submit_command(&adapter, &submit) == STATUS_INVALID_PARAMETER);
    submit.DmaBufferPrivateDataSubmissionEndOffset = sizeof(p->private);
    /* Neither one nor two rectangles. */
    p->private.dma_bytes = submit.DmaBufferSubmissionEndOffset = p->bytes - sizeof(ULONG);
    CHECK(osvgpu_wddm_submit_command(&adapter, &submit) == STATUS_INVALID_PARAMETER);
    p->private.dma_bytes = submit.DmaBufferSubmissionEndOffset = p->bytes;
    CHECK(!adapter.graphics_queue_count);
    CHECK(osvgpu_wddm_submit_command(&adapter, &submit) == STATUS_SUCCESS);
    CHECK(adapter.graphics_queue_count == 1);
    complete();
    CHECK(!adapter.graphics_queue_count && notified_fence == 58 && !faulted_fence);
    printf("Vulkan copy offline: %lu packets of an older ICD (65280..65472 bytes) accepted inside both allocations; 65473 refused; a %lu-byte two-rectangle DMA completed fence 58\n",
        packets_checked, p->bytes);
}

static void submit_and_park_compute(void *opaque)
{
    DXGKARG_SUBMITCOMMAND *submit = opaque;
    const osvgpu_wddm_dma_private *data = submit->pDmaBufferPrivateData;
    const ULONG prior_doorbells = doorbells;
    const ULONG prior_fence = notified_fence;
    CHECK(osvgpu_wddm_submit_command(&adapter, submit) == STATUS_SUCCESS);
    CHECK(doorbells == prior_doorbells + 1 && notified_fence == prior_fence);
    PUCHAR compute_push = adapter.shared_compute.push_page;
    PUCHAR compute_userd = adapter.shared_compute.userd_page;
    struct osvgpu_wddm_compute_control *control =
        (void *)(compute_push + OSVGPU_COMPUTE_CONTROL_OFFSET);
    uint8_t expected_code[sizeof(osvgpu_compute_store_fixture)];
    memcpy(expected_code, osvgpu_compute_store_fixture, sizeof(expected_code));
    expected_code[20] = 0x21;
    expected_code[21] = 0x43;
    expected_code[22] = 0x65;
    expected_code[23] = 0x87;
    expected_code[53] = 28;
    CHECK(!memcmp(compute_push, data->compute.push, data->compute.push_dwords * 4) &&
        !memcmp(control, &data->compute.control, sizeof(*control)) &&
        !memcmp(compute_push + OSVGPU_COMPUTE_PROGRAM_OFFSET, expected_code, sizeof(expected_code)));
    printf("COMPUTE_STATIC_STORE_IMMUTABLE=PASS value=0x87654321 offset=28\n");
    uint32_t entry[2];
    CHECK(osvgpu_encode_gpfifo_entry(adapter.shared_compute.push_gpu_va,
        data->compute.push_dwords, entry) == OSVGPU_OK &&
        !memcmp(adapter.shared_compute.gpfifo_page, entry, sizeof(entry)));
    CHECK(*(ULONG *)(compute_userd + OSVGPU_USERD_GPPUT_OFF) == (ULONG)adapter.graphics_submit_expected_gpget);
    *(ULONG *)(compute_userd + OSVGPU_USERD_GPGET_OFF) =
        (ULONG)adapter.graphics_submit_expected_gpget;
    osvgpu_wddm_graphics_completion_timer(timer, &adapter);
    CHECK(adapter.graphics_queue_count == 1 && notified_fence == prior_fence);
    control->completion = OSVGPU_COMPUTE_RELEASE_VALUE;
    *(ULONG *)(compute_userd + OSVGPU_USERD_GPGET_OFF) =
        ((ULONG)adapter.graphics_submit_expected_gpget + 1) % OSVGPU_CHANNEL_ENTRIES;
    osvgpu_wddm_graphics_completion_timer(timer, &adapter);
    CHECK(adapter.graphics_queue_count == 1 && notified_fence == prior_fence);
}

static void resource_handle_exhaustion(void)
{
    static osvgpu_wddm_resource_handles handles;
    for (ULONG suffix = OSVGPU_RUNTIME_RESOURCE_HANDLE_BASE + 1; suffix <= 0xffffu; ++suffix) {
        const ULONG actual = osvgpu_wddm_reserve_resource_handle(&handles);
        CHECK(actual == suffix);
        CHECK((0xc1d30000u | actual) != OSVGPU_COMPUTE_USERD_H_MEMORY &&
              (0xc1d30000u | actual) != OSVGPU_COMPUTE_GPFIFO_H_MEMORY &&
              (0xc1d30000u | actual) != OSVGPU_COMPUTE_PUSH_H_MEMORY &&
              (0xc1d90000u | actual) != OSVGPU_COMPUTE_GPFIFO_VIRT_H_MEMORY &&
              (0xc1d90000u | actual) != OSVGPU_COMPUTE_PUSH_VIRT_H_MEMORY);
    }
    for (ULONG retry = 0; retry < 3u; ++retry)
        CHECK(!osvgpu_wddm_reserve_resource_handle(&handles));
    osvgpu_wddm_release_resource_handle(&handles, 0x1234u);
    CHECK(osvgpu_wddm_reserve_resource_handle(&handles) == 0x1234u);
    CHECK(!osvgpu_wddm_reserve_resource_handle(&handles));
    /* A freed suffix waits behind every other free one. */
    osvgpu_wddm_release_resource_handle(&handles, 0x100u);
    osvgpu_wddm_release_resource_handle(&handles, 0x8000u);
    const ULONG first = osvgpu_wddm_reserve_resource_handle(&handles);
    osvgpu_wddm_release_resource_handle(&handles, first);
    CHECK(first == 0x100u || first == 0x8000u);
    CHECK(osvgpu_wddm_reserve_resource_handle(&handles) == (first == 0x100u ? 0x8000u : 0x100u));
}

/* No resource, of all that can be live at once, has a handle the channel
 * names (#339). */
static void channel_handles_outside_resources(const osvgpu_wddm_compute_channel *channel)
{
    static osvgpu_wddm_resource_handles handles;
    const ULONG named[] = {channel->userd_handle, channel->gpfifo_handle,
        channel->push_handle, channel->gpfifo_virtual_handle, channel->push_virtual_handle};
    ULONG suffix, issued = 0;
    memset((void *)&handles, 0, sizeof(handles));
    while ((suffix = osvgpu_wddm_reserve_resource_handle(&handles)) != 0) {
        for (unsigned i = 0; i < RTL_NUMBER_OF(named); ++i)
            CHECK((0xc1d30000u | suffix) != named[i] && (0xc1d90000u | suffix) != named[i]);
        ++issued;
    }
    CHECK(issued == OSVGPU_RUNTIME_RESOURCE_HANDLES);
    printf("channel gpfifo %08lx push %08lx: no handle among %lu resource suffixes\n",
        channel->gpfifo_handle, channel->push_handle, issued);
}

#if OSVGPU_INTERNAL_SCREEN_CAPTURE
#if OSVGPU_INTERNAL_CAPTURE_SETUP_PROBE
static void capture_setup_escape(void)
{
    static osvgpu_wddm_adapter probe;
    osvgpu_wddm_device device = {.magic = OSVGPU_WDDM_DEVICE_MAGIC, .adapter = &probe};
    osvgpu_escape_capture_setup packet = {
        .magic = OSVGPU_ESCAPE_MAGIC, .version = OSVGPU_ESCAPE_VERSION,
        .operation = OSVGPU_ESCAPE_CAPTURE_SETUP_PROBE, .abi = OSVGPU_CAPTURE_PROBE_ABI,
        .expected_start = 42, .instance = {'P','C','I','\\','X'},
    };
    DXGKARG_ESCAPE args = {
        .hDevice = (HANDLE)&device, .Flags = {.HardwareAccess = 1},
        .pPrivateDriverData = &packet, .PrivateDriverDataSize = sizeof(packet),
    };
    memcpy(probe.source_identity_instance, packet.instance, sizeof(packet.instance));
    probe.source_identity_chars = 5;
    probe.bar0 = probe.send_page = probe.recv_page = probe.message_page = compute_mock_message;
    probe.memory_stage = 3;
    probe.capture_started = probe.graphics_accepting_submissions = TRUE;
    probe.graphics_stage = 12;
    probe.source_identity_start = 42;
    compute_mock_page_count = compute_mock_calls = 0;
    compute_mock_fail_at = compute_mock_reject_at = compute_mock_bad_va_at = 0;
    compute_mock_enabled = capture_mock = capture_probe_mock = capture_escape_mock = TRUE;

    capture_mode = UserMode;
    CHECK(osvgpu_wddm_capture_setup_escape(&probe, &args) == STATUS_ACCESS_DENIED);
    capture_privileged = TRUE;
    capture_mode = KernelMode;
    CHECK(osvgpu_wddm_capture_setup_escape(&probe, &args) == STATUS_ACCESS_DENIED);
    capture_mode = UserMode;
    args.Flags.Value = 0;
    CHECK(osvgpu_wddm_capture_setup_escape(&probe, &args) == STATUS_INVALID_PARAMETER);
    args.Flags.Value = 1;
    --args.PrivateDriverDataSize;
    CHECK(osvgpu_wddm_capture_setup_escape(&probe, &args) == STATUS_INVALID_PARAMETER);
    ++args.PrivateDriverDataSize;
    ++packet.expected_pid;
    CHECK(osvgpu_wddm_capture_setup_escape(&probe, &args) == STATUS_INVALID_PARAMETER);
    --packet.expected_pid;
    device.adapter = NULL;
    CHECK(osvgpu_wddm_capture_setup_escape(&probe, &args) == STATUS_INVALID_PARAMETER);
    device.adapter = &probe;
    rundown_closed = TRUE;
    CHECK(osvgpu_wddm_capture_setup_escape(&probe, &args) == STATUS_DEVICE_NOT_READY);
    rundown_closed = FALSE;
    packet.instance[4] = 'Y';
    CHECK(osvgpu_wddm_capture_setup_escape(&probe, &args) == STATUS_INVALID_PARAMETER);
    packet.instance[4] = 'X';
    CHECK(!probe.capture_probe_attempted && !compute_mock_calls && !packet.completed && !capture_refs);
    ++packet.expected_start;
    CHECK(osvgpu_wddm_capture_setup_escape(&probe, &args) == STATUS_SUCCESS);
    CHECK(packet.completed && packet.final_status == (ULONG)STATUS_DEVICE_NOT_READY &&
        !packet.rpc_count && !probe.capture_probe_attempted && !compute_mock_calls);
    --packet.expected_start;
    compute_mock_reject_at = 12;
    CHECK(osvgpu_wddm_capture_setup_escape(&probe, &args) == STATUS_SUCCESS);
    CHECK(packet.completed && packet.final_status == (ULONG)STATUS_UNSUCCESSFUL &&
        !packet.setup_status && packet.setup_stage == 9 && packet.rpc_count == 12 &&
        packet.rpc[11].function == OSVGPU_FN_FREE && packet.rpc[11].header[4] == 0x1234 &&
        compute_mock_calls == 12 && !capture_refs && !critical_depth);
    CHECK(osvgpu_wddm_capture_setup_escape(&probe, &args) == STATUS_SUCCESS);
    CHECK(packet.final_status == (ULONG)STATUS_INVALID_DEVICE_STATE &&
        !packet.rpc_count && !packet.rpc[11].sampled && !packet.rpc[11].header[4] &&
        compute_mock_calls == 12);
    compute_mock_reject_at = 0;
    compute_mock_enabled = capture_mock = capture_probe_mock = capture_escape_mock = FALSE;
    printf("Capture setup escape: access, PID/device/start, fixed receipts, rundown and one-shot passed\n");
}
#endif

static void finish_capture_ref(void)
{
    CHECK(capture_refs == 1 && !drain_signaled && !mock_acquire_rundown());
    --capture_refs;
}

static void capture_channel_probe(void)
{
    static const ULONG stage_at_failure[] = {0, 1, 2, 2, 3, 4, 4, 5, 6, 7, 8, 9};
    static osvgpu_wddm_adapter probe;
    for (ULONG loss = 0; loss <= 1; ++loss) {
        for (ULONG failed = 0; failed <= RTL_NUMBER_OF(stage_at_failure); ++failed) {
            memset(&probe, 0, sizeof(probe));
            probe.message_page = compute_mock_message;
            probe.memory_stage = 3;
            probe.bar0 = probe.send_page = probe.recv_page = compute_mock_message;
            probe.capture_started = TRUE;
            probe.graphics_accepting_submissions = TRUE;
            probe.graphics_stage = 12;
            probe.source_identity_start = 42;
            compute_mock_calls = compute_mock_page_count = compute_mock_bad_va_at = 0;
            compute_mock_fail_at = loss ? failed : 0;
            compute_mock_reject_at = loss ? 0 : failed;
            compute_mock_enabled = capture_mock = capture_probe_mock = TRUE;
            osvgpu_capture_probe_result receipt = {0};
            const NTSTATUS result = osvgpu_wddm_probe_capture_channel(&probe, 42, &receipt);
            const osvgpu_wddm_compute_channel *state = &probe.capture_compute;
            const BOOLEAN incomplete_setup = failed && failed < 12;
            CHECK(result == (failed ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS));
            CHECK(receipt.setup_status == (incomplete_setup ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS));
            CHECK(receipt.setup_stage == (failed ? stage_at_failure[failed - 1] : 9));
            CHECK(probe.capture_probe_attempted && !mutex_depth &&
                compute_mock_calls == (incomplete_setup ? failed : 12));
            CHECK(probe.rpc_poisoned == !!(failed && (loss || failed == 4 || failed == 7)));
            CHECK(receipt.transport_poisoned == probe.rpc_poisoned);
            CHECK(!probe.shared_compute.stage && !probe.graphics_restore_compute);
            CHECK(state->stage == (failed ? receipt.setup_stage : 5));
            if (!incomplete_setup) {
                const UCHAR expected_byte = failed ? 0x5a : 0;
                CHECK(state->work_token == (failed ? 0x5a : 0));
                CHECK(state->gpfifo_gpu_va == 0x2200000000ull &&
                    state->push_gpu_va == 0x2200001000ull);
                for (ULONG offset = 0; offset < PAGE_SIZE; ++offset) {
                    CHECK(((const UCHAR *)state->userd_page)[offset] == expected_byte);
                    CHECK(((const UCHAR *)state->gpfifo_page)[offset] == expected_byte);
                    CHECK(((const UCHAR *)state->push_page)[offset] == expected_byte);
                }
            }
            const osvgpu_wddm_compute_channel before = *state;
            const ULONG calls = compute_mock_calls;
            const osvgpu_capture_probe_result preceding = receipt;
            CHECK(osvgpu_wddm_probe_capture_channel(&probe, 42, &receipt)
                == STATUS_INVALID_DEVICE_STATE);
            CHECK(compute_mock_calls == calls && !mutex_depth && !capture_refs && !critical_depth &&
                !probe.capture_result && !probe.capture_rpc_thread &&
                !memcmp(&before, state, sizeof(before)) &&
                !memcmp(&preceding, &receipt, sizeof(receipt)));
        }
    }
    /* Rejected admission neither emits RPCs nor burns the one-shot. */
    memset(&probe, 0, sizeof(probe));
    osvgpu_capture_probe_result receipt = {.rpc_count = 99};
    const ULONG calls = compute_mock_calls;
    CHECK(osvgpu_wddm_probe_capture_channel(NULL, 42, &receipt) == STATUS_INVALID_PARAMETER);
    locks = 1;
    CHECK(osvgpu_wddm_probe_capture_channel(&probe, 42, &receipt) == STATUS_INVALID_DEVICE_STATE);
    locks = 0;
    CHECK(osvgpu_wddm_probe_capture_channel(&probe, 42, &receipt) == STATUS_DEVICE_NOT_READY);
    probe.bar0 = probe.message_page = probe.send_page = probe.recv_page = compute_mock_message;
    probe.memory_stage = 3;
    probe.capture_started = probe.graphics_accepting_submissions = TRUE;
    probe.graphics_stage = 11;
    probe.source_identity_start = 42;
    CHECK(osvgpu_wddm_probe_capture_channel(&probe, 42, &receipt) == STATUS_DEVICE_NOT_READY);
    probe.graphics_stage = 13;
    CHECK(osvgpu_wddm_probe_capture_channel(&probe, 43, &receipt) == STATUS_DEVICE_NOT_READY);
    probe.rpc_poisoned = TRUE;
    CHECK(osvgpu_wddm_probe_capture_channel(&probe, 42, &receipt) == STATUS_DEVICE_NOT_READY);
    probe.rpc_poisoned = FALSE;
    probe.capture_compute.stage = 5;
    CHECK(osvgpu_wddm_probe_capture_channel(&probe, 42, &receipt) == STATUS_INVALID_DEVICE_STATE);
    probe.capture_compute.stage = 0;
    CHECK(compute_mock_calls == calls && !probe.capture_probe_attempted && receipt.rpc_count == 99);
    CHECK(mock_acquire_rundown());
    complete_capture_ref = finish_capture_ref;
    osvgpu_wddm_drain_capture_probe(&probe);
    osvgpu_wddm_drain_capture_probe(&probe);
    CHECK(drain_signaled && !capture_refs && !critical_depth);
    CHECK(osvgpu_wddm_probe_capture_channel(&probe, 42, &receipt) == STATUS_DEVICE_NOT_READY);
    CHECK(!critical_depth && compute_mock_calls == calls);
    compute_mock_fail_at = compute_mock_reject_at = 0;
    compute_mock_enabled = capture_mock = capture_probe_mock = FALSE;
    printf("Capture qualification: one-shot success/FREE, all setup refusals and losses, "
        "FREE refusal/loss and page custody passed\n");
}

/* Card #324: the screen capture channel's setup through the real encoders, then
 * the shared channel's on the same adapter; neither touches the other. The mock
 * takes the eleven calls of a compute channel setup with the capture handles. */
static void capture_channel_setup(void)
{
    static osvgpu_wddm_adapter both;
    memset(&both, 0, sizeof(both));
    both.message_page = compute_mock_message;
    both.memory_stage = 3;
    compute_mock_page_count = compute_mock_calls = 0;
    compute_mock_fail_at = compute_mock_reject_at = compute_mock_bad_va_at = 0;
    compute_mock_enabled = TRUE;
    capture_mock = TRUE;
    CHECK(osvgpu_wddm_setup_capture_channel(&both) == STATUS_SUCCESS &&
          compute_mock_calls == 11 && !both.rpc_poisoned);
    const osvgpu_wddm_compute_channel *c = &both.capture_compute;
    CHECK(c->stage == 9 && c->work_token == 0x5a && c->gpfifo_gpu_va == 0x2200000000ull &&
          c->push_gpu_va == 0x2200001000ull && c->userd_page && c->gpfifo_page &&
          c->push_page && c->userd_page != c->gpfifo_page && c->gpfifo_page != c->push_page);
    CHECK(!both.shared_compute.stage && !both.shared_compute.push_page &&
          !both.shared_compute.work_token);
    CHECK(osvgpu_wddm_setup_capture_channel(&both) == STATUS_SUCCESS &&
          compute_mock_calls == 11);
    const osvgpu_wddm_compute_channel before = both.capture_compute;
    capture_mock = FALSE;
    compute_mock_calls = 0;
    CHECK(osvgpu_wddm_setup_compute_channel(&both) == STATUS_SUCCESS &&
          compute_mock_calls == 11 && both.shared_compute.stage == 9);
    CHECK(!memcmp(&before, &both.capture_compute, sizeof(before)) &&
          both.shared_compute.push_page != both.capture_compute.push_page &&
          both.shared_compute.userd_page != both.capture_compute.userd_page);
    /* A failed last call poisons the transport and is not retried. */
    static osvgpu_wddm_adapter broken;
    memset(&broken, 0, sizeof(broken));
    broken.message_page = compute_mock_message;
    broken.memory_stage = 3;
    compute_mock_page_count = compute_mock_calls = 0;
    capture_mock = TRUE;
    compute_mock_fail_at = 11;
    CHECK(osvgpu_wddm_setup_capture_channel(&broken) == STATUS_UNSUCCESSFUL &&
          broken.capture_compute.stage == 8 && broken.rpc_poisoned);
    CHECK(osvgpu_wddm_setup_capture_channel(&broken) == STATUS_DEVICE_NOT_READY &&
          compute_mock_calls == 11);
    compute_mock_fail_at = 0;
    compute_mock_enabled = FALSE;
    capture_mock = FALSE;
    printf("Screen capture compute channel: set up with its own handles beside the "
           "shared channel; a failed setup is not retried\n");
}
#endif

static void compute_submission(void)
{
    resource_handle_exhaustion();
    adapter.message_page = compute_mock_message;
    adapter.memory_stage = 3;
    adapter.shared_compute.stage = 0;
    adapter.rpc_sequence = 0;
    compute_mock_page_count = compute_mock_calls = compute_mock_fail_at = 0;
    compute_mock_enabled = TRUE;
    static struct test_submission compute_packet;
    struct test_submission *submission = &compute_packet;
    MDL pages[2] = {{.ByteCount = 512}, {.ByteCount = 512}};
    struct osvgpu_wddm_compute_prepare packet = {
        .magic = OSVGPU_WDDM_COMMAND_MAGIC,
        .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = sizeof(packet),
        .operation = OSVGPU_WDDM_COMMAND_COMPUTE_PREPARE,
        .code_bytes = sizeof(osvgpu_compute_store_fixture),
        .gprs = OSVGPU_COMPUTE_STORE_GPRS,
        .storage_offset = 12,
        .storage_min_bytes = 16,
        .first_element = 1,
        .element_count = 4,
        .format = OSVGPU_COMPUTE_DXGI_FORMAT_R32_UINT,
        .group_count = {1, 1, 1},
    };
    osvgpu_wddm_allocation allocations[2] = {
        {.magic = OSVGPU_WDDM_ALLOCATION_MAGIC, .backing_mdl = &pages[0],
         .gpu_virtual_address = 0x3400000000ull,
         .desc = {.width = 512, .height = 1, .pitch = 512,
             .flags = OSVGPU_UMD_RESOURCE_BUFFER, .allocation_bytes = 512}},
        {.magic = OSVGPU_WDDM_ALLOCATION_MAGIC, .backing_mdl = &pages[1],
         .gpu_virtual_address = 0x3500000000ull,
         .desc = {.width = 512, .height = 1, .pitch = 512,
             .flags = OSVGPU_UMD_RESOURCE_BUFFER, .allocation_bytes = 512}},
    };
    DXGK_ALLOCATIONLIST references[2] = {
        {.hDeviceSpecificAllocation = &allocations[0]},
        {.hDeviceSpecificAllocation = &allocations[1], .WriteOperation = 1},
    };
    DXGKARG_RENDER args = {
        .pCommand = &packet, .CommandLength = sizeof(packet),
        .pDmaBuffer = submission->dma, .DmaSize = sizeof(submission->dma),
        .pDmaBufferPrivateData = &submission->private,
        .DmaBufferPrivateDataSize = sizeof(submission->private),
        .pAllocationList = references, .AllocationListSize = 2,
        .pPatchLocationListOut = sites, .PatchLocationListOutSize = RTL_NUMBER_OF(sites),
    };
    CHECK(osvgpu_validate_wddm_compute_prepare(&packet, sizeof(packet)) == OSVGPU_OK);
    if (!OSVGPU_INTERNAL_SPIRV_COMPUTE) {
        uint8_t uploaded_code[512] = {0};
        memcpy(uploaded_code, osvgpu_compute_store_fixture, sizeof(osvgpu_compute_store_fixture));
        allocations[0].backing_system_address = uploaded_code;
        packet.group_count[2] = OSVGPU_COMPUTE_GROUP_COUNT_LIMIT + 1u;
        check_render_failure(&args, STATUS_INVALID_PARAMETER);
        CHECK(!compute_mock_calls && !adapter.shared_compute.stage);
        packet.group_count[2] = 1;
        uploaded_code[0] ^= 1; /* Legacy preparation does not inspect code bytes. */
        check_render_failure(&args, STATUS_NOT_SUPPORTED);
        CHECK(compute_mock_calls == 11 && adapter.shared_compute.stage == 9);
        channel_handles_outside_resources(&adapter.shared_compute);
        packet.storage_offset = 0;
        packet.storage_min_bytes = 4;
        check_render_failure(&args, STATUS_NOT_SUPPORTED);
        CHECK(compute_mock_calls == 11);
        packet.storage_offset = OSVGPU_COMPUTE_STORE_OFFSET;
        packet.storage_min_bytes = OSVGPU_COMPUTE_STORE_OFFSET + 4;
        osvgpu_wddm_dma_private data = {
            .magic = OSVGPU_WDDM_DMA_PRIVATE_MAGIC, .size = sizeof(data),
            .reserved = OSVGPU_WDDM_COMPUTE_KIND, .dma_bytes = sizeof(data.compute),
        };
        const ULONGLONG push_va = 0x2200001000ull;
        CHECK(osvgpu_wddm_build_compute_launch(&packet,
            (struct osvgpu_wddm_compute_range){
                push_va + OSVGPU_COMPUTE_PROGRAM_OFFSET, packet.code_bytes},
            (struct osvgpu_wddm_compute_range){
                allocations[1].gpu_virtual_address, allocations[1].desc.allocation_bytes},
            (struct osvgpu_wddm_compute_range){
                push_va + OSVGPU_COMPUTE_CONTROL_OFFSET, sizeof(data.compute.control)},
            OSVGPU_COMPUTE_RELEASE_VALUE, &data.compute) == OSVGPU_OK);
        DXGKARG_SUBMITCOMMAND disabled = {
            .hContext = &context, .DmaBufferSize = data.dma_bytes,
            .DmaBufferSubmissionEndOffset = data.dma_bytes,
            .pDmaBufferPrivateData = &data, .DmaBufferPrivateDataSize = sizeof(data),
            .DmaBufferPrivateDataSubmissionEndOffset = sizeof(data),
            .SubmissionFenceId = 59,
        };
        const UINT prior_doorbells = doorbells;
        CHECK(!adapter.graphics_queue_count);
        // A busy head isolates admission from compute-channel readiness.
        adapter.graphics_queue_count = 1;
        const LONG64 prior_accepted = adapter.graphics_last_accepted_packet;
        CHECK(osvgpu_wddm_submit_command(&adapter, &disabled) == STATUS_INVALID_PARAMETER);
        CHECK(adapter.graphics_queue_count == 1 &&
            adapter.graphics_last_accepted_packet == prior_accepted &&
            doorbells == prior_doorbells && compute_mock_calls == 11 && adapter.shared_compute.stage == 9);
        adapter.graphics_queue_count = 0;
        printf("Compute DMA decoder: disabled kind rejected behind a busy head\n");
        compute_mock_enabled = FALSE;
        return;
    }
    packet.gprs = 16;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    CHECK(!compute_mock_calls);
    packet.gprs = OSVGPU_COMPUTE_STORE_GPRS;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    uint8_t uploaded_code[512] = {0};
    memcpy(uploaded_code, osvgpu_compute_store_fixture, sizeof(osvgpu_compute_store_fixture));
    allocations[0].backing_system_address = uploaded_code;
    uploaded_code[0] ^= 1;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    CHECK(!compute_mock_calls);
    uploaded_code[0] ^= 1;
    DXGKARG_RENDER render = args;
    CHECK(osvgpu_wddm_render_clear(&context, &render) == STATUS_SUCCESS);
    CHECK(adapter.shared_compute.stage == 9 && adapter.shared_compute.work_token == 0x5a &&
          adapter.shared_compute.gpfifo_gpu_va == 0x2200000000ull &&
          adapter.shared_compute.push_gpu_va == 0x2200001000ull &&
          adapter.shared_compute.userd_page && adapter.shared_compute.gpfifo_page &&
          adapter.shared_compute.push_page && adapter.shared_compute.userd_page != adapter.shared_compute.gpfifo_page &&
          adapter.shared_compute.gpfifo_page != adapter.shared_compute.push_page &&
          compute_mock_calls == 11);
    CHECK(osvgpu_wddm_setup_compute_channel(&adapter) == STATUS_SUCCESS &&
          compute_mock_calls == 11);
    channel_handles_outside_resources(&adapter.shared_compute);
    packet.group_count[2] = OSVGPU_COMPUTE_GROUP_COUNT_LIMIT + 1u;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    packet.group_count[2] = 1;
    packet.storage_min_bytes = 8;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    packet.storage_min_bytes = 16;
    references[1].WriteOperation = 0;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    references[1].WriteOperation = 1;
    allocations[1].gpu_virtual_address = allocations[0].gpu_virtual_address;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    allocations[1].gpu_virtual_address = 0x3500000000ull;
    uploaded_code[20] = 0x21;
    uploaded_code[21] = 0x43;
    uploaded_code[22] = 0x65;
    uploaded_code[23] = 0x87;
    uploaded_code[53] = 28;
    check_render_failure(&args, STATUS_INVALID_PARAMETER); /* mismatched displacement */
    packet.storage_offset = 28;
    packet.storage_min_bytes = 32;
    packet.element_count = 8;
    for (unsigned i = 0; i < sizeof(osvgpu_compute_store_fixture); ++i) {
        if (i >= 20 && i < 24)
            continue;
        uploaded_code[i] ^= 1;
        check_render_failure(&args, STATUS_INVALID_PARAMETER);
        uploaded_code[i] ^= 1;
    }
    packet.group_count[0] = 2;
    packet.group_count[1] = 3;
    packet.group_count[2] = 4;
    render = args;
    CHECK(osvgpu_wddm_render_clear(&context, &render) == STATUS_SUCCESS);
    memset(uploaded_code, 0xff, sizeof(uploaded_code));
    const osvgpu_wddm_dma_private *data = &submission->private;
    CHECK(data->compute.store_value == 0x87654321u && data->compute.storage_offset == 28);
    CHECK(render.pDmaBufferPrivateData == (const void *)(data + 1));
    CHECK(((data->compute.control.qmd[20] >> 8) & 0x1ffu) == 24u);
    CHECK(data->compute.control.qmd[12] == 2 &&
          (data->compute.control.qmd[13] & 0xffffu) == 3 &&
          (data->compute.control.qmd[14] & 0xffffu) == 4);
    const ULONG bytes = data->dma_bytes;
    CHECK(render.pDmaBuffer == (PUCHAR)submission->dma + bytes);
    memset(submission->dma, 0x6b, sizeof(submission->dma));
    DXGKARG_SUBMITCOMMAND submit = {
        .hContext = &context, .DmaBufferSize = bytes, .DmaBufferSubmissionEndOffset = bytes,
        .pDmaBufferPrivateData = &submission->private, .DmaBufferPrivateDataSize = sizeof(*data),
        .DmaBufferPrivateDataSubmissionEndOffset = sizeof(*data), .SubmissionFenceId = 59,
    };
    const UINT prior_doorbells = doorbells;
    const UINT prior_reports = notifications;
    submit_and_park_compute(&submit);
    CHECK(doorbells == prior_doorbells + 1 && adapter.graphics_queue_count == 1);
    PUCHAR compute_userd = adapter.shared_compute.userd_page;
    struct osvgpu_wddm_compute_control *control =
        (void *)((PUCHAR)adapter.shared_compute.push_page + OSVGPU_COMPUTE_CONTROL_OFFSET);
    DXGKARG_QUERYCURRENTFENCE query = {0};
    *(ULONG *)(compute_userd + OSVGPU_USERD_GPGET_OFF) =
        (ULONG)adapter.graphics_submit_expected_gpget;
    CHECK(osvgpu_wddm_query_fence(&adapter, &query) == STATUS_SUCCESS &&
          query.CurrentFence == 59);
    osvgpu_wddm_graphics_completion_timer(timer, &adapter);
    CHECK(!adapter.graphics_queue_count && !adapter.graphics_submit_active &&
          notified_fence == 59 && notifications == prior_reports + 1);
    CHECK(osvgpu_wddm_query_fence(&adapter, &query) == STATUS_SUCCESS &&
          query.CurrentFence == 59 && notifications == prior_reports + 1);
    CHECK(control->completion == OSVGPU_COMPUTE_RELEASE_VALUE);
    printf("COMPUTE_SCHEDULED_RETIREMENT=PASS\n");

    submit.SubmissionFenceId = 60;
    CHECK(osvgpu_wddm_submit_command(&adapter, &submit) == STATUS_SUCCESS);
    const UINT arms = rearms;
    const UINT timeout_count = timeouts;
    now += OSVGPU_HEAD_TIMEOUT_100NS;
    osvgpu_wddm_graphics_completion_timer(timer, &adapter);
    CHECK(timeouts == timeout_count + 1 && rearms == arms &&
          !adapter.graphics_accepting_submissions && adapter.graphics_submit_active);
    DXGKARG_QUERYENGINESTATUS engine = {0};
    CHECK(osvgpu_wddm_query_engine_status(&adapter, &engine) == STATUS_SUCCESS &&
          !engine.EngineStatus.Responsive);
    DXGKARG_RESETENGINE reset = {0};
    CHECK(osvgpu_wddm_reset_engine(&adapter, &reset) == STATUS_SUCCESS &&
          reset.LastAbortedFenceId == 60 && adapter.shared_compute.stage == 9 &&
          compute_mock_calls == 16 && adapter.graphics_accepting_submissions &&
          !adapter.graphics_queue_count && !adapter.graphics_submit_active &&
          notifications == prior_reports + 1);
    printf("COMPUTE_SHARED_TDR=PASS\n");

    memcpy(uploaded_code, osvgpu_compute_grid_fixture, sizeof(osvgpu_compute_grid_fixture));
    packet.code_bytes = sizeof(osvgpu_compute_grid_fixture);
    packet.gprs = OSVGPU_COMPUTE_GRID_GPRS;
    packet.storage_offset = 0;
    packet.storage_min_bytes = 440;
    packet.element_count = 110;
    packet.group_count[0] = 3;
    packet.group_count[1] = 2;
    packet.group_count[2] = 4;
    render = args;
    CHECK(osvgpu_wddm_render_clear(&context, &render) == STATUS_SUCCESS);
    const uint32_t *qmd = data->compute.control.qmd;
    CHECK(data->compute.grid_image && qmd[12] == 3 && (qmd[13] & 0xffffu) == 2 &&
          (qmd[14] & 0xffffu) == 4 && (qmd[18] >> 16) == 2);
    packet.element_count--;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    packet.element_count++;
    packet.storage_min_bytes -= 4;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    packet.storage_min_bytes += 4;
    packet.group_count[2] = UINT32_MAX;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    packet.group_count[2] = 4;
    packet.first_element = 19;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    packet.first_element = 1;
    uploaded_code[sizeof(osvgpu_compute_grid_fixture) - 1] ^= 1;
    check_render_failure(&args, STATUS_INVALID_PARAMETER);
    printf("Compute grid Render: geometry, range, GPR budget and immutable image checks passed\n");

    const struct osvgpu_wddm_compute_tile tile = {
        .physical = {
            .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
            .size = sizeof(tile), .operation = OSVGPU_WDDM_COMMAND_COMPUTE_TILE,
            .code_bytes = sizeof(osvgpu_compute_tiled_grid_image),
            .gprs = OSVGPU_COMPUTE_TILED_GPRS, .storage_min_bytes = 384,
            .first_element = 1, .element_count = 96, .format = OSVGPU_COMPUTE_DXGI_FORMAT_R32_UINT,
            .group_count = {4, 3, 2},
        },
        .logical_count = {8, 4, 3}, .base = {4, 1, 1},
    };
    struct osvgpu_wddm_compute_tile candidate = tile;
    memcpy(uploaded_code, osvgpu_compute_tiled_grid_image, sizeof(osvgpu_compute_tiled_grid_image));
    DXGKARG_RENDER tiled_args = args;
    tiled_args.pCommand = &candidate;
    tiled_args.CommandLength = sizeof(candidate);
    render = tiled_args;
    CHECK(osvgpu_wddm_render_clear(&context, &render) == STATUS_SUCCESS);
    const uint8_t tiled_count[] = {8, 0, 0, 0, 4, 0, 0, 0, 3, 0, 0, 0};
    const uint8_t tiled_origin[] = {4, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    CHECK(data->compute.tiled_image && !data->compute.grid_image && qmd[12] == 4 &&
          (qmd[5] >> 29) == 7 &&
          (qmd[13] & 0xffffu) == 3 && (qmd[14] & 0xffffu) == 2 &&
          (qmd[18] >> 16) == 1 &&
          !memcmp(data->compute.control.cb0 + 128, tiled_count, sizeof(tiled_count)) &&
          !memcmp(data->compute.control.cb0 + 144, tiled_origin, sizeof(tiled_origin)));
    candidate.base[0]++;
    check_render_failure(&tiled_args, STATUS_INVALID_PARAMETER);
    candidate = tile;
    candidate.physical.storage_min_bytes -= 4;
    check_render_failure(&tiled_args, STATUS_INVALID_PARAMETER);
    candidate = tile;
    uploaded_code[16] ^= 1;
    check_render_failure(&tiled_args, STATUS_INVALID_PARAMETER);
    uploaded_code[16] ^= 1;
    render = tiled_args;
    CHECK(osvgpu_wddm_render_clear(&context, &render) == STATUS_SUCCESS);
    memset(uploaded_code, 0xff, sizeof(uploaded_code));
    submit.SubmissionFenceId = 61;
    const UINT tile_doorbell = doorbells;
    CHECK(osvgpu_wddm_submit_command(&adapter, &submit) == STATUS_SUCCESS);
    CHECK(doorbells == tile_doorbell + 1 && adapter.graphics_queue_count == 1);
    CHECK(!memcmp((PUCHAR)adapter.shared_compute.push_page + OSVGPU_COMPUTE_PROGRAM_OFFSET,
        osvgpu_compute_tiled_grid_image, sizeof(osvgpu_compute_tiled_grid_image)));
    const UINT tile_timeouts = timeouts;
    now += OSVGPU_HEAD_TIMEOUT_100NS;
    osvgpu_wddm_graphics_completion_timer(timer, &adapter);
    CHECK(timeouts == tile_timeouts + 1 && !adapter.graphics_accepting_submissions);
    reset = (DXGKARG_RESETENGINE){0};
    CHECK(osvgpu_wddm_reset_engine(&adapter, &reset) == STATUS_SUCCESS &&
          reset.LastAbortedFenceId == 61 && !adapter.graphics_queue_count &&
          !adapter.graphics_submit_active);
    printf("Tiled compute Render and Submit: geometry, immutable image, deadline and reset passed\n");

    packet.code_bytes = 15;
    CHECK(osvgpu_validate_wddm_compute_prepare(&packet, sizeof(packet)) == OSVGPU_ERR_RANGE);
    static osvgpu_wddm_adapter failed;
    failed.message_page = compute_mock_message;
    failed.memory_stage = 3;
    compute_mock_page_count = compute_mock_calls = 0;
    compute_mock_fail_at = 11;
    CHECK(osvgpu_wddm_setup_compute_channel(&failed) == STATUS_UNSUCCESSFUL &&
          failed.shared_compute.stage == 8 && failed.rpc_poisoned &&
          compute_mock_calls == 11);
    CHECK(osvgpu_wddm_setup_compute_channel(&failed) == STATUS_DEVICE_NOT_READY &&
          compute_mock_calls == 11);
    /* Both mappings: allocation succeeds, then invalid VA or map rejection.
     * A second prepare must not emit any RPC or allocate the handle again. */
    for (ULONG which = 0; which < 2; ++which) {
        for (ULONG bad_va = 0; bad_va < 2; ++bad_va) {
            static osvgpu_wddm_adapter partial;
            memset(&partial, 0, sizeof(partial));
            partial.message_page = compute_mock_message;
            partial.memory_stage = 3;
            compute_mock_page_count = compute_mock_calls = 0;
            compute_mock_fail_at = 0;
            compute_mock_reject_at = bad_va ? 0 : (which ? 7 : 4);
            compute_mock_bad_va_at = bad_va ? (which ? 6 : 3) : 0;
            NTSTATUS expected = bad_va ? STATUS_DEVICE_PROTOCOL_ERROR : STATUS_UNSUCCESSFUL;
            CHECK(osvgpu_wddm_setup_compute_channel(&partial) == expected &&
                  partial.rpc_poisoned && compute_mock_calls == (which ? (bad_va ? 6 : 7) : (bad_va ? 3 : 4)));
            ULONG calls = compute_mock_calls;
            CHECK(osvgpu_wddm_setup_compute_channel(&partial) == STATUS_DEVICE_NOT_READY &&
                  compute_mock_calls == calls);
        }
    }
    compute_mock_reject_at = compute_mock_bad_va_at = 0;
    compute_mock_enabled = FALSE;
    printf("Compute KMD scheduler: Render, copied launch image, compute GPFIFO publication, release plus GPGET, and ordered retirement passed; setup RPC failure and packet validation checked\n");
}

static void resolve_scheduler(void)
{
    struct osvgpu_wddm_rgba8_4x_resolve command = {
        OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION, sizeof(command),
        OSVGPU_WDDM_COMMAND_RGBA8_4X_RESOLVE, 9, 5, 7, 5, {1, 2, 3, 1, 4, 2},
    };
    DXGKARG_RENDER render = {.pCommand = &command, .CommandLength = sizeof(command)};
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
    static MDL mdl[2] = {{.ByteCount = 4096}, {.ByteCount = 4096}};
    DXGK_ALLOCATIONLIST refs[2] = {
        {.hDeviceSpecificAllocation = &resolve_images[0]},
        {.hDeviceSpecificAllocation = &resolve_images[1], .WriteOperation = 1},
    };
    const struct osvgpu_draw_allocation views[2] = {
        {0x100000, 4096, OSVGPU_UMD_RESOURCE_RGBA8_4X, 9, 5, 128, 28},
        {0x200000, 4096, 0, 7, 5, 128, 28},
    };
    resolve_backing = (osvgpu_wddm_allocation){
        .backing_system_address = &resolve_storage, .gpu_virtual_address = 0x2000000,
        .desc.allocation_bytes = sizeof(resolve_storage),
    };
    adapter.resolve_backing = &resolve_backing;
    adapter.resolve_backing_status = STATUS_SUCCESS;
    InitializeListHead(&adapter.allocations);
    for (UINT i = 0; i < 2; ++i) {
        resolve_images[i] = (osvgpu_wddm_allocation){
            .magic = OSVGPU_WDDM_ALLOCATION_MAGIC, .backing_mdl = &mdl[i],
            .memory_registered = TRUE, .virtual_reserved = TRUE, .memory_handle = 20 + i,
            .gpu_virtual_address = views[i].gpu_va,
            .desc = {.allocation_bytes = 4096, .flags = views[i].flags, .format = 28,
                .width = views[i].width, .height = views[i].height, .pitch = views[i].pitch},
        };
        InsertTailList(&adapter.allocations, &resolve_images[i].adapter_link);
    }
    render.pAllocationList = refs;
    render.AllocationListSize = 2;
    memset(&resolve_storage, 0xa5, sizeof(resolve_storage));
    DXGKARG_SUBMITCOMMAND submit[2];
    for (UINT i = 0; i < 2; ++i) {
        struct test_submission *packet = &resolve_packets[i];
        render.pDmaBuffer = packet->dma;
        render.DmaSize = sizeof(packet->dma);
        render.pDmaBufferPrivateData = &packet->private;
        render.DmaBufferPrivateDataSize = sizeof(packet->private);
        if (i == 0) {
            refs[0].WriteOperation = 1;
            CHECK(osvgpu_wddm_render_clear(&context, &render) == STATUS_INVALID_PARAMETER);
            refs[0].WriteOperation = 0;
            --mdl[1].ByteCount;
            CHECK(osvgpu_wddm_render_clear(&context, &render) == STATUS_INVALID_PARAMETER);
            ++mdl[1].ByteCount;
            render.DmaSize = 4;
            CHECK(osvgpu_wddm_render_clear(&context, &render) == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);
            render.DmaSize = sizeof(packet->dma);
        }
        command.region.src_x = i + 1;
        size_t words;
        CHECK(!osvgpu_encode_c997_rgba8_4x_resolve(&command, sizeof(command), views,
            2, 2, resolve_backing.gpu_virtual_address, &expected_resolve[i],
            packet->expected, RTL_NUMBER_OF(packet->expected), &words));
        packet->bytes = (ULONG)(words * sizeof(ULONG));
        CHECK(osvgpu_wddm_render_clear(&context, &render) == STATUS_SUCCESS);
        CHECK(render.pDmaBuffer == (PUCHAR)packet->dma + packet->bytes);
        CHECK(render.pDmaBufferPrivateData == &packet->private + 1);
        CHECK(!memcmp(packet->dma, packet->expected, packet->bytes));
        memset(packet->dma, 0, packet->bytes);
        submit[i] = (DXGKARG_SUBMITCOMMAND){
            .hContext = &context, .DmaBufferSize = packet->bytes,
            .DmaBufferSubmissionEndOffset = packet->bytes,
            .pDmaBufferPrivateData = &packet->private, .DmaBufferPrivateDataSize = sizeof(packet->private),
            .DmaBufferPrivateDataSubmissionEndOffset = sizeof(packet->private), .SubmissionFenceId = 63 + i,
        };
    }
    CHECK(resolve_storage.vs[0] == 0xa5 && !resolve_images[0].resolve_pins);
    --submit[0].DmaBufferPrivateDataSubmissionEndOffset;
    CHECK(!NT_SUCCESS(osvgpu_wddm_submit_command(&adapter, &submit[0])));
    ++submit[0].DmaBufferPrivateDataSubmissionEndOffset;
    ++resolve_images[0].memory_handle;
    CHECK(!NT_SUCCESS(osvgpu_wddm_submit_command(&adapter, &submit[0])));
    --resolve_images[0].memory_handle;
    resolve_images[1].resolve_destroying = TRUE;
    CHECK(!NT_SUCCESS(osvgpu_wddm_submit_command(&adapter, &submit[0])));
    resolve_images[1].resolve_destroying = FALSE;
    CHECK(!resolve_images[0].resolve_pins && !resolve_images[1].resolve_pins);

    resolve_backing.backing_system_address = NULL;
    CHECK(osvgpu_wddm_submit_command(&adapter, &submit[0]) == STATUS_DEVICE_NOT_READY);
    CHECK(!resolve_images[0].resolve_pins && !resolve_images[1].resolve_pins &&
        !adapter.graphics_queue_count && !resolve_doorbells);
    resolve_backing.backing_system_address = &resolve_storage;

    CHECK(osvgpu_wddm_submit_command(&adapter, &submit[0]) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_submit_command(&adapter, &submit[1]) == STATUS_SUCCESS);
    CHECK(resolve_doorbells == 1 && resolve_images[0].resolve_pins == 2 &&
        resolve_images[1].resolve_pins == 2);
    memset(submit[1].pDmaBufferPrivateData, 0, submit[1].DmaBufferPrivateDataSize);
    *sema = OSVGPU_HOST_SEMA_C;
    osvgpu_wddm_graphics_completion_timer(timer, &adapter);
    CHECK(resolve_doorbells == 1 && resolve_images[0].resolve_pins == 2 &&
        !memcmp(&resolve_storage, &expected_resolve[0], sizeof(resolve_storage)));
    complete();
    CHECK(resolve_doorbells == 2 && resolve_images[0].resolve_pins == 1 &&
        resolve_images[1].resolve_pins == 1 && notified_fence == 63);

    now = adapter.graphics_queue[adapter.graphics_queue_head].deadline;
    osvgpu_wddm_graphics_completion_timer(timer, &adapter);
    osvgpu_wddm_graphics_completion_timer(timer, &adapter);
    CHECK(adapter.graphics_completion_state == OSVGPU_COMPLETION_TERMINAL);
    CHECK(osvgpu_wddm_submit_command(&adapter, &submit[0]) == STATUS_DEVICE_NOT_READY);
    scheduler_matrix = TRUE;
    fail_host_free = TRUE;
    CHECK(osvgpu_wddm_reset_from_timeout(&adapter) == STATUS_UNSUCCESSFUL);
    CHECK(resolve_images[0].resolve_pins == 1 && resolve_images[1].resolve_pins == 1 &&
        !memcmp(&resolve_storage, &expected_resolve[1], sizeof(resolve_storage)));
    fail_host_free = FALSE;
    CHECK(osvgpu_wddm_reset_from_timeout(&adapter) == STATUS_SUCCESS);
    CHECK(!resolve_images[0].resolve_pins && !resolve_images[1].resolve_pins &&
        !adapter.graphics_queue_count);
    CHECK(osvgpu_wddm_restart_from_timeout(&adapter) == STATUS_SUCCESS);
    submit[0].SubmissionFenceId = 65;
    CHECK(osvgpu_wddm_submit_command(&adapter, &submit[0]) == STATUS_SUCCESS);
    submit[0].SubmissionFenceId = 66;
    CHECK(osvgpu_wddm_submit_command(&adapter, &submit[0]) == STATUS_SUCCESS);
    osvgpu_wddm_stop_graphics_completion(&adapter);
    CHECK(adapter.graphics_restart_blocked && !adapter.graphics_queue_count &&
        resolve_images[0].resolve_pins == 1 && resolve_images[1].resolve_pins == 1 &&
        !memcmp(&resolve_storage, &expected_resolve[0], sizeof(resolve_storage)));
    puts("WDDM resolve admission, ordered staging, retirement, failed reset and Stop quarantine PASS");
#else
    CHECK(!NT_SUCCESS(osvgpu_wddm_render_clear(&context, &render)));
    puts("WDDM resolve admission gate PASS");
#endif
}

static void d16_submission(BOOLEAN readback)
{
    static ULONG ce_push[PAGE_SIZE / sizeof(ULONG)], ce_userd[PAGE_SIZE / sizeof(ULONG)];
    static ULONG ce_fifo[OSVGPU_CHANNEL_ENTRIES * 2];
    struct test_submission *p = &packets[0];
    struct { MDL mdl; PFN_NUMBER pfns[2]; } source_mdl = {
        {.ByteCount = 2 * PAGE_SIZE}, {50, 51}
    }, image_mdl = {{.ByteCount = 2 * PAGE_SIZE}, {60, 51}};
    osvgpu_wddm_allocation buffer = {
        .magic = OSVGPU_WDDM_ALLOCATION_MAGIC, .backing_mdl = &source_mdl.mdl,
        .backing_system_address = &source_mdl, .page_count = 2,
        .memory_registered = TRUE, .virtual_reserved = TRUE,
        .gpu_virtual_address = 0x3400000000ull,
        .desc = {.width = 512, .height = 1, .pitch = 2 * PAGE_SIZE,
            .flags = OSVGPU_UMD_RESOURCE_BUFFER, .allocation_bytes = 2 * PAGE_SIZE},
    }, image = {
        .magic = OSVGPU_WDDM_ALLOCATION_MAGIC, .backing_mdl = &image_mdl.mdl,
        .page_count = 2, .memory_registered = TRUE, .virtual_reserved = TRUE,
        .gpu_virtual_address = 0x3500000000ull,
        .desc = {.width = 32, .height = 8, .pitch = 64,
            .flags = OSVGPU_UMD_RESOURCE_DEPTH, .format = OSVGPU_DXGI_FORMAT_D16_UNORM,
            .allocation_bytes = 2 * PAGE_SIZE},
    };
    osvgpu_wddm_allocation *read = readback ? &image : &buffer;
    osvgpu_wddm_allocation *write = readback ? &buffer : &image;
    DXGK_ALLOCATIONLIST refs[2] = {{.hDeviceSpecificAllocation = read},
        {.hDeviceSpecificAllocation = write, .WriteOperation = 1}};
    osvgpu_wddm_d16_upload command = {
        .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = sizeof(command), .operation = readback ? OSVGPU_WDDM_COMMAND_READBACK_D16 : OSVGPU_WDDM_COMMAND_UPLOAD_D16,
        .buffer_offset_bytes = 4, .buffer_row_pitch_bytes = 64,
        .image_x = 4, .image_y = 1, .width = 5, .height = 2,
    };
    DXGKARG_RENDER render = {
        .pCommand = &command, .CommandLength = sizeof(command),
        .pDmaBuffer = p->dma, .DmaSize = sizeof(p->dma),
        .pDmaBufferPrivateData = &p->private, .DmaBufferPrivateDataSize = sizeof(p->private),
        .pAllocationList = refs, .AllocationListSize = 2,
        .pPatchLocationListOut = sites, .PatchLocationListOutSize = RTL_NUMBER_OF(sites),
    };
    if (!(readback ? OSVGPU_INTERNAL_D16_READBACK : OSVGPU_INTERNAL_D16_UPLOAD)) {
        check_render_failure(&render, STATUS_INVALID_PARAMETER);
        printf("D16_%s_DISABLED=PASS\n", readback ? "READBACK" : "WDDM");
        return;
    }
    CHECK(MmGetMdlPfnArray(&source_mdl.mdl) == source_mdl.pfns);
    refs[1].WriteOperation = 0;
    check_render_failure(&render, STATUS_INVALID_PARAMETER);
    refs[1].WriteOperation = 1;
    render.AllocationListSize = 1;
    check_render_failure(&render, STATUS_INVALID_PARAMETER);
    render.AllocationListSize = 2;
    /* Aliased padding with disjoint GPU addresses and disjoint CPU backing. */
    buffer.desc.user_address = 0x10000;
    image.desc.user_address = 0x20000;
    check_render_failure(&render, STATUS_INVALID_PARAMETER);
    image_mdl.pfns[1] = 61;
    command.buffer_offset_bytes = 480;
    check_render_failure(&render, STATUS_INVALID_PARAMETER);
    command.buffer_offset_bytes = 4;
    refs[0].hDeviceSpecificAllocation = write;
    refs[1].hDeviceSpecificAllocation = read;
    check_render_failure(&render, STATUS_INVALID_PARAMETER);
    refs[0].hDeviceSpecificAllocation = read;
    refs[1].hDeviceSpecificAllocation = write;
    buffer.desc.width = 77;
    check_render_failure(&render, STATUS_INVALID_PARAMETER);
    buffer.desc.width = 78;
    CHECK(osvgpu_wddm_render_clear(&context, &render) == STATUS_SUCCESS);
    CHECK(render.pPatchLocationListOut == sites + 2 && sites[0].AllocationIndex == 0 &&
        sites[1].AllocationIndex == 1);
    const UINT bytes = p->private.dma_bytes;
    CHECK(render.pDmaBuffer == (PUCHAR)p->dma + bytes &&
        render.pDmaBufferPrivateData == &p->private + 1);
    DXGKARG_PATCH patch = {
        .pDmaBuffer = p->dma, .DmaBufferSize = bytes, .DmaBufferSubmissionEndOffset = bytes,
        .pDmaBufferPrivateData = &p->private, .DmaBufferPrivateDataSize = sizeof(p->private),
        .DmaBufferPrivateDataSubmissionEndOffset = sizeof(p->private),
        .pAllocationList = refs, .AllocationListSize = 2,
        .pPatchLocationList = sites, .PatchLocationListSize = 2,
        .PatchLocationListSubmissionLength = 2,
    };
    DXGKARG_SUBMITCOMMAND copy = {
        .hContext = &context, .DmaBufferSize = bytes, .DmaBufferSubmissionEndOffset = bytes,
        .pDmaBufferPrivateData = &p->private, .DmaBufferPrivateDataSize = sizeof(p->private),
        .DmaBufferPrivateDataSubmissionEndOffset = sizeof(p->private), .SubmissionFenceId = 64,
    };
    const UINT before = doorbells;
    DXGKARG_SUBMITCOMMAND graphics = scheduler_submit_head(0);
    adapter.ce_stage = 10;
    adapter.ce_work_token = 0x61;
    adapter.ce_push_page = ce_push;
    adapter.ce_userd_page = ce_userd;
    adapter.ce_gpfifo_page = ce_fifo;
    ULONG *ce_put = (ULONG *)((PUCHAR)ce_userd + OSVGPU_USERD_GPPUT_OFF);
    ULONG *ce_get = (ULONG *)((PUCHAR)ce_userd + OSVGPU_USERD_GPGET_OFF);
    ULONG *ce_sema = (ULONG *)((PUCHAR)ce_push + OSVGPU_WDDM_D16_SEMA_OFF);
    *ce_get = *ce_put = OSVGPU_CHANNEL_ENTRIES - 1;
    *ce_sema = OSVGPU_WDDM_D16_RELEASE;
    /* Windows need not call Patch. An unpatched record passes validation and
     * reaches the engine check; nothing is queued while COPY0 is taken. */
    adapter.ce_busy = 1;
    CHECK(osvgpu_wddm_submit_command(&adapter, &copy) == STATUS_DEVICE_BUSY &&
        adapter.graphics_queue_count == 1);
    adapter.ce_busy = 0;
    /* A record that Patch refused is not submitted. */
    CHECK(osvgpu_wddm_patch_dma_buffer(&adapter, &patch) == STATUS_SUCCESS);
    refs[1].hDeviceSpecificAllocation = read;
    CHECK(osvgpu_wddm_patch_dma_buffer(&adapter, &patch) == STATUS_INVALID_PARAMETER);
    CHECK(osvgpu_wddm_submit_command(&adapter, &copy) == STATUS_INVALID_PARAMETER);
    refs[1].hDeviceSpecificAllocation = write;
    CHECK(osvgpu_wddm_patch_dma_buffer(&adapter, &patch) == STATUS_SUCCESS);
    adapter.ce_busy = 1; /* The synchronous legacy copy owns COPY0. */
    CHECK(osvgpu_wddm_submit_command(&adapter, &copy) == STATUS_DEVICE_BUSY &&
        adapter.graphics_queue_count == 1);
    adapter.ce_busy = 0;
    CHECK(osvgpu_wddm_submit_command(&adapter, &copy) == STATUS_SUCCESS);
    graphics.SubmissionFenceId = 65;
    CHECK(osvgpu_wddm_submit_command(&adapter, &graphics) == STATUS_SUCCESS);
    CHECK(doorbells == before + 1 && *ce_put == OSVGPU_CHANNEL_ENTRIES - 1 &&
        !adapter.d16_active_source && adapter.ce_busy && adapter.d16_queued == 1 &&
        adapter.graphics_queue_count == 3);
    const osvgpu_wddm_d16_batch expected = p->private.d16;
    memset(&p->private, 0, sizeof(p->private)); /* Queue owns its immutable image. */
    *gpget = *gpput;
    osvgpu_wddm_graphics_completion_timer(timer, &adapter);
    CHECK(doorbells == before + 1);
    complete();
    CHECK(doorbells == before + 2 && adapter.graphics_pending_fence_id == 64 &&
        notified_fence == 63 && *ce_put == 0 && *ce_sema == 0 && adapter.ce_busy &&
        adapter.d16_active_source == read && adapter.d16_active_destination == write);
    CHECK(!memcmp((PUCHAR)ce_push + OSVGPU_WDDM_D16_PUSH_OFF, expected.push,
        sizeof(expected.push)) && !memcmp(ce_fifo + 2 * (OSVGPU_CHANNEL_ENTRIES - 1),
        expected.entry, sizeof(expected.entry)));
    /* A release alone and ring progress alone are both insufficient. */
    *ce_sema = OSVGPU_WDDM_D16_RELEASE;
    osvgpu_wddm_graphics_completion_timer(timer, &adapter);
    *ce_sema = 0;
    *ce_get = *ce_put;
    osvgpu_wddm_graphics_completion_timer(timer, &adapter);
    CHECK(doorbells == before + 2 && notified_fence == 63 && adapter.ce_busy &&
        adapter.d16_active_destination == write);
    *ce_sema = OSVGPU_WDDM_D16_RELEASE;
    osvgpu_wddm_graphics_completion_timer(timer, &adapter);
    CHECK(doorbells == before + 3 && notified_fence == 64 &&
        adapter.graphics_pending_fence_id == 65 && !adapter.ce_busy &&
        !adapter.d16_active_source && !adapter.d16_active_destination);
    complete();
    CHECK(notified_fence == 65 && !adapter.graphics_queue_count);

    if (OSVGPU_INTERNAL_D16_UPLOAD && OSVGPU_INTERNAL_D16_READBACK && !readback) {
        /* Queue an upload and a dependent readback of the same image.
         * The readback may reuse the COPY0 scratch only after retirement. */
        p->private = (osvgpu_wddm_dma_private){
            .magic = OSVGPU_WDDM_DMA_PRIVATE_MAGIC, .size = sizeof(p->private),
            .dma_bytes = bytes, .reserved = OSVGPU_WDDM_D16_KIND, .d16 = expected,
        };
        copy.SubmissionFenceId = 66;
        CHECK(osvgpu_wddm_submit_command(&adapter, &copy) == STATUS_SUCCESS);
        const UINT upload_doorbells = doorbells;
        command.operation = OSVGPU_WDDM_COMMAND_READBACK_D16;
        refs[0].hDeviceSpecificAllocation = &image;
        refs[1].hDeviceSpecificAllocation = &buffer;
        render.pDmaBuffer = p->dma;
        render.pDmaBufferPrivateData = &p->private;
        render.pPatchLocationListOut = sites;
        CHECK(osvgpu_wddm_render_clear(&context, &render) == STATUS_SUCCESS);
        CHECK(osvgpu_wddm_patch_dma_buffer(&adapter, &patch) == STATUS_SUCCESS);
        const osvgpu_wddm_d16_batch readback_batch = p->private.d16;
        copy.SubmissionFenceId = 67;
        CHECK(osvgpu_wddm_submit_command(&adapter, &copy) == STATUS_SUCCESS);
        CHECK(doorbells == upload_doorbells && adapter.d16_queued == 2 &&
            adapter.d16_active_source == &buffer && adapter.d16_active_destination == &image &&
            !memcmp((PUCHAR)ce_push + OSVGPU_WDDM_D16_PUSH_OFF,
                expected.push, sizeof(expected.push)));
        *ce_sema = OSVGPU_WDDM_D16_RELEASE;
        *ce_get = *ce_put;
        osvgpu_wddm_graphics_completion_timer(timer, &adapter);
        CHECK(doorbells == upload_doorbells + 1 && notified_fence == 66 &&
            adapter.d16_queued == 1 && adapter.ce_busy && *ce_sema == 0 &&
            adapter.d16_active_source == &image && adapter.d16_active_destination == &buffer &&
            !memcmp((PUCHAR)ce_push + OSVGPU_WDDM_D16_PUSH_OFF,
                readback_batch.push, sizeof(readback_batch.push)));
        *ce_get = *ce_put;
        *ce_sema = OSVGPU_WDDM_D16_RELEASE;
        osvgpu_wddm_graphics_completion_timer(timer, &adapter);
        CHECK(notified_fence == 67 && !adapter.graphics_queue_count && !adapter.ce_busy);
        printf("D16_UPLOAD_READBACK_PAIR=PASS\n");
    }
    const UINT completed_before_timeout = notified_fence;
    scheduler_matrix_last_fence = 69;
    /* Reuse the previously validated packet for the timeout controls. */
    p->private = (osvgpu_wddm_dma_private){
        .magic = OSVGPU_WDDM_DMA_PRIVATE_MAGIC, .size = sizeof(p->private),
        .dma_bytes = bytes, .reserved = OSVGPU_WDDM_D16_KIND, .d16 = expected,
    };
    copy.SubmissionFenceId = 68;
    CHECK(osvgpu_wddm_submit_command(&adapter, &copy) == STATUS_SUCCESS);
    now += OSVGPU_HEAD_TIMEOUT_100NS;
    osvgpu_wddm_graphics_completion_timer(timer, &adapter);
    CHECK(!adapter.graphics_accepting_submissions && adapter.graphics_submit_active &&
        adapter.graphics_completed_fence_id == completed_before_timeout);
    const UINT frees_before = host_frees;
    DXGKARG_RESETENGINE reset = {0};
    fail_host_free = TRUE;
    CHECK(osvgpu_wddm_reset_engine(&adapter, &reset) == STATUS_UNSUCCESSFUL &&
        host_frees == frees_before + 1 && adapter.ce_busy &&
        adapter.d16_active_source == read && adapter.d16_active_destination == write &&
        adapter.graphics_queue_count == 1 && !adapter.graphics_accepting_submissions);
    fail_host_free = FALSE;
    CHECK(osvgpu_wddm_reset_engine(&adapter, &reset) == STATUS_SUCCESS &&
        host_frees == frees_before + 2 && reset.LastAbortedFenceId == 68 &&
        !adapter.ce_busy && !adapter.d16_active_source && !adapter.d16_active_destination &&
        !adapter.ce_work_token && adapter.graphics_accepting_submissions &&
        !adapter.graphics_queue_count);
    CHECK(osvgpu_wddm_submit_command(&adapter, &copy) == STATUS_DEVICE_NOT_READY);
    graphics.SubmissionFenceId = 69;
    CHECK(osvgpu_wddm_submit_command(&adapter, &graphics) == STATUS_SUCCESS);
    complete();
    CHECK(!adapter.graphics_queue_count);
    printf("D16_%s=PASS (PFN alias, two Patch refs, ordered COPY0 publication, paired completion, failed/successful FREE recovery)\n",
        readback ? "READBACK" : "WDDM");
}

#if OSVGPU_INTERNAL_PROCESS_COMPUTE && OSVGPU_INTERNAL_SPIRV_COMPUTE
static void test_compute_process_binding(void)
{
    memset(&adapter, 0, sizeof(adapter));
    InitializeListHead(&adapter.compute_processes);
    allocations = 0;
    osvgpu_wddm_device a = {.adapter = &adapter, .magic = OSVGPU_WDDM_DEVICE_MAGIC};
    osvgpu_wddm_device b = a, sibling = a, late = a;
    osvgpu_escape_packet packet = {OSVGPU_ESCAPE_MAGIC, OSVGPU_ESCAPE_VERSION,
        OSVGPU_ESCAPE_BIND_COMPUTE_PROCESS, 0, {0}};
    DXGKARG_ESCAPE escape = {.hDevice = &a, .PrivateDriverDataSize = sizeof(packet)};
    binding_caller = (PEPROCESS)(ULONG_PTR)2;

    packet.payload[0] = 123;
    CHECK(osvgpu_wddm_bind_compute_process(&adapter, &escape, &packet) == STATUS_INVALID_PARAMETER);
    packet.payload[0] = 0;
    binding_mode = KernelMode;
    CHECK(osvgpu_wddm_bind_compute_process(&adapter, &escape, &packet) == STATUS_INVALID_PARAMETER);
    binding_mode = UserMode;
    CHECK(!binding_references && !osvgpu_wddm_bound_compute_process(&a));
    CHECK(osvgpu_wddm_bind_compute_process(&adapter, &escape, &packet) == STATUS_SUCCESS);
    osvgpu_wddm_process *owner_a = osvgpu_wddm_bound_compute_process(&a);
    CHECK(owner_a && owner_a->caller_process == binding_caller && owner_a->references == 1);
    escape.hDevice = &sibling;
    CHECK(osvgpu_wddm_bind_compute_process(&adapter, &escape, &packet) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_bound_compute_process(&sibling) == owner_a && owner_a->references == 2);

    binding_caller = (PEPROCESS)(ULONG_PTR)3;
    escape.hDevice = &b;
    CHECK(osvgpu_wddm_bind_compute_process(&adapter, &escape, &packet) == STATUS_SUCCESS);
    osvgpu_wddm_process *owner_b = osvgpu_wddm_bound_compute_process(&b);
    CHECK(owner_b && owner_b != owner_a && owner_b->caller_process == binding_caller);
    CHECK(binding_references == 2);
    escape.hDevice = &a;
    CHECK(osvgpu_wddm_bind_compute_process(&adapter, &escape, &packet) == STATUS_INVALID_DEVICE_STATE);
    CHECK(osvgpu_wddm_bound_compute_process(&a) == owner_a);

    osvgpu_wddm_seal_compute_binding(&late);
    escape.hDevice = &late;
    CHECK(osvgpu_wddm_bind_compute_process(&adapter, &escape, &packet) == STATUS_INVALID_DEVICE_STATE);
    CHECK(!osvgpu_wddm_bound_compute_process(&late) && binding_references == 2);
    puts("COMPUTE_PROCESS_BINDING=PASS");

    owner_a->compute.stage = 9;
    owner_a->compute.object_stage = 3;
    owner_a->compute.vas_handle = OSVGPU_COMPUTE_PROCESS_HANDLE_BASE | 1;
    owner_a->compute.push_gpu_va = 0x3300000000ull;
    adapter.memory_stage = 3;
    adapter.message_page = compute_mock_message;
    static UCHAR source[PAGE_SIZE] = {0x3c};
    static MDL backing = {.ByteCount = PAGE_SIZE};
    osvgpu_wddm_allocation code = {
        .magic = OSVGPU_WDDM_ALLOCATION_MAGIC, .compute_owner = owner_a,
        .memory_registered = TRUE, .backing_mdl = &backing, .backing_system_address = source,
        .desc = {.width = PAGE_SIZE, .allocation_bytes = PAGE_SIZE, .flags = OSVGPU_UMD_RESOURCE_BUFFER},
    };
    osvgpu_wddm_allocation storage = code;
    storage.compute_alias_va = 0x4500000000ull;
    storage.desc.width = 576;
    DXGK_ALLOCATIONLIST references[] = {
        {.hDeviceSpecificAllocation = &code},
        {.hDeviceSpecificAllocation = &storage, .WriteOperation = 1},
    };
    osvgpu_wddm_context context = {.magic = OSVGPU_WDDM_CONTEXT_MAGIC, .device = &late};
    struct osvgpu_wddm_compute_general launch = {
        .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = OSVGPU_WDDM_COMPUTE_GENERAL_BASE_BYTES, .operation = OSVGPU_WDDM_COMMAND_COMPUTE_GENERAL,
        .code_bytes = 288, .gprs = 24, .shared_bytes = 16384, .barriers = 1,
        .grid = {1, 1, 1}, .local = {128, 1, 1}, .bindings = 1,
        .buffer = {{64, 512, OSVGPU_SPIRV_COMPUTE_WRITE}},
    };
    osvgpu_wddm_dma_private *data = allocate_pool(sizeof(*data));
    DXGKARG_RENDER args = {
        .pCommand = &launch, .CommandLength = OSVGPU_WDDM_COMPUTE_GENERAL_BASE_BYTES,
        .pDmaBuffer = allocate_pool(PAGE_SIZE), .DmaSize = PAGE_SIZE,
        .pDmaBufferPrivateData = data, .DmaBufferPrivateDataSize = sizeof(*data),
        .pAllocationList = references, .AllocationListSize = RTL_NUMBER_OF(references),
    };
    CHECK(osvgpu_wddm_render_compute_general(&context, &args) == STATUS_NOT_SUPPORTED);
    context.device = &a;
    storage.compute_owner = owner_b;
    CHECK(osvgpu_wddm_render_compute_general(&context, &args) == STATUS_INVALID_PARAMETER);
    storage.compute_owner = owner_a;
    launch.buffer[0].bytes += 4;
    CHECK(osvgpu_wddm_render_compute_general(&context, &args) == STATUS_INVALID_PARAMETER);
    launch.buffer[0].bytes -= 4;
    references[1].WriteOperation = 0;
    CHECK(osvgpu_wddm_render_compute_general(&context, &args) == STATUS_INVALID_PARAMETER);
    references[1].WriteOperation = 1;
    CHECK(osvgpu_wddm_render_compute_general(&context, &args) == STATUS_SUCCESS);
    source[0] = 0;
    CHECK(data->reserved == OSVGPU_WDDM_COMPUTE_GENERAL_KIND &&
        data->general_compute.code_bytes == 288 && data->general_compute.code[0] == 0x3c &&
        compute_mock_u64(data->general_compute.launch.control.cb0) == storage.compute_alias_va + 64);
    puts("COMPUTE_GENERAL_ADMISSION=PASS");
}
#endif

static void run_kick(void)
{
    osvgpu_wddm_completion_kick_dpc(kicked, &adapter, NULL, NULL);
    CHECK(!locks);
}

/* A published packet is retired by the DPC when it completes in time, and is
 * left to the timer in every other case. */
static void completion_kick(void)
{
    kicks = stalls = finish_after_stalls = notified_fence = 0;
    current_processor = 0;
    DXGKARG_SUBMITCOMMAND submit = scheduler_submit_head(0);
    CHECK(kicks == 1 && kicked == &adapter.graphics_kick_dpc[0]);

    /* A second packet waits; retiring the first publishes and kicks it. */
    submit.SubmissionFenceId = 64;
    CHECK(osvgpu_wddm_submit_command(&adapter, &submit) == STATUS_SUCCESS);
    CHECK(kicks == 1 && adapter.graphics_queue_count == 2);
    finish_after_stalls = 3;
    run_kick();
    CHECK(stalls == 3 && notified_fence == 63 && adapter.graphics_queue_count == 1 &&
          kicks == 2 && adapter.graphics_submit_active && *gpget != *gpput);

    /* Not complete in time: bounded wait, no report, the timer finishes it. */
    stalls = finish_after_stalls = 0;
    const ULONGLONG began = now;
    run_kick();
    CHECK(stalls && now - began <= OSVGPU_KICK_SPIN_100NS + 10 && notified_fence == 63 &&
          adapter.graphics_queue_count == 1 && adapter.graphics_submit_active &&
          !adapter.graphics_publication.matched);
    complete();
    CHECK(notified_fence == 64 && !adapter.graphics_queue_count);
    stalls = 0;
    run_kick(); /* nothing active */
    CHECK(!stalls && notified_fence == 64);

    /* States owned by the timer, a running callback, a fence query and a
     * stopped adapter: the DPC neither waits nor retires. */
    static const osvgpu_wddm_completion_state owned[] = {
        OSVGPU_COMPLETION_QUERY_REPORTED, OSVGPU_COMPLETION_WAITING_FOR_REPORT,
        OSVGPU_COMPLETION_RETIRE_ARMED, OSVGPU_COMPLETION_HARDWARE_TIMEOUT,
        OSVGPU_COMPLETION_PREEMPT_ARMED, OSVGPU_COMPLETION_TERMINAL,
        OSVGPU_COMPLETION_RESETTING};
    for (UINT i = 0; i < RTL_NUMBER_OF(owned) + 3u; ++i) {
        notified_fence = 0;
        scheduler_submit_head(0);
        *sema = scheduler_release();
        *gpget = *gpput;
        stalls = 0;
        if (i < RTL_NUMBER_OF(owned))
            adapter.graphics_completion_state = owned[i];
        else if (i == RTL_NUMBER_OF(owned))
            adapter.graphics_timer_running = TRUE;
        else if (i == RTL_NUMBER_OF(owned) + 1u)
            adapter.graphics_fence_queries = 1;
        else
            adapter.graphics_completion_timer = NULL;
        run_kick();
        CHECK(!stalls && !notified_fence && adapter.graphics_queue_count == 1 &&
              adapter.graphics_submit_active && !adapter.graphics_publication.matched);
        if (i < RTL_NUMBER_OF(owned))
            CHECK(adapter.graphics_completion_state == owned[i]);
    }

    /* Back-to-back publications stop queueing the DPC after the burst limit;
     * a pause starts a new burst. */
    memset(&adapter, 0, sizeof(adapter));
    now = 1000000;
    kicks = 0;
    KeAcquireSpinLock(&adapter.graphics_submit_lock, &(KIRQL){0});
    for (UINT i = 0; i < OSVGPU_KICK_BURST_100NS / 1000 + 60; ++i, now += 1000)
        osvgpu_wddm_kick_graphics_completion(&adapter);
    CHECK(kicks == OSVGPU_KICK_BURST_100NS / 1000);
    now += OSVGPU_KICK_IDLE_100NS;
    osvgpu_wddm_kick_graphics_completion(&adapter);
    CHECK(kicks == OSVGPU_KICK_BURST_100NS / 1000 + 1);
    locks = 0;
    scheduler_matrix = FALSE;

    /* Setup: one object per processor, each aimed once at its own processor and
     * sent there at once; capped; one untargeted object when targets fail. */
    static const struct { ULONG processors, targetable, expected, aimed; } setups[] = {
        {4, ~0u, 4, 4}, {1, ~0u, 1, 1}, {100, ~0u, OSVGPU_KICK_PROCESSORS, OSVGPU_KICK_PROCESSORS},
        {4, 2, 2, 2}, {4, 0, 1, 0}};
    for (UINT n = 0; n < RTL_NUMBER_OF(setups); ++n) {
        memset(&adapter, 0, sizeof(adapter));
        memset(dpc_setup, 0, sizeof(dpc_setup));
        dpc_setups = 0;
        active_processors = setups[n].processors;
        targetable = setups[n].targetable;
        osvgpu_wddm_init_completion_kick(&adapter);
        CHECK(adapter.graphics_kick_processors == setups[n].expected);
        for (UINT i = 0; i < adapter.graphics_kick_processors; ++i) {
            const UINT at = dpc_slot(&adapter.graphics_kick_dpc[i]);
            CHECK(dpc_setup[at].routine == osvgpu_wddm_completion_kick_dpc &&
                  dpc_setup[at].context == &adapter);
            if (i < setups[n].aimed)
                CHECK(dpc_setup[at].target == (int)i && dpc_setup[at].importance == MediumHighImportance);
            else
                CHECK(dpc_setup[at].target == -1 && dpc_setup[at].importance == -1);
        }
    }
    /* Each publication goes to the next processor's object, never to a
     * different target for the same object. */
    static const struct { ULONG processors, from, to; } hops[] = {
        {4, 0, 1}, {4, 2, 3}, {4, 3, 0}, {4, 6, 3}, {2, 1, 0}, {1, 3, 0}, {0, 3, 0}};
    for (UINT n = 0; n < RTL_NUMBER_OF(hops); ++n) {
        memset(&adapter, 0, sizeof(adapter));
        adapter.graphics_kick_processors = hops[n].processors;
        current_processor = hops[n].from;
        now += 10 * OSVGPU_KICK_IDLE_100NS;
        KeAcquireSpinLock(&adapter.graphics_submit_lock, &(KIRQL){0});
        osvgpu_wddm_kick_graphics_completion(&adapter);
        locks = 0;
        CHECK(kicked == &adapter.graphics_kick_dpc[hops[n].to]);
    }
    printf("completion DPC: retirement without a timer tick, bounded wait, owned states, burst limit, "
           "per-processor setup and next-processor choice passed\n");
}

/* A Present packet's frame travels with it and reaches the framebuffer copy
 * when the GPU has finished the packet, not at submission (card #120). */
static void check_present_frame_retires(void)
{
    static ULONG words[2];
    DXGKARG_SUBMITCOMMAND submit = scheduler_submit_head(1);
    complete();
    CHECK(!adapter.graphics_queue_count);
    osvgpu_wddm_dma_private *dma = (osvgpu_wddm_dma_private *)submit.pDmaBufferPrivateData;
    PVOID const saved = dma->dma_buffer;
    dma->dma_buffer = words; /* the frame shares the union with that stream */
    dma->present.destination = (PVOID)(ULONG_PTR)0x1000;
    dma->present.source = (PVOID)(ULONG_PTR)0x2000;
    adapter.post.presents = 0;
    adapter.post.latest.destination = adapter.post.latest.source = NULL;
    submit.SubmissionFenceId = 64;
    CHECK(osvgpu_wddm_submit_command(&adapter, &submit) == STATUS_SUCCESS);
    CHECK(adapter.graphics_queue_count == 1 && !adapter.post.presents &&
          !adapter.post.latest.destination);
    complete();
    CHECK(!adapter.graphics_queue_count && adapter.post.presents == 1 &&
          adapter.post.latest.destination == (PVOID)(ULONG_PTR)0x1000 &&
          adapter.post.latest.source == (PVOID)(ULONG_PTR)0x2000);
    dma->dma_buffer = saved;
    puts("PRESENT_FRAME_RETIRES=PASS");
}

#if OSVGPU_INTERNAL_GPUMMU
#include "test_wddm_virtual_cases.inc"
#endif

void mainCRTStartup(void)
{
    if (getenv("OSVGPU_C6_D16") || getenv("OSVGPU_C6_D16_READBACK")) {
        d16_submission(getenv("OSVGPU_C6_D16_READBACK") != NULL);
        ExitProcess(0);
    }
    adapter.dxgk.DxgkCbSynchronizeExecution=synchronize;
    adapter.dxgk.DxgkCbNotifyInterrupt=notify;
    adapter.dxgk.DxgkCbQueueDpc=queue_dpc;
    scheduler_compute = getenv("OSVGPU_C6_SCHEDULER_COMPUTE") != NULL;
    CHECK(!scheduler_compute || OSVGPU_INTERNAL_SPIRV_COMPUTE);
    const char *review_probe = getenv("OSVGPU_C6_SCHEDULER_REVIEW");
    if (review_probe) scheduler_review_probes(review_probe);
    if (getenv("OSVGPU_C6_SCHEDULER_STALLS")) scheduler_stall_matrix();
    adapter.graphics_completion_timer=timer;
    adapter.graphics_userd_page=userd;
    adapter.graphics_gpfifo_page=fifo;
    adapter.graphics_push_page=push;
    adapter.graphics_push_gpu_va=0x3000000000ULL;
    adapter.graphics_work_token=1;
    adapter.graphics_accepting_submissions=TRUE;
    adapter.texture_backing=&texture;
    adapter.bar0=(void *)1;
    InitializeListHead(&adapter.clear_reference_allocations);
    if (getenv("OSVGPU_C6_RESOLVE")) {
        static ULONG message[PAGE_SIZE / sizeof(ULONG)];
        adapter.message_page = message;
        resolve_scheduler();
        ExitProcess(0);
    }
    ordinary();
    geometry_draw();
    tessellation_draw();
    bc_draws();
    byte_aniso_draws();
    cube_view_draws();
    bgra_array_draws();
    level_view_draws();
    spirv_draw();
    timestamp_packet();
    counted_draw();
    rectangle_fill();
    color_copy_primaries();
    vulkan_buffer_copy();
    vulkan_buffer_copy_legacy();
    compute_submission();
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
    capture_channel_setup(); /* in every build: compute_submission may end early */
#if OSVGPU_INTERNAL_CAPTURE_SETUP_PROBE
    capture_setup_escape();
#endif
    capture_channel_probe();
#endif
    osvgpu_umd_adapter_info info;
    memset(&info, 0xa5, sizeof(info));
    DXGKARG_QUERYADAPTERINFO query = {
        .Type = DXGKQAITYPE_UMDRIVERPRIVATE, .pOutputData = &info,
        .OutputDataSize = sizeof(info),
    };
    CHECK(c6_query_private(&query) == STATUS_SUCCESS);
    const uint32_t compute = OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE |
        OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STATIC_STORE | OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_TILES;
    const uint32_t mask = compute | OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_GRID |
        OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128;
    const uint32_t expected =
        (OSVGPU_INTERNAL_SPIRV_COMPUTE ? compute : 0u) |
        (OSVGPU_INTERNAL_VULKAN_BUFFER_COPY ? OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128 : 0u);
    CHECK((info.reserved & mask) == expected);
    CHECK((info.reserved & (OSVGPU_UMD_FEATURE2_D16_UPLOAD |
            OSVGPU_UMD_FEATURE2_D16_READBACK)) ==
        (OSVGPU_INTERNAL_D16_READBACK && OSVGPU_SPIRV_RENDER_PASS_ENABLED ?
            OSVGPU_UMD_FEATURE2_D16_READBACK : 0u));
    CHECK(sizeof(info) == 28u && info.size == sizeof(info));
    const uint32_t timestamp = OSVGPU_INTERNAL_VULKAN_TIMESTAMP && OSVGPU_SPIRV_RENDER_PASS_ENABLED ?
        OSVGPU_UMD_FEATURE3_VULKAN_TIMESTAMP : 0u;
    const uint32_t isolated = OSVGPU_INTERNAL_PROCESS_COMPUTE && OSVGPU_INTERNAL_SPIRV_COMPUTE ?
        OSVGPU_UMD_FEATURE3_ISOLATED_GENERAL_COMPUTE : 0;
    const uint32_t images = OSVGPU_INTERNAL_COMPUTE_STORAGE_IMAGE &&
        OSVGPU_INTERNAL_PROCESS_COMPUTE && OSVGPU_INTERNAL_SPIRV_COMPUTE &&
        OSVGPU_INTERNAL_VULKAN_BUFFER_COPY && OSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR &&
        OSVGPU_INTERNAL_VULKAN_OPTIMAL_FORMATS ? OSVGPU_UMD_FEATURE3_COMPUTE_STORAGE_IMAGE : 0;
    const uint32_t atomics = OSVGPU_INTERNAL_COMPUTE_IMAGE_ATOMICS &&
        OSVGPU_INTERNAL_PROCESS_COMPUTE && OSVGPU_INTERNAL_SPIRV_COMPUTE &&
        OSVGPU_INTERNAL_VULKAN_BUFFER_COPY && OSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR &&
        OSVGPU_INTERNAL_VULKAN_OPTIMAL_FORMATS ? OSVGPU_UMD_FEATURE3_COMPUTE_IMAGE_ATOMICS : 0;
    const uint32_t base = isolated && OSVGPU_INTERNAL_GENERAL_DISPATCH_BASE ?
        OSVGPU_UMD_FEATURE3_GENERAL_DISPATCH_BASE : 0;
    const uint32_t large =
        (OSVGPU_INTERNAL_LARGE_IMAGE_BACKING && OSVGPU_INTERNAL_VULKAN_BUFFER_COPY ?
            OSVGPU_UMD_FEATURE3_LARGE_IMAGE_BACKING : 0u) |
        (OSVGPU_LARGE_RENDER_TARGET_ENABLED && OSVGPU_SPIRV_RENDER_PASS_ENABLED ?
            OSVGPU_UMD_FEATURE3_LARGE_RENDER_TARGET : 0u);
    /* The GPU time packet bit is set in a build with the D3D9 switch too. */
    CHECK(info.features3 == (timestamp | isolated | images | atomics | base | large |
                             OSVGPU_UMD_FEATURE3_LINEAR_COLOR_COPY |
                             OSVGPU_UMD_FEATURE3_A8_COLOR_COPY |
                             (OSVGPU_INTERNAL_D3D9_HAL ?
                              OSVGPU_UMD_FEATURE3_COUNTED_DRAW |
                              OSVGPU_UMD_FEATURE3_LINEAR_LEVEL_VIEW |
                              OSVGPU_UMD_FEATURE3_LINEAR_LEVEL_SOURCE : 0u) |
                             OSVGPU_UMD_FEATURE3_COLOR_LEVEL_COPY |
                             OSVGPU_UMD_FEATURE3_BGRX_COLOR_COPY |
                             OSVGPU_UMD_FEATURE3_BGRX_LEVEL_COPY |
                             (OSVGPU_TIMESTAMP_PACKET_ENABLED ?
                              OSVGPU_UMD_FEATURE3_TIMESTAMP_PACKET : 0u)));
    /* Both forms of the record, through the same query. The buffer is larger
     * than either, so bytes past the form returned must stay untouched. */
    static const struct { UINT asked, written; } forms[] = {
        {24u, 24u}, {28u, 28u}, {64u, 28u},
        {0u, 0u}, {23u, 0u}, {25u, 0u}, {27u, 0u},
    };
    for (size_t f = 0; f < sizeof(forms) / sizeof(forms[0]); ++f) {
        uint8_t buffer[64];
        memset(buffer, 0xa5, sizeof(buffer));
        DXGKARG_QUERYADAPTERINFO form_query = {
            .Type = DXGKQAITYPE_UMDRIVERPRIVATE, .pOutputData = buffer,
            .OutputDataSize = forms[f].asked,
        };
        CHECK(c6_query_private(&form_query) ==
            (forms[f].written ? STATUS_SUCCESS : STATUS_BUFFER_TOO_SMALL));
        for (size_t i = forms[f].written; i < sizeof(buffer); ++i)
            CHECK(buffer[i] == 0xa5);
        if (!forms[f].written)
            continue;
        /* What a current reader does: ask for 28 bytes, get either form and
         * read features3 only after the size check. */
        osvgpu_umd_adapter_info got;
        memset(&got, 0xa5, sizeof(got));
        memcpy(&got, buffer, forms[f].written);
        CHECK(got.size == forms[f].written);
        CHECK(osvgpu_umd_adapter_info_check_size(&got));
        CHECK(got.features3 == (forms[f].written == 28u ? info.features3 : 0u));
        /* Apart from size, the two forms hold the same first 24 bytes. */
        CHECK(got.magic == info.magic && got.version == info.version &&
              got.device_id == info.device_id && got.features == info.features &&
              got.reserved == info.reserved);
        if (forms[f].written == 24u) {
            printf("C6_ADAPTER_INFO_BASE=");
            for (size_t i = 0; i < 24u; ++i)
                printf("%02x", buffer[i]);
            printf("\n");
        }
    }
    static const uint32_t unknown_sizes[] = {0u, 20u, 23u, 25u, 27u, 29u, 32u};
    for (size_t i = 0; i < sizeof(unknown_sizes) / sizeof(unknown_sizes[0]); ++i) {
        osvgpu_umd_adapter_info got = info;
        got.size = unknown_sizes[i];
        CHECK(!osvgpu_umd_adapter_info_check_size(&got));
    }
    printf("C6_ADAPTER_INFO=");
    const uint8_t *bytes = (const uint8_t *)&info;
    for (size_t i = 0; i < sizeof(info); ++i)
        printf("%02x", bytes[i]);
    printf("\n");
#if OSVGPU_INTERNAL_PROCESS_COMPUTE && OSVGPU_INTERNAL_SPIRV_COMPUTE
    test_compute_process_binding();
#endif
    completion_kick();
    if (!scheduler_compute)
        check_present_frame_retires();
#if OSVGPU_INTERNAL_GPUMMU
    virtual_submission();
#endif
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
    capture_idle_reset();
#endif
    ExitProcess(0);
}
