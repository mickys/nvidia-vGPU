// SPDX-License-Identifier: MIT
/* CPU-only fixture using WDK DDIs and mocked teardown services. */
#include <ntifs.h>
#include <dispmprt.h>
static void (*before_primary_exchange)(void);
static void (*after_primary_exchange)(void);
static BOOLEAN test_primary_exchange(volatile LONG64 *destination,
    LONG64 high, LONG64 low, LONG64 *expected)
{
    if (high == 0x2000 && before_primary_exchange) {
        void (*callback)(void) = before_primary_exchange;
        before_primary_exchange = NULL;
        callback();
    }
    const BOOLEAN exchanged = InterlockedCompareExchange128(destination, high, low, expected);
    if (exchanged && high == 0x2000 && after_primary_exchange) {
        void (*callback)(void) = after_primary_exchange;
        after_primary_exchange = NULL;
        callback();
    }
    return exchanged;
}
#undef InterlockedCompareExchange128
#define InterlockedCompareExchange128 test_primary_exchange
#include "../src/kmd/osvgpu_wddm_primary.inc"
#include "../src/kmd/osvgpu_wddm_va_history.inc"
#undef InterlockedCompareExchange128
#include <stdio.h>

#define osvgpu_wddm_mode_result replay_mode_result
#define osvgpu_wddm_preempt_export replay_preempt_export
#define osvgpu_wddm_record_binary replay_record_binary
#define osvgpu_wddm_record_descriptor replay_record_descriptor
#define osvgpu_wddm_record_qword replay_record_qword
#define osvgpu_wddm_record_value replay_record_value
#define osvgpu_wddm_release_allocation_backing replay_release_allocation_backing
#define osvgpu_wddm_record_adopt_state replay_record_adopt_state
#define osvgpu_wddm_va_tags_save replay_va_tags_save
#define osvgpu_wddm_escape_unlock replay_escape_unlock
#define osvgpu_wddm_gpuva_forget replay_gpuva_forget

/* The framebuffer copy's mutex; a copy must hold it. */
static unsigned post_mutex_depth, post_mutex_acquires;
static void post_lock(PFAST_MUTEX mutex);
static void post_unlock(PFAST_MUTEX mutex);
#undef ExAcquireFastMutex
#undef ExReleaseFastMutex
#define ExAcquireFastMutex(mutex) post_lock(mutex)
#define ExReleaseFastMutex(mutex) post_unlock(mutex)
#include "../src/kmd/osvgpu_wddm_post.inc"
#include "../src/kmd/osvgpu_wddm_stretch.c"
#include "../src/osvgpu_rgba8_4x_resolve.h"
#include "osvgpu/rpc_poll.h"
#include "osvgpu/draw.h"
#include "osvgpu/texture.h"
#include "osvgpu/wire.h"
#include "osvgpu/wddm_compute_launch.h"
#include "osvgpu/wddm_compute_store_profile.h"

#define CHECK(condition) do { \
    if (!(condition)) { \
        printf("line %d: %s\n", __LINE__, #condition); \
        ExitProcess(1); \
    } \
} while (0)

__declspec(dllimport) void WINAPI ExitProcess(UINT code);
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
__declspec(dllimport) HANDLE WINAPI CreateEventW(PVOID, BOOL, BOOL, PCWSTR);
__declspec(dllimport) BOOL WINAPI SetEvent(HANDLE);
__declspec(dllimport) ULONG WINAPI WaitForSingleObject(HANDLE, ULONG);
__declspec(dllimport) BOOL WINAPI CloseHandle(HANDLE);
__declspec(dllimport) HANDLE WINAPI CreateThread(PVOID, SIZE_T, ULONG (WINAPI *)(PVOID),
    PVOID, ULONG, PULONG);
static BOOLEAN capture_held, overlap_capture_close;
static HANDLE capture_wait_entered, capture_release_event, capture_closer;
#endif


static BOOLEAN delete_timer(PEX_TIMER, BOOLEAN, BOOLEAN, PVOID);
static void flush_dpcs(void);
static NTSTATUS wait_workers(KPROCESSOR_MODE, BOOLEAN, PLARGE_INTEGER);
static void unmap_bar(PVOID, SIZE_T);
static void free_page(PVOID);
static void free_item(PIO_WORKITEM);
static void free_context(PVOID, ULONG);
static void mock_system_time(PLARGE_INTEGER);
static ULONG64 query_interrupt_time(PULONG64);
static BOOLEAN set_timer(PEX_TIMER, LONGLONG, LONGLONG, PEXT_SET_PARAMETERS);
static BOOLEAN cancel_timer(PEX_TIMER, PEXT_CANCEL_PARAMETERS);
static NTSTATUS APIENTRY synchronize(HANDLE, PKSYNCHRONIZE_ROUTINE, PVOID, ULONG, PBOOLEAN);
static VOID APIENTRY notify_interrupt(HANDLE, DXGKARGCB_NOTIFY_INTERRUPT_DATA *);
static BOOLEAN APIENTRY queue_dpc(HANDLE);
static unsigned lock_depth;
static unsigned lock_acquires;

static NTSTATUS osvgpu_wddm_mode_result(ULONG tag, NTSTATUS status)
{
    UNREFERENCED_PARAMETER(tag);
    return status;
}

static ULONGLONG private_abandoned_trace;
static void osvgpu_wddm_record_qword(PCWSTR name, ULONGLONG value)
{
    if (!wcscmp(name, L"PrivateBackingAbandonedTrace")) {
        CHECK(!lock_depth);
        private_abandoned_trace = value;
    }
    if (!wcscmp(name, L"StopDevicePreemptTelemetryStatus") ||
        !wcscmp(name, L"RemoveDevicePreemptTelemetryStatus")) {
        CHECK(value == STATUS_SUCCESS);
        CHECK(!lock_depth);
    }
}

static unsigned stop_preempt_records;
static void osvgpu_wddm_record_binary(PWSTR name, const void *data, ULONG bytes);

static unsigned restart_records;
static ULONG restart_status, restart_target;

/* Intercept only the registry write; exercise the real telemetry formatter. */
static void osvgpu_wddm_record_value(PCWSTR name, ULONG type,
    PVOID data, ULONG bytes)
{
    struct {
        ULONGLONG time_100ns;
        ULONG version, status, uid, state, action, reserved;
    } record;

    if (!wcscmp(name, L"AdapterPowerTransitionTrace") ||
        !wcscmp(name, L"ChildPowerTransitionTrace"))
        return;
    CHECK(!wcscmp(name, L"StopReleasePostDisplayTrace"));
    CHECK(type == REG_BINARY && bytes == sizeof(record));
    RtlCopyMemory(&record, data, sizeof(record));
    CHECK(record.time_100ns == 1 && record.version == 1 &&
          !record.state && !record.action && !record.reserved);
    restart_status = record.status;
    restart_target = record.uid;
    ++restart_records;
}


static void osvgpu_wddm_record_descriptor(ULONG sequence, PCWSTR name,
                                         ULONGLONG value)
{
    UNREFERENCED_PARAMETER(sequence);
    osvgpu_wddm_record_qword(name, value);
}

#undef KeAcquireSpinLock
#undef KeReleaseSpinLock
#define KeAcquireSpinLock(lock, irql) (check_lock_acquire(), *(irql) = PASSIVE_LEVEL)
#define KeReleaseSpinLock(lock, irql) do { CHECK(lock_depth-- == 1); (void)(irql); } while (0)

/* Simulate the OS paging out the input at DISPATCH_LEVEL. */
static HANDLE *pageable_handle;
static HANDLE pageable_handle_value;
static void check_lock_acquire(void)
{
    CHECK(lock_depth++ == 0);
    ++lock_acquires;
    if (pageable_handle != NULL) {
        pageable_handle_value = *pageable_handle;
        *pageable_handle = NULL;
    }
}

#define ExSetTimer set_timer
#define ExCancelTimer cancel_timer
#define KeQueryInterruptTimePrecise query_interrupt_time
#define ExDeleteTimer delete_timer
#define KeFlushQueuedDpcs flush_dpcs
#define KeDelayExecutionThread wait_workers
#define MmUnmapIoSpace unmap_bar
#define MmFreeContiguousMemory free_page
#define IoFreeWorkItem free_item
#define ExFreePoolWithTag free_context
#define KeQuerySystemTimePrecise mock_system_time

/* 100 ns units; every reading advances the clock by the step. */
static LONGLONG source_clock_step = 1;
static LARGE_INTEGER source_address_clock(PLARGE_INTEGER frequency)
{
    static LONGLONG tick;
    if (frequency != NULL)
        frequency->QuadPart = 10000000;
    return (LARGE_INTEGER){.QuadPart = tick += source_clock_step};
}

static PVOID post_map(PHYSICAL_ADDRESS address, SIZE_T bytes, ULONG protect);
static PVOID post_allocate(ULONG64 flags, SIZE_T bytes, ULONG tag);
static NTSTATUS post_create_thread(PHANDLE, ULONG, POBJECT_ATTRIBUTES, HANDLE,
    PCLIENT_ID, PKSTART_ROUTINE, PVOID);
static NTSTATUS post_reference(HANDLE, ACCESS_MASK, POBJECT_TYPE,
    KPROCESSOR_MODE, PVOID *, POBJECT_HANDLE_INFORMATION);
static void post_dereference(PVOID);
static NTSTATUS post_close(HANDLE);
static NTSTATUS post_wait_handle(HANDLE, BOOLEAN, PLARGE_INTEGER);
#define ZwWaitForSingleObject post_wait_handle
static void post_event_init(PRKEVENT, EVENT_TYPE, BOOLEAN);
static LONG post_event_set(PRKEVENT, KPRIORITY, BOOLEAN);
static NTSTATUS post_wait(PVOID, KWAIT_REASON, KPROCESSOR_MODE, BOOLEAN,
    PLARGE_INTEGER);
static NTSTATUS post_terminate(NTSTATUS);
static POBJECT_TYPE post_thread_type;
static PPHYSICAL_MEMORY_RANGE post_ram_ranges(void);
static void post_free_ranges(PVOID);
#define MmGetPhysicalMemoryRanges post_ram_ranges
#undef ExFreePool
#define ExFreePool post_free_ranges
static BOOLEAN post_feature(ULONG feature);
#undef ExIsProcessorFeaturePresent
#define ExIsProcessorFeaturePresent post_feature
#undef PsThreadType
#define PsThreadType (&post_thread_type)
#define MmMapIoSpaceEx post_map
#undef ExAllocatePool2
#define ExAllocatePool2 post_allocate
#define PsCreateSystemThread post_create_thread
#define ObReferenceObjectByHandle post_reference
#undef ObDereferenceObject
#define ObDereferenceObject post_dereference
#define ZwClose post_close
#define KeInitializeEvent post_event_init
#define KeSetEvent post_event_set
#define KeWaitForSingleObject post_wait
#define PsTerminateSystemThread post_terminate

#undef KeGetCurrentIrql
#define KeGetCurrentIrql() PASSIVE_LEVEL
#define KeQueryPerformanceCounter source_address_clock
#define PsGetCurrentProcessId() ((HANDLE)(ULONG_PTR)17)
#define PsGetCurrentThreadId() ((HANDLE)(ULONG_PTR)23)
/* QEMU's fw_cfg, as far as the miniport uses it. */
static UCHAR fwcfg_in8(USHORT port);
static void fwcfg_out16(USHORT port, USHORT value);
static void fwcfg_out32(USHORT port, ULONG value);
#define OSVGPU_FWCFG_IN8(port) fwcfg_in8(port)
#define OSVGPU_FWCFG_OUT16(port, value) fwcfg_out16((port), (value))
#define OSVGPU_FWCFG_OUT32(port, value) fwcfg_out32((port), (value))
#undef KeStallExecutionProcessor
#define KeStallExecutionProcessor(microseconds) ((void)(microseconds))
static PVOID ramfb_allocate(SIZE_T bytes, MEMORY_CACHING_TYPE cache);
static PHYSICAL_ADDRESS ramfb_physical(PVOID address);
#define MmAllocateContiguousMemorySpecifyCache(bytes, low, high, boundary, cache) \
    ramfb_allocate((bytes), (cache))
#define MmGetPhysicalAddress ramfb_physical
#include "../src/kmd/osvgpu_wddm_ramfb.inc"
#if OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG
/* The record itself is test-wddm-present-pitch's (card #255); here only that
 * StopDevice asks for its last copy. */
static unsigned va_tags_saves;
static ULONG va_tags_save_reason;
#endif
#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
/* tests/host/test_wddm_same_boot_adopt.c covers the adopt record and its
 * guards (card #393). This fixture checks that StopDevice calls the recorder. */
static unsigned adopt_state_records;
#endif
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
static void capture_wait(PEX_RUNDOWN_REF rundown);
#undef ExWaitForRundownProtectionRelease
#define ExWaitForRundownProtectionRelease capture_wait
#endif
#define OSVGPU_WDDM_REPLAY
#define OSVGPU_WDDM_REPLAY_SERVICES "../tests/wddm_stop_services.inc"
#define OSVGPU_WDDM_REPLAY_STOP
#define osvgpu_wddm_free_gpu_backing mock_free_gpu_backing
#include "../src/kmd/wddm.c"

static osvgpu_wddm_stop_preempt_receipt stop_preempt_record;
static osvgpu_wddm_post_mismatch_log post_diff_record;
static unsigned post_diff_records;
static void osvgpu_wddm_record_binary(PWSTR name, const void *data, ULONG bytes)
{
    if (!wcscmp(name, L"PostDisplayCheckDiffTrace")) {
        CHECK(!lock_depth && bytes == sizeof(post_diff_record));
        RtlCopyMemory(&post_diff_record, data, bytes);
        ++post_diff_records;
        return;
    }
    CHECK(!wcscmp(name, L"StopDevicePreemptReceiptTrace"));
    CHECK(!lock_depth && bytes == sizeof(stop_preempt_record));
    RtlCopyMemory(&stop_preempt_record, data, bytes);
    CHECK(stop_preempt_record.version == 1 && stop_preempt_record.pending == 1 &&
          stop_preempt_record.fence == 91 && stop_preempt_record.report_inflight == 1 &&
          stop_preempt_record.report_fence == 90 &&
          stop_preempt_record.capture_time_100ns == 1 &&
          stop_preempt_record.publication_attempt == 17 &&
          stop_preempt_record.publication_state == OSVGPU_PUBLICATION_POSTED &&
          stop_preempt_record.publication_fence == 7 &&
          stop_preempt_record.queue_depth == 2 && !stop_preempt_record.reserved);
    ++stop_preempt_records;
}

static osvgpu_wddm_adapter adapter;
static ULONG timers, flushes, waits, unmaps, pages, items, contexts;
static unsigned stop_exports, remove_exports;
static unsigned stop_exports_base;
static NTSTATUS osvgpu_wddm_preempt_export(osvgpu_wddm_adapter *target, PCWSTR name)
{
    CHECK(target == &adapter);
    CHECK(!target->preempt_capture.enabled && target->preempt_capture.stopped);
    CHECK(!lock_depth && waits == 2);
    if (!wcscmp(name, L"StopDevicePreemptTelemetryV1")) {
        CHECK(flushes == (stop_exports == stop_exports_base ? 1u : 2u));
        CHECK(unmaps == (stop_exports == stop_exports_base ? 0u : 1u));
        ++stop_exports;
    } else {
        CHECK(!wcscmp(name, L"RemoveDevicePreemptTelemetryV1"));
        CHECK(flushes == (stop_exports == stop_exports_base ? 1u : 3u));
        CHECK(unmaps == (stop_exports == stop_exports_base ? 0u : 1u));
        ++remove_exports;
    }
    return STATUS_SUCCESS;
}
static char vsync, completion, bar, send, recv, message, push, userd, gpfifo;
static char snapshot, timeout;
static ULONG64 clock_ticks;
static LONGLONG due, period;
static unsigned arms, cancels, reports, dpc_requests;
static BOOLEAN fail_synchronize;
static LONGLONG reported_address;

static BOOLEAN delete_timer(PEX_TIMER timer, BOOLEAN cancel, BOOLEAN wait,
                            PVOID parameters)
{
    CHECK(cancel && wait && parameters == NULL);
    CHECK(adapter.dxgk.DeviceHandle == &adapter && unmaps == 0 && flushes == 0);
    if (timers == 0) {
        CHECK(timer == (PEX_TIMER)&vsync && adapter.vsync_enabled == 0);
        CHECK(!lock_depth && !adapter.vsync_timer && !adapter.display_mode_active);
        /* A queued expiry reaches the callback while delete joins it. */
        unsigned before = reports;
        osvgpu_wddm_vsync_timer(timer, &adapter);
        CHECK(reports == before);
    } else {
        CHECK(timers == 1 && timer == (PEX_TIMER)&completion);
        CHECK(adapter.graphics_completion_timer == NULL);
        CHECK(adapter.graphics_restart_blocked && !adapter.graphics_submit_active);
        CHECK(!adapter.preempt_pending && !adapter.graphics_queue_count);
    }
    ++timers;
    return TRUE;
}

static void flush_dpcs(void)
{
    CHECK(timers == 2 && !adapter.vsync_timer && !adapter.graphics_completion_timer);
    if (flushes == 0)
        CHECK(adapter.dxgk.DeviceHandle == &adapter && !waits && !unmaps);
    ++flushes;
}

static NTSTATUS wait_workers(KPROCESSOR_MODE mode, BOOLEAN alertable,
                             PLARGE_INTEGER interval)
{
    CHECK(mode == KernelMode && !alertable && interval->QuadPart < 0);
    CHECK(flushes == 1 && !unmaps && adapter.dxgk.DeviceHandle == &adapter);
    if (waits++ == 0)
        adapter.graphics_snapshot_work_queued = 0;
    else
        adapter.graphics_timeout_work_pending = 0;
    return STATUS_SUCCESS;
}

/* 8x6 pixels in rows of 12: the last four of each row are padding. */
#define POST_WIDTH 8u
#define POST_HEIGHT 6u
#define POST_STRIDE 12u
#define POST_PADDING 0x5a5a5a5au
static ULONG post_framebuffer[POST_STRIDE * POST_HEIGHT];
static DECLSPEC_ALIGN(16) ULONG post_scratch[1280 +
    2u * OSVGPU_WDDM_POST_MAX_DIMENSION];
static BOOLEAN post_sse41 = TRUE;
static char post_thread_object;
static unsigned post_maps, post_unmaps, post_line_frees, post_threads;
static unsigned post_stop_sets, post_joins, post_dereferences;
static unsigned post_timeouts_left, post_terminations;
static LONGLONG post_last_period, post_previous_period;
static volatile ULONG *post_drawing;

#define SURFACE_BYTES ((SIZE_T)1280 * 800 * 4)
#define SCRATCH_PHYSICAL 0x10000000ull
#define SURFACE_PHYSICAL 0x20000000ull
#define SECOND_PHYSICAL 0x30000000ull
static DECLSPEC_ALIGN(4096) UCHAR ramfb_scratch[4096];
static DECLSPEC_ALIGN(4096) ULONG ramfb_surface[1280 * 800];
/* A second buffer and scratch page, for a start while the first are kept. */
static DECLSPEC_ALIGN(4096) UCHAR ramfb_scratch2[4096];
static DECLSPEC_ALIGN(4096) ULONG ramfb_surface2[1280 * 800];
static unsigned scratch2_live, surface2_live;
static BOOLEAN ramfb_second; /* what the next allocations hand out */
static DECLSPEC_ALIGN(16) ULONG ramfb_primary[1280 * 800];
static unsigned scratch_live, surface_live, ramfb_writes;
static osvgpu_ramfb_config ramfb_shown; /* as last accepted, big endian */
/* Faults: no fw_cfg at all, no DMA, no etc/ramfb, a failed allocation, or a
 * refused DMA write. fw_cfg is absent unless a case asks for it. */
static enum { FWCFG_ABSENT, FWCFG_NO_DMA, FWCFG_NO_RAMFB, FWCFG_NO_SURFACE,
              FWCFG_REFUSES, FWCFG_PRESENT } fwcfg_mode;
static USHORT fwcfg_item;
static ULONG fwcfg_offset, fwcfg_dma_high;

static UCHAR fwcfg_byte(USHORT item, ULONG offset)
{
    static UCHAR directory[4 + 3 * 64];
    if (item == 0)
        return offset < 4 ? (UCHAR)"QEMU"[offset] : 0;
    if (item == 1)
        return offset == 0 ? (fwcfg_mode == FWCFG_NO_DMA ? 1 : 3) : 0;
    if (item == 0x19) {
        static const char *const names[3] = {"etc/e820", "etc/ramfb-other", "etc/ramfb"};
        RtlZeroMemory(directory, sizeof(directory));
        directory[3] = fwcfg_mode == FWCFG_NO_RAMFB ? 2 : 3;
        for (UINT i = 0; i < 3; ++i) {
            UCHAR *entry = directory + 4 + i * 64;
            entry[3] = 28;
            entry[5] = (UCHAR)(0x20 + i);
            for (UINT c = 0; names[i][c]; ++c)
                entry[8 + c] = (UCHAR)names[i][c];
        }
        return offset < sizeof(directory) ? directory[offset] : 0;
    }
    return 0;
}
static UCHAR fwcfg_in8(USHORT port)
{
    CHECK(port == 0x511);
    if (fwcfg_mode == FWCFG_ABSENT)
        return 0xff;
    return fwcfg_byte(fwcfg_item, fwcfg_offset++);
}
static void fwcfg_out16(USHORT port, USHORT value)
{
    CHECK(port == 0x510);
    fwcfg_item = value;
    fwcfg_offset = 0;
}
static void fwcfg_out32(USHORT port, ULONG value)
{
    UCHAR *const scratch = ramfb_second ? ramfb_scratch2 : ramfb_scratch;
    const ULONGLONG scratch_at =
        ramfb_second ? SCRATCH_PHYSICAL + PAGE_SIZE : SCRATCH_PHYSICAL;
    osvgpu_fwcfg_dma *dma = (osvgpu_fwcfg_dma *)scratch;
    if (port == 0x514) {
        fwcfg_dma_high = RtlUlongByteSwap(value);
        return;
    }
    CHECK(port == 0x518 && (ramfb_second ? scratch2_live : scratch_live));
    CHECK((((ULONGLONG)fwcfg_dma_high << 32) | RtlUlongByteSwap(value)) == scratch_at);
    /* select etc/ramfb (item 0x22) and write the 28-byte description */
    CHECK(RtlUlongByteSwap(dma->control) == ((0x22u << 16) | 0x18u));
    CHECK(RtlUlongByteSwap(dma->length) == 28);
    CHECK(RtlUlonglongByteSwap(dma->address) == scratch_at + 64);
    if (fwcfg_mode == FWCFG_REFUSES) {
        dma->control = RtlUlongByteSwap(1);
        return;
    }
    RtlCopyMemory(&ramfb_shown, scratch + 64, sizeof(ramfb_shown));
    ++ramfb_writes;
    dma->control = 0;
}
static PVOID ramfb_allocate(SIZE_T bytes, MEMORY_CACHING_TYPE cache)
{
    unsigned *const scratch = ramfb_second ? &scratch2_live : &scratch_live;
    unsigned *const surface = ramfb_second ? &surface2_live : &surface_live;
    ULONG *const pixels = ramfb_second ? ramfb_surface2 : ramfb_surface;
    CHECK(cache == MmCached);
    if (bytes == PAGE_SIZE) {
        CHECK(!*scratch);
        *scratch = 1;
        return ramfb_second ? ramfb_scratch2 : ramfb_scratch;
    }
    CHECK(bytes == SURFACE_BYTES && !*surface);
    if (fwcfg_mode == FWCFG_NO_SURFACE)
        return NULL;
    *surface = 1;
    RtlFillMemory(pixels, SURFACE_BYTES, 0xee);
    return pixels;
}
static PHYSICAL_ADDRESS ramfb_physical(PVOID address)
{
    PHYSICAL_ADDRESS physical;
    if (address == ramfb_scratch)
        physical.QuadPart = SCRATCH_PHYSICAL;
    else if (address == ramfb_scratch2)
        physical.QuadPart = SCRATCH_PHYSICAL + PAGE_SIZE;
    else if (address == (PVOID)ramfb_surface)
        physical.QuadPart = SURFACE_PHYSICAL;
    else {
        CHECK(address == (PVOID)ramfb_surface2);
        physical.QuadPart = SECOND_PHYSICAL;
    }
    return physical;
}
static void check_ramfb_shows(ULONGLONG address, ULONG width, ULONG height, ULONG pitch)
{
    CHECK(RtlUlonglongByteSwap(ramfb_shown.address) == address &&
          RtlUlongByteSwap(ramfb_shown.fourcc) == 0x34325258u && !ramfb_shown.flags &&
          RtlUlongByteSwap(ramfb_shown.width) == width &&
          RtlUlongByteSwap(ramfb_shown.height) == height &&
          RtlUlongByteSwap(ramfb_shown.stride) == pitch);
}

static void unmap_bar(PVOID address, SIZE_T size)
{
    if (address == post_framebuffer) {
        CHECK(size == sizeof(post_framebuffer) && !post_mutex_depth);
        /* A bugcheck now must not draw through the mapping that is going. */
        CHECK(adapter.post.view != (PUCHAR)address);
        CHECK(adapter.post.thread == NULL);
        ++post_unmaps;
        return;
    }
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
    CHECK(!capture_held);
#endif
    CHECK(address == &bar && size == 1 && !unmaps && waits == 2);
    CHECK(adapter.dxgk.DeviceHandle == &adapter);
    ++unmaps;
}

/* What a bugcheck does first: Windows asks the miniport for the display, and
 * draws into it if it gets it. */
static void check_no_system_display(void)
{
    PDXGKDDI_SYSTEM_DISPLAY_ENABLE enable = osvgpu_wddm_system_display_enable;
    UINT width, height;
    D3DDDIFORMAT format;

    CHECK(enable(&adapter, 0, NULL, &width, &height, &format) ==
          STATUS_NOT_SUPPORTED);
}

static void free_page(PVOID address)
{
    if (address == ramfb_scratch) {
        CHECK(scratch_live);
        scratch_live = 0;
        return;
    }
    if (address == ramfb_scratch2) {
        CHECK(scratch2_live);
        scratch2_live = 0;
        return;
    }
    if (address == (PVOID)ramfb_surface2) {
        CHECK(surface2_live && !post_mutex_depth && adapter.post.thread == NULL);
        check_no_system_display();
        surface2_live = 0;
        return;
    }
    if (address == (PVOID)ramfb_surface) {
        CHECK(surface_live && !post_mutex_depth && adapter.post.thread == NULL);
        /* A bugcheck at this instant must not be offered the buffer. */
        check_no_system_display();
        surface_live = 0;
        return;
    }
    CHECK(address == &message && !adapter.message_published && unmaps == 1);
    ++pages;
}

static void free_item(PIO_WORKITEM item)
{
    CHECK(!adapter.dxgk.DeviceHandle && !adapter.bar0 && waits == 2);
    CHECK((items == 0 && item == (PIO_WORKITEM)&snapshot) ||
          (items == 1 && item == (PIO_WORKITEM)&timeout));
    ++items;
}

static osvgpu_wddm_allocation private_backing;
static HANDLE resident_handles[16];
static unsigned allocation_count, allocation_frees;
static BOOLEAN private_backing_live, resident_handles_live;
static BOOLEAN remote_backing_live;

static NTSTATUS mock_free_gpu_backing(osvgpu_wddm_adapter *context, osvgpu_wddm_allocation *allocation)
{
    CHECK(context == &adapter && allocation == &private_backing);
    CHECK(adapter.bar0 != NULL && !lock_depth && private_backing_live);
    CHECK(remote_backing_live);
    remote_backing_live = FALSE;
    return STATUS_SUCCESS;
}

static void osvgpu_wddm_release_allocation_backing(osvgpu_wddm_allocation *allocation)
{
    CHECK(allocation == &private_backing && private_backing_live);
    CHECK(!remote_backing_live && !lock_depth);
}

static void free_context(PVOID context, ULONG tag)
{
    if (context == &private_backing || context == resident_handles) {
        BOOLEAN *live = context == &private_backing ?
            &private_backing_live : &resident_handles_live;
        CHECK(tag == OSVGPU_WDDM_ALLOCATION_TAG && *live && !lock_depth);
        *live = FALSE;
        ++allocation_frees;
        return;
    }
    if (context == post_scratch) {
        CHECK(tag == OSVGPU_WDDM_TAG);
        ++post_line_frees;
        return;
    }
    CHECK(context == &adapter && tag == OSVGPU_WDDM_TAG && items == 2);
    CHECK(contexts++ == 0);
}

static void mock_system_time(PLARGE_INTEGER time)
{
    time->QuadPart = 1;
}

static ULONG64 query_interrupt_time(PULONG64 qpc)
{
    *qpc = 0;
    return clock_ticks;
}

static BOOLEAN set_timer(PEX_TIMER timer, LONGLONG delay,
                         LONGLONG interval, PEXT_SET_PARAMETERS params)
{
    CHECK(timer == (PEX_TIMER)&vsync && !params);
    due = delay;
    period = interval;
    ++arms;
    return FALSE; /* Timer was previously inactive, not a failure. */
}

static BOOLEAN cancel_timer(PEX_TIMER timer, PEXT_CANCEL_PARAMETERS params)
{
    CHECK(timer == (PEX_TIMER)&vsync && !params);
    ++cancels;
    return FALSE; /* Model expiry already queued. */
}

static NTSTATUS APIENTRY synchronize(HANDLE device, PKSYNCHRONIZE_ROUTINE report,
                                    PVOID context, ULONG message, PBOOLEAN result)
{
    CHECK(device == &adapter && context == &adapter && message == 0);
    if (fail_synchronize)
        return STATUS_UNSUCCESSFUL;
    *result = report(context);
    return STATUS_SUCCESS;
}

static VOID APIENTRY notify_interrupt(HANDLE device,
                                      DXGKARGCB_NOTIFY_INTERRUPT_DATA *data)
{
    CHECK(device == &adapter && data->InterruptType == DXGK_INTERRUPT_CRTC_VSYNC);
    CHECK(data->CrtcVsync.VidPnTargetId == 0 && data->Flags.Value == 0);
    reported_address = data->CrtcVsync.PhysicalAddress.QuadPart;
    ++reports;
}

static BOOLEAN APIENTRY queue_dpc(HANDLE device)
{
    CHECK(device == &adapter && reports > dpc_requests);
    ++dpc_requests;
    return TRUE;
}

#define VIDPN_HANDLE ((D3DKMDT_HVIDPN)(ULONG_PTR)1)
#define TOPOLOGY_HANDLE ((D3DKMDT_HVIDPNTOPOLOGY)(ULONG_PTR)2)
#define SOURCE_SET ((D3DKMDT_HVIDPNSOURCEMODESET)(ULONG_PTR)3)
#define TARGET_SET ((D3DKMDT_HVIDPNTARGETMODESET)(ULONG_PTR)4)

static SIZE_T num_paths = 1;
static unsigned vidpn_refs;
static D3DKMDT_VIDPN_PRESENT_PATH path = {0};
static D3DKMDT_VIDPN_SOURCE_MODE source_mode = {0};
static D3DKMDT_VIDPN_TARGET_MODE target_mode = {0};
static const DXGKARG_COMMITVIDPN functional = {
    .hFunctionalVidPn = VIDPN_HANDLE, .AffectedVidPnSourceId = D3DDDI_ID_ALL
};

static NTSTATUS APIENTRY get_path_count(D3DKMDT_HVIDPNTOPOLOGY handle, SIZE_T *count)
{
    CHECK(handle == TOPOLOGY_HANDLE);
    *count = num_paths;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY acquire_path(D3DKMDT_HVIDPNTOPOLOGY handle,
                                      const D3DKMDT_VIDPN_PRESENT_PATH **info)
{
    CHECK(handle == TOPOLOGY_HANDLE && num_paths == 1);
    *info = &path;
    ++vidpn_refs;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY release_path(D3DKMDT_HVIDPNTOPOLOGY handle,
                                      const D3DKMDT_VIDPN_PRESENT_PATH *info)
{
    CHECK(handle == TOPOLOGY_HANDLE && info == &path && vidpn_refs > 0);
    --vidpn_refs;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY get_topology(D3DKMDT_HVIDPN handle,
                                      D3DKMDT_HVIDPNTOPOLOGY *topology,
                                      const DXGK_VIDPNTOPOLOGY_INTERFACE **iface)
{
    static const DXGK_VIDPNTOPOLOGY_INTERFACE callbacks = {
        .pfnGetNumPaths = get_path_count,
        .pfnAcquireFirstPathInfo = acquire_path,
        .pfnReleasePathInfo = release_path
    };
    CHECK(handle == VIDPN_HANDLE);
    *topology = TOPOLOGY_HANDLE;
    *iface = &callbacks;
    return STATUS_SUCCESS;
}

/* The mode sets of the constraining VidPN pin nothing when these are set. */
static BOOLEAN source_unpinned, target_unpinned;

static NTSTATUS APIENTRY acquire_source_mode(D3DKMDT_HVIDPNSOURCEMODESET handle,
                                             const D3DKMDT_VIDPN_SOURCE_MODE **mode)
{
    CHECK(handle == SOURCE_SET);
    if (source_unpinned) {
        *mode = NULL;
        return STATUS_SUCCESS;
    }
    *mode = &source_mode;
    ++vidpn_refs;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY release_source_mode(D3DKMDT_HVIDPNSOURCEMODESET handle,
                                             const D3DKMDT_VIDPN_SOURCE_MODE *mode)
{
    CHECK(handle == SOURCE_SET && mode == &source_mode && vidpn_refs > 0);
    --vidpn_refs;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY acquire_target_mode(D3DKMDT_HVIDPNTARGETMODESET handle,
                                             const D3DKMDT_VIDPN_TARGET_MODE **mode)
{
    CHECK(handle == TARGET_SET);
    if (target_unpinned) {
        *mode = NULL;
        return STATUS_SUCCESS;
    }
    *mode = &target_mode;
    ++vidpn_refs;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY release_target_mode(D3DKMDT_HVIDPNTARGETMODESET handle,
                                             const D3DKMDT_VIDPN_TARGET_MODE *mode)
{
    CHECK(handle == TARGET_SET && mode == &target_mode && vidpn_refs > 0);
    --vidpn_refs;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY acquire_source_set(D3DKMDT_HVIDPN handle, UINT id,
                                            D3DKMDT_HVIDPNSOURCEMODESET *set,
                                            const DXGK_VIDPNSOURCEMODESET_INTERFACE **iface)
{
    static const DXGK_VIDPNSOURCEMODESET_INTERFACE callbacks = {
        .pfnAcquirePinnedModeInfo = acquire_source_mode,
        .pfnReleaseModeInfo = release_source_mode
    };
    CHECK(handle == VIDPN_HANDLE && id == 0);
    *set = SOURCE_SET;
    *iface = &callbacks;
    ++vidpn_refs;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY acquire_target_set(D3DKMDT_HVIDPN handle, UINT id,
                                            D3DKMDT_HVIDPNTARGETMODESET *set,
                                            const DXGK_VIDPNTARGETMODESET_INTERFACE **iface)
{
    static const DXGK_VIDPNTARGETMODESET_INTERFACE callbacks = {
        .pfnAcquirePinnedModeInfo = acquire_target_mode,
        .pfnReleaseModeInfo = release_target_mode
    };
    CHECK(handle == VIDPN_HANDLE && id == 0);
    *set = TARGET_SET;
    *iface = &callbacks;
    ++vidpn_refs;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY release_source_set(D3DKMDT_HVIDPN handle,
                                            D3DKMDT_HVIDPNSOURCEMODESET set)
{
    CHECK(handle == VIDPN_HANDLE && set == SOURCE_SET && vidpn_refs > 0);
    --vidpn_refs;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY release_target_set(D3DKMDT_HVIDPN handle,
                                            D3DKMDT_HVIDPNTARGETMODESET set)
{
    CHECK(handle == VIDPN_HANDLE && set == TARGET_SET && vidpn_refs > 0);
    --vidpn_refs;
    return STATUS_SUCCESS;
}

#define NEW_SOURCE_SET ((D3DKMDT_HVIDPNSOURCEMODESET)(ULONG_PTR)5)
#define NEW_TARGET_SET ((D3DKMDT_HVIDPNTARGETMODESET)(ULONG_PTR)6)
#define OFFER_LIMIT 32
static D3DKMDT_VIDPN_SOURCE_MODE offered_sources[OFFER_LIMIT];
static D3DKMDT_VIDPN_TARGET_MODE offered_targets[OFFER_LIMIT];
static unsigned source_adds, target_adds, source_assigns, target_assigns;

static NTSTATUS APIENTRY create_source_info(D3DKMDT_HVIDPNSOURCEMODESET set,
                                            D3DKMDT_VIDPN_SOURCE_MODE **mode)
{
    CHECK(set == NEW_SOURCE_SET && source_adds < OFFER_LIMIT);
    *mode = &offered_sources[source_adds];
    memset(*mode, 0xcc, sizeof(**mode));
    (*mode)->Id = 100 + source_adds;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY add_source_mode(D3DKMDT_HVIDPNSOURCEMODESET set,
                                         D3DKMDT_VIDPN_SOURCE_MODE *mode)
{
    CHECK(set == NEW_SOURCE_SET && mode == &offered_sources[source_adds] &&
          mode->Id == 100 + source_adds);
    ++source_adds;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY create_target_info(D3DKMDT_HVIDPNTARGETMODESET set,
                                            D3DKMDT_VIDPN_TARGET_MODE **mode)
{
    CHECK(set == NEW_TARGET_SET && target_adds < OFFER_LIMIT);
    *mode = &offered_targets[target_adds];
    memset(*mode, 0xcc, sizeof(**mode));
    (*mode)->Id = 200 + target_adds;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY add_target_mode(D3DKMDT_HVIDPNTARGETMODESET set,
                                         D3DKMDT_VIDPN_TARGET_MODE *mode)
{
    CHECK(set == NEW_TARGET_SET && mode == &offered_targets[target_adds] &&
          mode->Id == 200 + target_adds);
    ++target_adds;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY create_source_set(D3DKMDT_HVIDPN handle, UINT id,
    D3DKMDT_HVIDPNSOURCEMODESET *set,
    const DXGK_VIDPNSOURCEMODESET_INTERFACE **iface)
{
    static const DXGK_VIDPNSOURCEMODESET_INTERFACE callbacks = {
        .pfnCreateNewModeInfo = create_source_info,
        .pfnAddMode = add_source_mode
    };
    CHECK(handle == VIDPN_HANDLE && id == 0);
    *set = NEW_SOURCE_SET;
    *iface = &callbacks;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY create_target_set(D3DKMDT_HVIDPN handle, UINT id,
    D3DKMDT_HVIDPNTARGETMODESET *set,
    const DXGK_VIDPNTARGETMODESET_INTERFACE **iface)
{
    static const DXGK_VIDPNTARGETMODESET_INTERFACE callbacks = {
        .pfnCreateNewModeInfo = create_target_info,
        .pfnAddMode = add_target_mode
    };
    CHECK(handle == VIDPN_HANDLE && id == 0);
    *set = NEW_TARGET_SET;
    *iface = &callbacks;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY assign_source_set(D3DKMDT_HVIDPN handle, UINT id,
                                           D3DKMDT_HVIDPNSOURCEMODESET set)
{
    CHECK(handle == VIDPN_HANDLE && id == 0 && set == NEW_SOURCE_SET);
    ++source_assigns;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY assign_target_set(D3DKMDT_HVIDPN handle, UINT id,
                                           D3DKMDT_HVIDPNTARGETMODESET set)
{
    CHECK(handle == VIDPN_HANDLE && id == 0 && set == NEW_TARGET_SET);
    ++target_assigns;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY query_vidpn(D3DKMDT_HVIDPN handle,
                                     DXGK_VIDPN_INTERFACE_VERSION version,
                                     const DXGK_VIDPN_INTERFACE **iface)
{
    static const DXGK_VIDPN_INTERFACE callbacks = {
        .Version = DXGK_VIDPN_INTERFACE_VERSION_V1,
        .pfnGetTopology = get_topology,
        .pfnAcquireSourceModeSet = acquire_source_set,
        .pfnReleaseSourceModeSet = release_source_set,
        .pfnAcquireTargetModeSet = acquire_target_set,
        .pfnReleaseTargetModeSet = release_target_set,
        .pfnCreateNewSourceModeSet = create_source_set,
        .pfnAssignSourceModeSet = assign_source_set,
        .pfnCreateNewTargetModeSet = create_target_set,
        .pfnAssignTargetModeSet = assign_target_set
    };
    CHECK(handle == VIDPN_HANDLE && version == callbacks.Version);
    *iface = &callbacks;
    return STATUS_SUCCESS;
}

static void init_vidpn(void)
{
    adapter.dxgk.DxgkCbQueryVidPnInterface = query_vidpn;
    path.ContentTransformation.Scaling = D3DKMDT_VPPS_IDENTITY;
    path.ContentTransformation.Rotation = D3DKMDT_VPPR_IDENTITY;
    source_mode.Type = D3DKMDT_RMT_GRAPHICS;
    source_mode.Format.Graphics.PrimSurfSize.cx = 800;
    source_mode.Format.Graphics.PrimSurfSize.cy = 600;
    source_mode.Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
    target_mode.VideoSignalInfo = (D3DKMDT_VIDEO_SIGNAL_INFO){
        .ActiveSize = {800, 600}, .TotalSize = {1056, 628},
        .VSyncFreq = {60, 1}, .HSyncFreq = {37680, 1}, .PixelRate = 39790080,
        .ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE
    };
}

static void check_vidpn_timing(void)
{
    PDXGKDDI_COMMITVIDPN commit = osvgpu_wddm_commit_vidpn;
    PDXGKDDI_GETSCANLINE scan = osvgpu_wddm_get_scanline;
    PDXGKDDI_CONTROLINTERRUPT control = osvgpu_wddm_control_interrupt;
    PDXGKDDI_SETVIDPNSOURCEVISIBILITY visibility = osvgpu_wddm_set_vidpn_source_visibility;
    PDXGKDDI_SETVIDPNSOURCEADDRESS bind = osvgpu_wddm_set_vidpn_source_address;
    DXGKARG_SETVIDPNSOURCEVISIBILITY visible = { .Visible = TRUE };
    DXGKARG_SETVIDPNSOURCEADDRESS address = {.PrimarySegment = OSVGPU_APERTURE_SEGMENT_ID};
    DXGKARG_COMMITVIDPN power = functional;
    DXGKARG_GETSCANLINE scanline = {0};
    osvgpu_wddm_allocation primary = {0};
    D3DKMDT_VIDEO_SIGNAL_INFO nominal, *signal = &target_mode.VideoSignalInfo;
    UCHAR edid[128];
    DXGK_DEVICE_DESCRIPTOR descriptor = {
        .DescriptorLength = sizeof(edid), .DescriptorBuffer = edid
    };

    RtlZeroMemory(&adapter, sizeof(adapter));
    init_vidpn();
    nominal = *signal;
    adapter.vsync_timer = (PEX_TIMER)&vsync;
    adapter.dxgk.DeviceHandle = &adapter;
    adapter.dxgk.DxgkCbSynchronizeExecution = synchronize;
    adapter.dxgk.DxgkCbNotifyInterrupt = notify_interrupt;
    adapter.dxgk.DxgkCbQueueDpc = queue_dpc;

    CHECK(osvgpu_wddm_query_device_descriptor(&adapter, 0, &descriptor) == STATUS_SUCCESS);
    const UCHAR *dtd = edid + 54;
    signal->ActiveSize.cx = dtd[2] | ((dtd[4] & 0xf0) << 4);
    signal->ActiveSize.cy = dtd[5] | ((dtd[7] & 0xf0) << 4);
    signal->TotalSize.cx = signal->ActiveSize.cx + (dtd[3] | ((dtd[4] & 0xf) << 8));
    signal->TotalSize.cy = signal->ActiveSize.cy + (dtd[6] | ((dtd[7] & 0xf) << 8));
    signal->PixelRate = (dtd[0] | (dtd[1] << 8)) * 10000u;
    signal->VSyncFreq.Numerator = (UINT)signal->PixelRate;
    signal->VSyncFreq.Denominator = signal->TotalSize.cx * signal->TotalSize.cy;
    signal->HSyncFreq.Numerator = (UINT)signal->PixelRate;
    signal->HSyncFreq.Denominator = signal->TotalSize.cx;
    CHECK(!(dtd[17] & 0x80));
    D3DKMDT_VIDEO_SIGNAL_INFO edid_signal = *signal;
    CHECK(commit(&adapter, &functional) == STATUS_SUCCESS);
    CHECK(!vidpn_refs);
    CHECK(control(&adapter, DXGK_INTERRUPT_CRTC_VSYNC, TRUE) == STATUS_SUCCESS);
    CHECK(period == (OSVGPU_INTERNAL_VSYNC_ONESHOT ? 0 : 165792) && due == -158400 && arms == 1);
    clock_ticks = 158399;
    CHECK(scan(&adapter, &scanline) == STATUS_SUCCESS);
    CHECK(!scanline.InVerticalBlank && scanline.ScanLine == 599);
    ++clock_ticks;
    CHECK(scan(&adapter, &scanline) == STATUS_SUCCESS);
    CHECK(scanline.InVerticalBlank && scanline.ScanLine == 600);

    primary.magic = OSVGPU_WDDM_ALLOCATION_MAGIC;
    primary.desc.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    primary.desc.allocation_bytes = PAGE_SIZE;
    primary.backing_system_address = &primary;
    address.hAllocation = &primary;
    address.PrimaryAddress.QuadPart = 0x1234000;
    CHECK(bind(&adapter, &address) == STATUS_SUCCESS);
    CHECK(visibility(&adapter, &visible) == STATUS_SUCCESS);
    visible.Visible = FALSE;
    const unsigned before_hide = lock_acquires;
    CHECK(visibility(&adapter, &visible) == STATUS_SUCCESS);
    CHECK(lock_acquires == before_hide + 1 && !lock_depth);
    CHECK(!adapter.display_source_visible);
    /* A hidden source still reports the address it would scan. */
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 1 && reported_address == 0x1234000);
    CHECK(osvgpu_wddm_primary_allocation(&adapter.primary_binding) == &primary &&
          osvgpu_wddm_primary_offset(&adapter.primary_binding) == 0x1234000);
    visible.Visible = TRUE;
    CHECK(visibility(&adapter, &visible) == STATUS_SUCCESS);

    /* MMIO flip: the armed address is scanned and reported from the next
     * vblank, not before, and the arm takes no lock. */
    static osvgpu_wddm_allocation flipped;
    flipped = primary;
    static DXGKARG_SETVIDPNSOURCEADDRESS flip;
    flip = address;
    const unsigned before_flip = lock_acquires;
    flip.hAllocation = &flipped;
    flip.PrimaryAddress.QuadPart = 0x2345000;
    flip.ContextCount = 1;
    flip.Flags.Value = 0;
    flip.Flags.FlipOnNextVSync = 1;
    CHECK(bind(&adapter, &flip) == STATUS_SUCCESS);
    CHECK(lock_acquires == before_flip && adapter.flip_arm_count == 1);
    CHECK(osvgpu_wddm_primary_allocation(&adapter.primary_binding) == &primary &&
          osvgpu_wddm_primary_offset(&adapter.primary_binding) == 0x1234000);
    clock_ticks += adapter.display_frame_period;
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 2 && reported_address == 0x2345000);
    CHECK(adapter.flip_latch_count == 1 &&
          osvgpu_wddm_primary_allocation(&adapter.primary_binding) == &flipped);
    /* Flip back; an immediate flip is scanned without waiting. */
    flip.hAllocation = &primary;
    flip.PrimaryAddress.QuadPart = 0x1234000;
    flip.Flags.Value = 0;
    flip.Flags.FlipImmediate = 1;
    const unsigned before_immediate = lock_acquires;
    CHECK(bind(&adapter, &flip) == STATUS_SUCCESS);
    CHECK(lock_acquires == before_immediate && adapter.flip_latch_count == 1);
    CHECK(osvgpu_wddm_primary_allocation(&adapter.primary_binding) == &primary &&
          osvgpu_wddm_primary_offset(&adapter.primary_binding) == 0x1234000);

    /* DxgKrnl delivers flips through MPO3: one enabled plane reaches the same
     * latch, without a lock, and the same allocation checks. */
    {
        static DXGK_PRIMARYCONTEXTDATA context;
        static DXGK_PRIMARYCONTEXTDATA *contexts[] = {&context};
        static DXGK_MULTIPLANE_OVERLAY_PLANE3 plane;
        static DXGK_MULTIPLANE_OVERLAY_PLANE3 *planes[] = {&plane};
        static DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 mpo;
        context.hAllocation = (HANDLE)&flipped;
        context.SegmentId = (WORD)address.PrimarySegment;
        context.SegmentAddress.QuadPart = 0x2345000;
        plane.InputFlags.Enabled = 1;
        plane.ContextCount = 1;
        plane.ppContextData = contexts;
        plane.PlaneAttributes.SrcRect.right = plane.PlaneAttributes.DstRect.right = 800;
        plane.PlaneAttributes.SrcRect.bottom = plane.PlaneAttributes.DstRect.bottom = 600;
        mpo.PlaneCount = 1;
        mpo.ppPlanes = planes;
        const unsigned before_mpo = lock_acquires;
        const LONG arms_before = adapter.flip_arm_count;
        CHECK(osvgpu_wddm_set_source_address_mpo3(&adapter, &mpo) == STATUS_SUCCESS);
        CHECK(lock_acquires == before_mpo && adapter.flip_arm_count == arms_before + 1);
        CHECK(osvgpu_wddm_primary_allocation(&adapter.primary_binding) == &primary);
        CHECK(osvgpu_wddm_flip_latch_vblank(&adapter.flip_latch, &adapter.primary_binding));
        CHECK(osvgpu_wddm_primary_allocation(&adapter.primary_binding) == &flipped &&
              osvgpu_wddm_primary_offset(&adapter.primary_binding) == 0x2345000);
        context.SegmentId++;
        CHECK(osvgpu_wddm_set_source_address_mpo3(&adapter, &mpo) == STATUS_INVALID_PARAMETER);
        CHECK(!osvgpu_wddm_flip_latch_vblank(&adapter.flip_latch, &adapter.primary_binding));
        context.SegmentId--;
        context.hAllocation = (HANDLE)&primary;
        context.SegmentAddress.QuadPart = 0x1234000;
        plane.InputFlags.FlipImmediate = 1;
        CHECK(osvgpu_wddm_set_source_address_mpo3(&adapter, &mpo) == STATUS_SUCCESS);
        CHECK(lock_acquires == before_mpo);
        CHECK(osvgpu_wddm_primary_allocation(&adapter.primary_binding) == &primary &&
              osvgpu_wddm_primary_offset(&adapter.primary_binding) == 0x1234000);
    }

    signal->TotalSize.cy++;
    CHECK(commit(&adapter, &functional) == STATUS_NOT_SUPPORTED);
    CHECK(!vidpn_refs && arms == 1 + 2 * OSVGPU_INTERNAL_VSYNC_ONESHOT && !cancels && period == (OSVGPU_INTERNAL_VSYNC_ONESHOT ? 0 : 165792));
    CHECK(osvgpu_wddm_primary_offset(&adapter.primary_binding) == 0x1234000 &&
          osvgpu_wddm_primary_allocation(&adapter.primary_binding) == &primary);
    clock_ticks += adapter.display_frame_period;
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 3 && reported_address == 0x1234000);

    *signal = nominal;
    CHECK(commit(&adapter, &functional) == STATUS_SUCCESS);
    CHECK(!vidpn_refs && period == (OSVGPU_INTERNAL_VSYNC_ONESHOT ? 0 : 166667) && arms == 2 + 3 * OSVGPU_INTERNAL_VSYNC_ONESHOT && due < 0);
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 3);
    clock_ticks += -due;
    CHECK(scan(&adapter, &scanline) == STATUS_SUCCESS);
    CHECK(scanline.InVerticalBlank && scanline.ScanLine == 600);
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 4);

    power.Flags.PathPowerTransition = TRUE;
    power.Flags.PathPoweredOff = TRUE;
    CHECK(commit(&adapter, &power) == STATUS_SUCCESS);
    CHECK(!vidpn_refs && cancels == 1 && !adapter.display_mode_active);
    CHECK(osvgpu_wddm_primary_allocation(&adapter.primary_binding) == &primary &&
          osvgpu_wddm_primary_offset(&adapter.primary_binding) == 0x1234000);
    CHECK(scan(&adapter, &scanline) == STATUS_DEVICE_NOT_READY);
    clock_ticks += adapter.display_frame_period;
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 4);
    power.Flags.PathPoweredOff = FALSE;
    CHECK(commit(&adapter, &power) == STATUS_SUCCESS);
    CHECK(!vidpn_refs && period == (OSVGPU_INTERNAL_VSYNC_ONESHOT ? 0 : 166667) && arms == 3 + 4 * OSVGPU_INTERNAL_VSYNC_ONESHOT);
    CHECK(osvgpu_wddm_primary_allocation(&adapter.primary_binding) == &primary &&
          osvgpu_wddm_primary_offset(&adapter.primary_binding) == 0x1234000);
    clock_ticks += -due;
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 5 && reported_address == 0x1234000);

    visible.Visible = TRUE;
    CHECK(visibility(&adapter, &visible) == STATUS_SUCCESS);
    num_paths = 0;
    CHECK(commit(&adapter, &functional) == STATUS_SUCCESS);
    CHECK(!vidpn_refs && cancels == 2 && !adapter.display_mode_active);
    CHECK(!adapter.display_source_visible && !osvgpu_wddm_primary_allocation(&adapter.primary_binding) &&
          !osvgpu_wddm_primary_offset(&adapter.primary_binding));
    CHECK(scan(&adapter, &scanline) == STATUS_DEVICE_NOT_READY);
    clock_ticks += adapter.display_frame_period;
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 5 && dpc_requests == 5);

    num_paths = 1;
    *signal = edid_signal;
    CHECK(commit(&adapter, &functional) == STATUS_SUCCESS);
    CHECK(!vidpn_refs && period == (OSVGPU_INTERNAL_VSYNC_ONESHOT ? 0 : 165792) && arms == 4 + 5 * OSVGPU_INTERNAL_VSYNC_ONESHOT);
    clock_ticks += -due;
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 6 && dpc_requests == 6 && reported_address == 0);
    CHECK(!adapter.display_source_visible && !osvgpu_wddm_primary_allocation(&adapter.primary_binding));

    signal->VSyncFreq.Numerator = 62500;
    signal->VSyncFreq.Denominator = 10362;
    CHECK(commit(&adapter, &functional) == STATUS_NOT_SUPPORTED);
    *signal = edid_signal;
    signal->VSyncFreq.Numerator = 625000;
    signal->VSyncFreq.Denominator = 10362;
    CHECK(commit(&adapter, &functional) == STATUS_SUCCESS);
    CHECK(period == (OSVGPU_INTERNAL_VSYNC_ONESHOT ? 0 : 165792) && arms == 4 + 6 * OSVGPU_INTERNAL_VSYNC_ONESHOT);

    signal->ScanLineOrdering = D3DDDI_VSSLO_INTERLACED_UPPERFIELDFIRST;
    CHECK(commit(&adapter, &functional) == STATUS_NOT_SUPPORTED);
    *signal = edid_signal;
    signal->VSyncFreq.Denominator = 0;
    CHECK(commit(&adapter, &functional) == STATUS_NOT_SUPPORTED);
    *signal = edid_signal;
    signal->PixelRate++;
    CHECK(commit(&adapter, &functional) == STATUS_NOT_SUPPORTED);
    *signal = edid_signal;
    signal->TotalSize.cx++;
    CHECK(commit(&adapter, &functional) == STATUS_NOT_SUPPORTED);
    CHECK(!vidpn_refs && period == (OSVGPU_INTERNAL_VSYNC_ONESHOT ? 0 : 165792) && arms == 4 + 6 * OSVGPU_INTERNAL_VSYNC_ONESHOT);

    *signal = nominal;
    signal->PixelRate = 40000000;
    CHECK(commit(&adapter, &functional) == STATUS_NOT_SUPPORTED);
    *signal = edid_signal;
    signal->HSyncFreq.Numerator = 1;
    signal->HSyncFreq.Denominator = 1;
    CHECK(commit(&adapter, &functional) == STATUS_NOT_SUPPORTED);
    signal->HSyncFreq.Denominator = 0;
    CHECK(commit(&adapter, &functional) == STATUS_NOT_SUPPORTED);
    CHECK(!vidpn_refs && period == (OSVGPU_INTERNAL_VSYNC_ONESHOT ? 0 : 165792) && arms == 4 + 6 * OSVGPU_INTERNAL_VSYNC_ONESHOT);

    *signal = edid_signal;
    primary.is_primary = TRUE;
    osvgpu_wddm_allocation replacement = primary;
    CHECK(bind(&adapter, &address) == STATUS_SUCCESS);
    DXGKARG_COMMITVIDPN rebinding = functional;
    rebinding.hPrimaryAllocation = &primary;
    CHECK(commit(&adapter, &rebinding) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_primary_offset(&adapter.primary_binding) == 0x1234000);
    rebinding.hPrimaryAllocation = &replacement;
    CHECK(commit(&adapter, &rebinding) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_primary_allocation(&adapter.primary_binding) == &replacement && osvgpu_wddm_primary_offset(&adapter.primary_binding) == 0);
    address.hAllocation = &replacement;
    address.PrimaryAddress.QuadPart = 0x1345000;
    CHECK(bind(&adapter, &address) == STATUS_SUCCESS);
    visible.Visible = TRUE;
    CHECK(visibility(&adapter, &visible) == STATUS_SUCCESS);
    clock_ticks += adapter.display_frame_period;
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reported_address == 0x1345000);
    puts("CommitVidPn replacement invalidates old offset, legacy bind publishes new offset");

    clock_ticks = arms = cancels = reports = dpc_requests = 0;
    printf("WDDM EDID commit, refresh switch, visibility, power and withdrawal passed\n");
}

static unsigned source_address_events;
static osvgpu_wddm_source_address_event source_address_event;

static VOID APIENTRY capture_source_address(const GUID *guid, UCHAR type,
    USHORT bytes, PVOID data)
{
    CHECK(!memcmp(guid, &osvgpu_wddm_source_address_event_guid, sizeof(*guid)));
    CHECK(!lock_depth && type == 1 && bytes == sizeof(source_address_event));
    RtlCopyMemory(&source_address_event, data, bytes);
    CHECK(source_address_event.version == 1 && source_address_event.bytes == bytes &&
          source_address_event.begin_qpc < source_address_event.end_qpc);
    ++source_address_events;
}

static void check_vsync(void)
{
    PDXGKDDI_CONTROLINTERRUPT control = osvgpu_wddm_control_interrupt;
    PDXGKDDI_GETSCANLINE scan = osvgpu_wddm_get_scanline;
    PDXGKDDI_SETVIDPNSOURCEADDRESS bind = osvgpu_wddm_set_vidpn_source_address;
    PDXGKDDI_COMMITVIDPN commit = osvgpu_wddm_commit_vidpn;
    DXGKARG_GETSCANLINE scanline = {0};
    DXGKARG_SETVIDPNSOURCEADDRESS address = {.PrimarySegment = OSVGPU_APERTURE_SEGMENT_ID};
    DXGKARG_COMMITVIDPN empty = {0};
    osvgpu_wddm_allocation first = {0}, second = {0};

    RtlZeroMemory(&adapter, sizeof(adapter));
    adapter.vsync_timer = (PEX_TIMER)&vsync;
    adapter.dxgk.DeviceHandle = &adapter;
    adapter.dxgk.DxgkCbSynchronizeExecution = synchronize;
    adapter.dxgk.DxgkCbNotifyInterrupt = notify_interrupt;
    adapter.dxgk.DxgkCbQueueDpc = queue_dpc;
    CHECK(control(&adapter, DXGK_INTERRUPT_DMA_COMPLETED, TRUE) == STATUS_NOT_IMPLEMENTED);
    CHECK(!arms);
    init_vidpn();
    CHECK(commit(&adapter, &functional) == STATUS_SUCCESS);
    CHECK(!vidpn_refs);
    CHECK(control(&adapter, DXGK_INTERRUPT_CRTC_VSYNC, TRUE) == STATUS_SUCCESS);
    CHECK(period == (OSVGPU_INTERNAL_VSYNC_ONESHOT ? 0 : 166667) && due < 0);
    clock_ticks = -due - 1;
    CHECK(scan(&adapter, &scanline) == STATUS_SUCCESS);
    CHECK(!scanline.InVerticalBlank && scanline.ScanLine == 599);
    ++clock_ticks;
    CHECK(scan(&adapter, &scanline) == STATUS_SUCCESS);
    CHECK(scanline.InVerticalBlank && scanline.ScanLine == 600);
    scanline.VidPnTargetId = 1;
    CHECK(scan(&adapter, &scanline) == STATUS_INVALID_PARAMETER);
    /* Exercise source-address rebind on the committed path. */
    first.magic = second.magic = OSVGPU_WDDM_ALLOCATION_MAGIC;
    first.desc.format = second.desc.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    first.desc.allocation_bytes = second.desc.allocation_bytes = PAGE_SIZE;
    first.backing_system_address = &first;
    second.backing_system_address = &second;
    DXGKARG_SETVIDPNSOURCEVISIBILITY visible = {.Visible = TRUE};
    CHECK(osvgpu_wddm_set_vidpn_source_visibility(&adapter, &visible) == STATUS_SUCCESS);
    address.hAllocation = &first;
    address.PrimaryAddress.QuadPart = 0x1234000;
    CHECK(bind(&adapter, &address) == STATUS_SUCCESS);
    clock_ticks += adapter.display_frame_period;
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 1 && dpc_requests == 1 && reported_address == 0x1234000);
    CHECK(adapter.vsync_report_count == 1 && adapter.vsync_callback_ran);
    adapter.dxgk.DxgkCbLogEtwEvent = capture_source_address;
    osvgpu_wddm_informational_etw_enabled = 1;
    address.hAllocation = &second;
    address.PrimaryAddress.QuadPart = 0x987000;
    CHECK(bind(&adapter, &address) == STATUS_SUCCESS);
    CHECK(source_address_events == 1 && source_address_event.status == STATUS_SUCCESS &&
          source_address_event.requested_address == 0x987000);
    address.VidPnSourceId = 1;
    address.PrimaryAddress.QuadPart = 0xabcdef000LL;
    CHECK(bind(&adapter, &address) == STATUS_INVALID_PARAMETER);
    CHECK(source_address_events == 2 &&
          source_address_event.status == (ULONG)STATUS_INVALID_PARAMETER &&
          source_address_event.source_id == 1 &&
          source_address_event.requested_address == 0xabcdef000LL);
    osvgpu_wddm_informational_etw_enabled = 0;
    CHECK(control(&adapter, DXGK_INTERRUPT_CRTC_VSYNC, TRUE) == STATUS_SUCCESS);
    CHECK(arms == 1 + OSVGPU_INTERNAL_VSYNC_ONESHOT);
    /* A late callback coalesces three deadlines. The next one-shot must
     * target the original raster phase, without inheriting the delay. */
    clock_ticks += 3 * adapter.display_frame_period + 2500;
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 2 && dpc_requests == 2 && reported_address == 0x987000);
    if (OSVGPU_INTERNAL_VSYNC_ONESHOT)
        CHECK(due == -(LONGLONG)(adapter.display_frame_period - 2500) &&
              clock_ticks - due == adapter.vsync_next_report);

    CHECK(control(&adapter, DXGK_INTERRUPT_CRTC_VSYNC, FALSE) == STATUS_SUCCESS);
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 2 && cancels == 1);
    CHECK(control(&adapter, DXGK_INTERRUPT_CRTC_VSYNC, TRUE) == STATUS_SUCCESS);
    CHECK(arms == 2 + 2 * OSVGPU_INTERNAL_VSYNC_ONESHOT);
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 2); /* Old expiry before the new deadline. */

    fail_synchronize = TRUE;
    clock_ticks += adapter.display_frame_period;
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 2 && dpc_requests == 2 && adapter.vsync_report_count == 2);
    CHECK(adapter.vsync_notify_status == STATUS_UNSUCCESSFUL && !adapter.vsync_callback_ran);
    fail_synchronize = FALSE;

    CHECK(commit(&adapter, &empty) == STATUS_SUCCESS);
    CHECK(!adapter.display_mode_active && !osvgpu_wddm_primary_offset(&adapter.primary_binding) &&
          !osvgpu_wddm_primary_allocation(&adapter.primary_binding));
    clock_ticks += adapter.display_frame_period;
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 2 && dpc_requests == 2);

    adapter.display_mode_active = 1;
    osvgpu_wddm_stop_vsync(&adapter);
    CHECK(timers == 1 && !adapter.vsync_timer);
    CHECK(control(&adapter, DXGK_INTERRUPT_CRTC_VSYNC, TRUE) == STATUS_DEVICE_NOT_READY);
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 2 && dpc_requests == 2 && arms == 2 + 3 * OSVGPU_INTERNAL_VSYNC_ONESHOT);
    printf("WDDM synthetic vblank phase, rebind, accounting and timer detach passed\n");
}

static const ULONG expected_modes[][3] = {
    {800, 600, 60}, {1024, 768, 60}, {1280, 800, 60}, {1920, 1080, 60},
#if OSVGPU_INTERNAL_MODE_LIST
    {1280, 720, 60},
    {2560, 1440, 60},
    {3840, 2160, 60},
    {1600, 900, 60},
    {1920, 1200, 60},
    {2560, 1600, 60},
    {1920, 1080, 30},
    {1920, 1080, 120},
    {1280, 720, 30},
    {1280, 720, 120},
    {2560, 1440, 30},
    {2560, 1440, 120},
    {3840, 2160, 30},
    {1600, 900, 30},
    {1600, 900, 120},
#endif
};
#define EXPECTED_MODES ARRAYSIZE(expected_modes)
#define EXPECTED_SIZES (OSVGPU_INTERNAL_MODE_LIST ? 10u : 4u)

static void check_signal(const D3DKMDT_VIDEO_SIGNAL_INFO *signal, unsigned mode)
{
    CHECK(signal->ActiveSize.cx == expected_modes[mode][0] &&
          signal->ActiveSize.cy == expected_modes[mode][1]);
    CHECK(signal->TotalSize.cx > signal->ActiveSize.cx &&
          signal->TotalSize.cy > signal->ActiveSize.cy);
    const ULONG hz = expected_modes[mode][2];
    CHECK(signal->VSyncFreq.Numerator == hz && signal->VSyncFreq.Denominator == 1);
    CHECK(signal->PixelRate ==
          (ULONGLONG)signal->TotalSize.cx * signal->TotalSize.cy * hz);
    CHECK(signal->HSyncFreq.Denominator == 1 &&
          (ULONGLONG)signal->HSyncFreq.Numerator * signal->TotalSize.cx ==
              signal->PixelRate);
    CHECK(signal->ScanLineOrdering == D3DDDI_VSSLO_PROGRESSIVE);
}

/* Runs one cofunctional enumeration; `only` limits what must be offered. */
static void check_cofunc(D3DKMDT_ENUMCOFUNCMODALITY_PIVOT_TYPE pivot,
    BOOLEAN want_sources, BOOLEAN want_targets, int only)
{
    PDXGKDDI_ENUMVIDPNCOFUNCMODALITY cofunc = osvgpu_wddm_enum_vidpn_cofunc_modality;
    DXGKARG_ENUMVIDPNCOFUNCMODALITY args = {
        .hConstrainingVidPn = VIDPN_HANDLE, .EnumPivotType = pivot
    };
    unsigned target_count = 0;
    for (unsigned i = 0; i < EXPECTED_MODES; ++i)
        if (only < 0 || (expected_modes[i][0] == expected_modes[only][0] &&
                         expected_modes[i][1] == expected_modes[only][1]))
            ++target_count;

    source_adds = target_adds = source_assigns = target_assigns = 0;
    CHECK(cofunc(&adapter, &args) == STATUS_SUCCESS);
    CHECK(!vidpn_refs);
    CHECK(source_assigns == want_sources);
    CHECK(target_adds == (want_targets ? target_count : 0) && target_assigns == want_targets);
    const D3DDDIFORMAT formats[] = {
        D3DDDIFMT_A8R8G8B8, D3DDDIFMT_A2B10G10R10, D3DDDIFMT_A16B16G16R16F,
    };
    unsigned source_index = 0;
    for (unsigned mode = 0; want_sources && mode < EXPECTED_SIZES; ++mode) {
        if (only >= 0 && (expected_modes[mode][0] != expected_modes[only][0] ||
                         expected_modes[mode][1] != expected_modes[only][1]))
            continue;
        for (unsigned f = 0; f < (OSVGPU_INTERNAL_HDR_SCANOUT ? RTL_NUMBER_OF(formats) : 1); ++f) {
            const unsigned bpp = f == 2 ? 8 : 4;
            if (f && (ULONGLONG)expected_modes[mode][0] * expected_modes[mode][1] * bpp >
                     OSVGPU_RESOURCE_MAX_BYTES)
                continue;
            CHECK(source_index < source_adds);
            const D3DKMDT_VIDPN_SOURCE_MODE *offered = &offered_sources[source_index++];
            const D3DKMDT_GRAPHICS_RENDERING_FORMAT *format = &offered->Format.Graphics;
            CHECK(offered->Type == D3DKMDT_RMT_GRAPHICS);
            CHECK(format->PrimSurfSize.cx == expected_modes[mode][0] &&
                  format->PrimSurfSize.cy == expected_modes[mode][1]);
            CHECK(format->VisibleRegionSize.cx == format->PrimSurfSize.cx &&
                  format->VisibleRegionSize.cy == format->PrimSurfSize.cy);
            CHECK(format->PixelFormat == formats[f] && format->Stride == format->PrimSurfSize.cx * bpp);
        }
    }
    CHECK(source_index == source_adds);
    unsigned i = 0;
    for (unsigned mode = 0; want_targets && mode < EXPECTED_MODES; ++mode) {
        if (only >= 0 && (expected_modes[mode][0] != expected_modes[only][0] ||
                          expected_modes[mode][1] != expected_modes[only][1]))
            continue;
        check_signal(&offered_targets[i].VideoSignalInfo, mode);
        /* A two-bit enum field: NOTPREFERRED reads back as negative. */
        CHECK((offered_targets[i].Preference & 3) ==
              (mode ? D3DKMDT_MP_NOTPREFERRED : D3DKMDT_MP_PREFERRED));
        CHECK(offered_targets[i].WireFormatAndPreference.Rgb == osvgpu_wddm_rgb_wire_formats());
        ++i;
    }
}

static BOOLEAN supported(void)
{
    PDXGKDDI_ISSUPPORTEDVIDPN is_supported = osvgpu_wddm_is_supported_vidpn;
    DXGKARG_ISSUPPORTEDVIDPN args = { .hDesiredVidPn = VIDPN_HANDLE };
    CHECK(is_supported(&adapter, &args) == STATUS_SUCCESS);
    CHECK(!vidpn_refs);
    return args.IsVidPnSupported;
}

static void pin_sizes(UINT source_cx, UINT source_cy, UINT target_cx, UINT target_cy)
{
    source_mode.Format.Graphics.PrimSurfSize.cx = source_cx;
    source_mode.Format.Graphics.PrimSurfSize.cy = source_cy;
    target_mode.VideoSignalInfo.ActiveSize.cx = target_cx;
    target_mode.VideoSignalInfo.ActiveSize.cy = target_cy;
}

static D3DKMDT_MONITOR_SOURCE_MODE monitor_modes[OFFER_LIMIT];
static unsigned monitor_infos, monitor_adds, monitor_releases;

static NTSTATUS APIENTRY create_monitor_info(D3DKMDT_HMONITORSOURCEMODESET set,
                                             D3DKMDT_MONITOR_SOURCE_MODE **mode)
{
    UNREFERENCED_PARAMETER(set);
    CHECK(monitor_infos < OFFER_LIMIT);
    *mode = &monitor_modes[monitor_infos];
    memset(*mode, 0xcc, sizeof(**mode));
    (*mode)->Id = 300 + monitor_infos++;
    return STATUS_SUCCESS;
}

/* The first mode is already there from the EDID. */
static NTSTATUS APIENTRY add_monitor_mode(D3DKMDT_HMONITORSOURCEMODESET set,
                                          D3DKMDT_MONITOR_SOURCE_MODE *mode)
{
    UNREFERENCED_PARAMETER(set);
    CHECK(mode == &monitor_modes[monitor_infos - 1]);
    ++monitor_adds;
    return monitor_adds == 1 ? STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET :
        STATUS_SUCCESS;
}

static NTSTATUS APIENTRY release_monitor_info(D3DKMDT_HMONITORSOURCEMODESET set,
    const D3DKMDT_MONITOR_SOURCE_MODE *mode)
{
    UNREFERENCED_PARAMETER(set);
    CHECK(mode == &monitor_modes[0]);
    ++monitor_releases;
    return STATUS_SUCCESS;
}

static void check_display_modes(void)
{
    PDXGKDDI_COMMITVIDPN commit = osvgpu_wddm_commit_vidpn;
    PDXGKDDI_GETSCANLINE scan = osvgpu_wddm_get_scanline;
    PDXGKDDI_CONTROLINTERRUPT control = osvgpu_wddm_control_interrupt;
    PDXGKDDI_RECOMMENDMONITORMODES recommend = osvgpu_wddm_recommend_monitor_modes;
    static const DXGK_MONITORSOURCEMODESET_INTERFACE monitor_set = {
        .pfnCreateNewModeInfo = create_monitor_info,
        .pfnAddMode = add_monitor_mode,
        .pfnReleaseModeInfo = release_monitor_info
    };
    DXGKARG_RECOMMENDMONITORMODES monitor = {
        .pMonitorSourceModeSetInterface = &monitor_set
    };
    DXGKARG_GETSCANLINE scanline = {0};

    RtlZeroMemory(&adapter, sizeof(adapter));
    init_vidpn();
    adapter.vsync_timer = (PEX_TIMER)&vsync;
    adapter.dxgk.DeviceHandle = &adapter;
    adapter.dxgk.DxgkCbQueryVidPnInterface = query_vidpn;

    /* Nothing pinned: every mode on both sides, in table order. */
    source_unpinned = target_unpinned = TRUE;
    check_cofunc(D3DKMDT_EPT_NOPIVOT, TRUE, TRUE, -1);
    /* A pivot's own set is left alone. */
    check_cofunc(D3DKMDT_EPT_VIDPNSOURCE, FALSE, TRUE, -1);
    check_cofunc(D3DKMDT_EPT_VIDPNTARGET, TRUE, FALSE, -1);
    CHECK(supported());
    /* A pinned side limits the other one to its size. */
    for (unsigned i = 0; i < EXPECTED_SIZES; ++i) {
        pin_sizes(expected_modes[i][0], expected_modes[i][1],
                  expected_modes[i][0], expected_modes[i][1]);
        source_unpinned = FALSE;
        target_unpinned = TRUE;
        check_cofunc(D3DKMDT_EPT_NOPIVOT, FALSE, TRUE, i);
        CHECK(supported());
        source_unpinned = TRUE;
        target_unpinned = FALSE;
        check_cofunc(D3DKMDT_EPT_NOPIVOT, TRUE, FALSE, i);
        CHECK(supported());
        source_unpinned = FALSE;
        check_cofunc(D3DKMDT_EPT_NOPIVOT, FALSE, FALSE, i);
        CHECK(supported());
    }
    pin_sizes(1920, 1080, 800, 600);
    CHECK(!supported()); /* no scaling */
    pin_sizes(1280, 720, 1280, 720);
    CHECK(supported() == !!OSVGPU_INTERNAL_MODE_LIST);
    target_unpinned = TRUE;
    CHECK(supported() == !!OSVGPU_INTERNAL_MODE_LIST);
    source_unpinned = target_unpinned = FALSE;

    CHECK(recommend(&adapter, &monitor) == STATUS_SUCCESS);
    CHECK(monitor_infos == EXPECTED_MODES && monitor_adds == EXPECTED_MODES &&
          monitor_releases == 1);
    for (unsigned i = 0; i < EXPECTED_MODES; ++i) {
        check_signal(&monitor_modes[i].VideoSignalInfo, i);
        CHECK(monitor_modes[i].Id == 300 + i &&
              monitor_modes[i].Origin == D3DKMDT_MCO_DRIVER);
        CHECK(monitor_modes[i].Preference ==
              (i ? D3DKMDT_MP_NOTPREFERRED : D3DKMDT_MP_PREFERRED));
    }

    if (OSVGPU_INTERNAL_MODE_LIST) {
        static UCHAR edid[384];
        DXGK_DEVICE_DESCRIPTOR descriptor = {.DescriptorLength = sizeof(edid),
                                             .DescriptorBuffer = edid};
        CHECK(osvgpu_wddm_query_device_descriptor(&adapter, 0, &descriptor) == STATUS_SUCCESS);
        CHECK(edid[126] == 2 && edid[128] == 2 && edid[130] == (OSVGPU_INTERNAL_HDR_SCANOUT ? 15 : 4));
        for (unsigned block = 0; block < 3; ++block) {
            UCHAR checksum = 0;
            for (unsigned i = 0; i < 128; ++i) checksum += edid[block * 128 + i];
            CHECK(!checksum);
        }
        unsigned slot = 0;
        for (unsigned i = 3; i < EXPECTED_MODES; ++i) {
            if (expected_modes[i][1] == 1200 || expected_modes[i][1] == 1600)
                continue;
            const UCHAR *timing = edid + 72 + slot * 18;
            if (slot >= 2) {
                const UCHAR *cta = edid + 128 * (1 + (slot - 2) / 6);
                timing = cta + cta[2] + ((slot - 2) % 6) * 18;
            }
            ++slot;
            const ULONG width = timing[2] | ((timing[4] & 0xf0) << 4);
            const ULONG height = timing[5] | ((timing[7] & 0xf0) << 4);
            const ULONG total_x = width + (timing[3] | ((timing[4] & 0x0f) << 8));
            const ULONG total_y = height + (timing[6] | ((timing[7] & 0x0f) << 8));
            CHECK(width == expected_modes[i][0] && height == expected_modes[i][1]);
            CHECK((timing[0] | (timing[1] << 8)) * 10000u ==
                  total_x * total_y * expected_modes[i][2]);
        }
    }

    /* Commit each offered timing, including refresh-only changes below. */
    for (unsigned i = 0; i <= EXPECTED_MODES; ++i) {
        const unsigned mode = i % EXPECTED_MODES;
        D3DKMDT_VIDEO_SIGNAL_INFO *signal = &target_mode.VideoSignalInfo;
        const ULONG height = expected_modes[mode][1], hz = expected_modes[mode][2];
        const ULONG ticks = (10000000u + hz / 2u) / hz;
        const unsigned armed = arms;
        pin_sizes(expected_modes[mode][0], height, expected_modes[mode][0], height);
        RtlZeroMemory(signal, sizeof(*signal));
        osvgpu_wddm_fill_signal(signal, &osvgpu_wddm_display_modes[mode]);
        clock_ticks = 0;
        CHECK(commit(&adapter, &functional) == STATUS_SUCCESS);
        CHECK(!vidpn_refs);
        if (i == 0)
            CHECK(control(&adapter, DXGK_INTERRUPT_CRTC_VSYNC, TRUE) == STATUS_SUCCESS);
        CHECK(arms == armed + 1 && period == (OSVGPU_INTERNAL_VSYNC_ONESHOT ? 0 : ticks));
        CHECK(adapter.display_active_lines == height &&
              adapter.display_total_lines == signal->TotalSize.cy);
        const ULONG total = signal->TotalSize.cy;
        CHECK(-due == ((LONGLONG)ticks * height + total - 1) / total);
        clock_ticks = -due - 1;
        CHECK(scan(&adapter, &scanline) == STATUS_SUCCESS);
        CHECK(!scanline.InVerticalBlank && scanline.ScanLine == height - 1);
        ++clock_ticks;
        CHECK(scan(&adapter, &scanline) == STATUS_SUCCESS);
        CHECK(scanline.InVerticalBlank && scanline.ScanLine == height);
        CHECK(commit(&adapter, &functional) == STATUS_SUCCESS);
        CHECK(arms == armed + 1);
    }

    /* Source and target must name the same offered mode, with its timing. */
    const unsigned armed = arms;
    D3DKMDT_VIDEO_SIGNAL_INFO *signal = &target_mode.VideoSignalInfo;
    source_mode.Format.Graphics.PrimSurfSize.cx = 1920;
    source_mode.Format.Graphics.PrimSurfSize.cy = 1080;
    CHECK(commit(&adapter, &functional) == STATUS_NOT_SUPPORTED);
    RtlZeroMemory(signal, sizeof(*signal));
    osvgpu_wddm_fill_signal(signal, &osvgpu_wddm_display_modes[3]);
    signal->PixelRate = 40000000; /* the EDID timing is 800x600's alone */
    signal->VSyncFreq.Numerator = 40000000;
    signal->VSyncFreq.Denominator = signal->TotalSize.cx * signal->TotalSize.cy;
    signal->HSyncFreq.Numerator = 40000000;
    signal->HSyncFreq.Denominator = signal->TotalSize.cx;
    CHECK(commit(&adapter, &functional) == STATUS_NOT_SUPPORTED);
    RtlZeroMemory(signal, sizeof(*signal));
    osvgpu_wddm_fill_signal(signal, &osvgpu_wddm_display_modes[3]);
    signal->TotalSize.cy++;
    CHECK(commit(&adapter, &functional) == STATUS_NOT_SUPPORTED);
    CHECK(!vidpn_refs && arms == armed && adapter.display_active_lines == 600 &&
          adapter.display_total_lines == 628);

    if (OSVGPU_INTERNAL_MODE_LIST) {
        static osvgpu_wddm_allocation primaries[2];
        DXGKARG_COMMITVIDPN rebinding = functional;
        DXGKARG_SETVIDPNSOURCEADDRESS address = {.PrimarySegment = OSVGPU_APERTURE_SEGMENT_ID};
        adapter.dxgk.DxgkCbNotifyInterrupt = notify_interrupt;
        for (unsigned i = 0; i < 2; ++i) {
            primaries[i].magic = OSVGPU_WDDM_ALLOCATION_MAGIC;
            primaries[i].is_primary = TRUE;
            primaries[i].desc.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
            primaries[i].desc.allocation_bytes = PAGE_SIZE;
            primaries[i].backing_system_address = &primaries[i];
        }
        pin_sizes(1920,1080,1920,1080);
        osvgpu_wddm_fill_signal(signal, &osvgpu_wddm_display_modes[3]);
        rebinding.hPrimaryAllocation = &primaries[0];
        CHECK(commit(&adapter, &rebinding) == STATUS_SUCCESS);
        address.hAllocation = &primaries[0];
        address.PrimaryAddress.QuadPart = PAGE_SIZE;
        CHECK(osvgpu_wddm_set_vidpn_source_address(&adapter, &address) == STATUS_SUCCESS);
        CHECK(osvgpu_wddm_report_vsync(&adapter) && reported_address == PAGE_SIZE);
        const unsigned before_refresh = arms;
        osvgpu_wddm_fill_signal(signal, &osvgpu_wddm_display_modes[10]);
        rebinding.hPrimaryAllocation = NULL;
        CHECK(commit(&adapter, &rebinding) == STATUS_SUCCESS);
        CHECK(period == (OSVGPU_INTERNAL_VSYNC_ONESHOT ? 0 : 333333) && arms == before_refresh + 1);
        CHECK(osvgpu_wddm_report_vsync(&adapter) && reported_address == PAGE_SIZE);
        pin_sizes(2560,1440,2560,1440);
        osvgpu_wddm_fill_signal(signal, &osvgpu_wddm_display_modes[5]);
        CHECK(commit(&adapter, &rebinding) == STATUS_SUCCESS);
        CHECK(osvgpu_wddm_report_vsync(&adapter) && reported_address == 0);
        rebinding.hPrimaryAllocation = &primaries[1];
        CHECK(commit(&adapter, &rebinding) == STATUS_SUCCESS);
        CHECK(osvgpu_wddm_primary_allocation(&adapter.primary_binding) == &primaries[1]);
        address.hAllocation = &primaries[1];
        address.PrimaryAddress.QuadPart = 2 * PAGE_SIZE;
        CHECK(osvgpu_wddm_set_vidpn_source_address(&adapter, &address) == STATUS_SUCCESS);
        CHECK(osvgpu_wddm_report_vsync(&adapter) && reported_address == 2 * PAGE_SIZE);
        puts("WDDM streaming modes: EDID, refresh-only retime and replacement primary passed");
    }

    osvgpu_wddm_stop_vsync(&adapter);
    timers = 0;
    clock_ticks = arms = cancels = reports = dpc_requests = 0;
    printf("WDDM display modes: enumeration, constraints, monitor modes and per-mode raster passed\n");
}

static void check_stop(BOOLEAN post, BOOLEAN remove_without_stop)
{
    PDXGKDDI_STOP_DEVICE stop = osvgpu_wddm_stop_device;
    PDXGKDDI_REMOVE_DEVICE remove = osvgpu_wddm_remove_device;
    PDXGKDDI_STOP_DEVICE_AND_RELEASE_POST_DISPLAY_OWNERSHIP release_post =
        osvgpu_wddm_stop_and_release_post_display;
    DXGK_DISPLAY_INFORMATION info;
    const unsigned stop_exports_before = stop_exports;
    const unsigned remove_exports_before = remove_exports;

    stop_exports_base = stop_exports_before;
    RtlZeroMemory(&adapter, sizeof(adapter));
    timers = flushes = waits = unmaps = pages = items = contexts = 0;
    adapter.dxgk.DeviceHandle = &adapter;
    adapter.vsync_timer = (PEX_TIMER)&vsync;
    adapter.vsync_enabled = 1;
    adapter.display_mode_active = 1;
    adapter.dxgk.DxgkCbSynchronizeExecution = synchronize;
    adapter.dxgk.DxgkCbNotifyInterrupt = notify_interrupt;
    adapter.dxgk.DxgkCbQueueDpc = queue_dpc;
    adapter.graphics_completion_timer = (PEX_TIMER)&completion;
    adapter.source_identity_start = 3;
    adapter.graphics_submit_active = 1;
    adapter.preempt_pending = TRUE;
    adapter.preempt_fence_id = 91;
    adapter.preempt_report_inflight = 1;
    adapter.preempt_report_fence_id = 90;
    stop_preempt_records = 0;
    /* Model a published, unretired head without a doorbell or timeout. */
    adapter.graphics_queue_count = 1;
    adapter.graphics_publication = (osvgpu_wddm_publication){
        .attempt = 17, .state = OSVGPU_PUBLICATION_POSTED, .fence = 7,
        .expected_gpget = 8, .semaphore = 0, .gpget = 6, .sampled = TRUE,
    };
    adapter.graphics_queue[0].fence_id = 7;
    adapter.graphics_queue[1].fence_id = 8;
    adapter.graphics_queue_count = 2;
    adapter.graphics_pending_fence_id = 7;
    adapter.graphics_completed_fence_id = 6;
    adapter.graphics_last_published_packet = 70;
    adapter.graphics_last_completed_packet = 60;
    const unsigned reports_before = reports, dpcs_before = dpc_requests;
    adapter.graphics_snapshot_work_queued = 1;
    adapter.graphics_timeout_work_pending = 1;
    adapter.graphics_snapshot_work_item = (PIO_WORKITEM)&snapshot;
    adapter.graphics_timeout_work_item = (PIO_WORKITEM)&timeout;
    adapter.bar0 = &bar;
    adapter.bar0_length = 1;
    adapter.rings_published = TRUE;
    adapter.send_page = &send;
    adapter.recv_page = &recv;
    adapter.message_published = post;
    adapter.message_page = &message;
    adapter.graphics_push_page = &push;
    adapter.graphics_userd_page = &userd;
    adapter.graphics_gpfifo_page = &gpfifo;

    if (post) {
        RtlFillMemory(&info, sizeof(info), 0xa5);
        restart_records = 0;
        CHECK(release_post(&adapter, 0, &info) == STATUS_NOT_SUPPORTED);
        CHECK(restart_records == 1 && restart_status == (ULONG)STATUS_NOT_SUPPORTED &&
              restart_target == 0);
        CHECK(release_post(NULL, 0, &info) == STATUS_INVALID_PARAMETER);
        CHECK(restart_records == 2 && restart_status == (ULONG)STATUS_INVALID_PARAMETER &&
              restart_target == 0);
        CHECK(release_post(&adapter, 1, &info) == STATUS_INVALID_PARAMETER);
        CHECK(restart_records == 3 && restart_status == (ULONG)STATUS_INVALID_PARAMETER &&
              restart_target == 1);
        CHECK(release_post(&adapter, 0, NULL) == STATUS_INVALID_PARAMETER);
        CHECK(restart_records == 4 && restart_status == (ULONG)STATUS_INVALID_PARAMETER &&
              restart_target == 0);
        for (SIZE_T byte = 0; byte < sizeof(info); ++byte)
            CHECK(((PUCHAR)&info)[byte] == 0xa5);
        CHECK(!timers && !flushes && !waits && !unmaps && !pages);
    }

#if OSVGPU_INTERNAL_SCREEN_CAPTURE
    capture_held = TRUE;
    overlap_capture_close = !remove_without_stop && !post;
#endif
    if (!remove_without_stop) {
        /* Model the documented fallback after a failed POST release. */
        CHECK(stop(&adapter) == STATUS_SUCCESS);
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
        CHECK(!capture_held && adapter.capture_drained.Header.SignalState);
        if (overlap_capture_close) {
            CHECK(WaitForSingleObject(capture_closer, 5000) == 0);
            CHECK(CloseHandle(capture_closer) && CloseHandle(capture_wait_entered) &&
                CloseHandle(capture_release_event));
            overlap_capture_close = FALSE;
        }
#endif
        CHECK(stop_preempt_records == 1);
        CHECK(stop_exports == stop_exports_before + 1);
        CHECK(timers == 2 && flushes == 1 && waits == 2 && unmaps == 1);
        CHECK(!items && !contexts && !adapter.dxgk.DeviceHandle);
        CHECK(adapter.graphics_stop_publication_valid);
        /* A second Stop and Remove must not replace the first snapshot. */
        adapter.graphics_publication.gpget = 7;
        CHECK(stop(&adapter) == STATUS_SUCCESS);
        CHECK(stop_preempt_records == 2);
        CHECK(stop_exports == stop_exports_before + 2);
        CHECK(timers == 2 && flushes == 2 && waits == 2 && unmaps == 1);
    }
    CHECK(remove(&adapter) == STATUS_SUCCESS);
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
    CHECK(!capture_held && adapter.capture_drained.Header.SignalState);
#endif
    CHECK(stop_exports == stop_exports_before + (remove_without_stop ? 0u : 2u));
    CHECK(remove_exports == remove_exports_before + 1);
    CHECK(stop_preempt_records == (remove_without_stop ? 0u : 2u));
    CHECK(timers == 2 && waits == 2 && unmaps == 1);
    CHECK(flushes == (remove_without_stop ? 1u : 3u));
    CHECK(pages == (post ? 0u : 1u) && items == 2 && contexts == 1);
    CHECK(adapter.graphics_restart_blocked && !adapter.graphics_submit_active);
    CHECK(!adapter.source_identity_start);
    CHECK(!adapter.graphics_queue_count && !adapter.graphics_queue_head);
    CHECK(adapter.graphics_pending_fence_id == 7 && adapter.graphics_completed_fence_id == 6 &&
          adapter.graphics_last_published_packet == 70 && adapter.graphics_last_completed_packet == 60);
    CHECK(reports == reports_before && dpc_requests == dpcs_before);
    CHECK(adapter.send_page == &send && adapter.recv_page == &recv);
    CHECK(adapter.message_page == (post ? &message : NULL));
    CHECK(adapter.graphics_push_page == &push && adapter.graphics_userd_page == &userd &&
          adapter.graphics_gpfifo_page == &gpfifo);
    CHECK(adapter.graphics_stop_publication_valid &&
          adapter.graphics_stop_queue_count == 2 &&
          adapter.graphics_stop_queue_fences[0] == 7 &&
          adapter.graphics_stop_queue_fences[1] == 8 &&
          adapter.graphics_stop_publication.attempt == 17 &&
          adapter.graphics_stop_publication.state == OSVGPU_PUBLICATION_POSTED &&
          adapter.graphics_stop_publication.fence == 7 &&
          adapter.graphics_stop_publication.expected_gpget == 8 &&
          adapter.graphics_stop_publication.sampled &&
          !adapter.graphics_stop_publication.matched &&
          adapter.graphics_stop_publication.semaphore == 0 &&
          adapter.graphics_stop_publication.gpget == 6);
}

static BOOLEAN post_feature(ULONG feature)
{
    CHECK(feature == PF_SSE4_1_INSTRUCTIONS_AVAILABLE);
    return post_sse41;
}
#if OSVGPU_INTERNAL_HW_CURSOR
static osvgpu_wddm_cursor replay_cursor;
static unsigned cursor_mutex_depth;
#endif

static void post_lock(PFAST_MUTEX mutex)
{
#if OSVGPU_INTERNAL_HW_CURSOR
    if (mutex == &replay_cursor.mutex) {
        CHECK(cursor_mutex_depth++ == 0);
        return;
    }
#endif
    UNREFERENCED_PARAMETER(mutex);
    CHECK(post_mutex_depth++ == 0);
    ++post_mutex_acquires;
}
static void post_unlock(PFAST_MUTEX mutex)
{
#if OSVGPU_INTERNAL_HW_CURSOR
    if (mutex == &replay_cursor.mutex) {
        CHECK(cursor_mutex_depth-- == 1);
        return;
    }
#endif
    UNREFERENCED_PARAMETER(mutex);
    CHECK(post_mutex_depth-- == 1);
}
static PVOID post_map(PHYSICAL_ADDRESS address, SIZE_T bytes, ULONG protect)
{
    /* Only the firmware's framebuffer is ever mapped as I/O space: never a
     * buffer of ours, which is RAM. */
    CHECK(address.QuadPart == 0x7b826000 && bytes == sizeof(post_framebuffer) &&
          protect == (PAGE_READWRITE | PAGE_WRITECOMBINE));
    ++post_maps;
    return post_framebuffer;
}
/* The memory Windows manages: our buffers lie in it, the firmware's
 * framebuffer lies in a hole. */
static BOOLEAN post_no_ranges;
static unsigned post_ranges_live;
static PPHYSICAL_MEMORY_RANGE post_ram_ranges(void)
{
    static PHYSICAL_MEMORY_RANGE ranges[4];
    CHECK(!post_ranges_live && !post_mutex_depth && !lock_depth);
    if (post_no_ranges)
        return NULL;
    RtlZeroMemory(ranges, sizeof(ranges));
    ranges[0].BaseAddress.QuadPart = 0x1000;
    ranges[0].NumberOfBytes.QuadPart = 0x9f000;
    ranges[1].BaseAddress.QuadPart = 0x100000;
    ranges[1].NumberOfBytes.QuadPart = 0x7b800000 - 0x100000;
    ranges[2].BaseAddress.QuadPart = 0x100000000ll;
    ranges[2].NumberOfBytes.QuadPart = 0x80000000ll;
    post_ranges_live = 1;
    return ranges;
}
static void post_free_ranges(PVOID ranges)
{
    CHECK(ranges != NULL && post_ranges_live);
    post_ranges_live = 0;
}
static PVOID post_allocate(ULONG64 flags, SIZE_T bytes, ULONG tag)
{
    if (tag == OSVGPU_WDDM_ALLOCATION_TAG) {
        CHECK(flags == POOL_FLAG_NON_PAGED && !lock_depth);
        ++allocation_count;
        if (bytes == sizeof(private_backing)) {
            CHECK(!private_backing_live);
            private_backing_live = TRUE;
            return &private_backing;
        }
        CHECK(bytes <= sizeof(resident_handles) && !resident_handles_live);
        resident_handles_live = TRUE;
        return resident_handles;
    }
    CHECK(flags == POOL_FLAG_NON_PAGED && tag == OSVGPU_WDDM_TAG &&
          bytes == osvgpu_wddm_post_scratch_bytes(adapter.post.info.Width) &&
          bytes <= sizeof(post_scratch));
    return post_scratch;
}
static NTSTATUS post_create_thread(PHANDLE handle, ULONG access,
    POBJECT_ATTRIBUTES attributes, HANDLE process, PCLIENT_ID client,
    PKSTART_ROUTINE routine, PVOID context)
{
    CHECK(access == THREAD_ALL_ACCESS && attributes->Attributes == OBJ_KERNEL_HANDLE &&
          !process && !client && routine == osvgpu_wddm_post_thread && context == &adapter);
    *handle = &post_thread_object;
    ++post_threads;
    return STATUS_SUCCESS;
}
static NTSTATUS post_reference(HANDLE handle, ACCESS_MASK access, POBJECT_TYPE type,
    KPROCESSOR_MODE mode, PVOID *object, POBJECT_HANDLE_INFORMATION information)
{
    UNREFERENCED_PARAMETER(type);
    CHECK(handle == &post_thread_object && access == THREAD_ALL_ACCESS &&
          mode == KernelMode && !information);
    *object = &post_thread_object;
    return STATUS_SUCCESS;
}
static void post_dereference(PVOID object)
{
    CHECK(object == &post_thread_object);
    ++post_dereferences;
}
static NTSTATUS post_wait_handle(HANDLE handle, BOOLEAN alertable, PLARGE_INTEGER timeout)
{
    UNREFERENCED_PARAMETER(handle);
    UNREFERENCED_PARAMETER(alertable);
    UNREFERENCED_PARAMETER(timeout);
    CHECK(!"the thread reference cannot fail here");
    return STATUS_SUCCESS;
}
static NTSTATUS post_close(HANDLE handle)
{
    CHECK(handle == &post_thread_object);
    return STATUS_SUCCESS;
}
static void post_event_init(PRKEVENT event, EVENT_TYPE type, BOOLEAN state)
{
    CHECK(event == &adapter.post.stop && type == NotificationEvent && !state);
}
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
static ULONG WINAPI capture_second_closer(PVOID context)
{
    osvgpu_wddm_drain_capture_probe(context);
    return 0;
}

static void capture_wait(PEX_RUNDOWN_REF rundown)
{
    CHECK(rundown == &adapter.capture_rundown && adapter.capture_closed &&
        !adapter.capture_drained.Header.SignalState);
    if (!capture_held)
        return;

    if (overlap_capture_close) {
        capture_wait_entered = CreateEventW(NULL, TRUE, FALSE, NULL);
        capture_release_event = CreateEventW(NULL, TRUE, FALSE, NULL);
        CHECK(capture_wait_entered && capture_release_event);
        capture_closer = CreateThread(NULL, 0, capture_second_closer, &adapter, 0, NULL);
        CHECK(capture_closer && WaitForSingleObject(capture_wait_entered, 5000) == 0);
        /* The second closer reached the unsignaled wait and cannot return. */
        CHECK(WaitForSingleObject(capture_closer, 0) == 258);
    }

    /* Model a held probe releasing its reference while the real callback is
     * blocked in rundown. Its adapter identity and backing must still be live. */
    CHECK(adapter.source_identity_start == 3 && adapter.bar0 == &bar &&
        adapter.dxgk.DeviceHandle == &adapter && !unmaps && !timers && !flushes);
    capture_held = FALSE;
}

#endif

static LONG post_event_set(PRKEVENT event, KPRIORITY increment, BOOLEAN wait)
{
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
    if (event == &adapter.capture_drained) {
        CHECK(adapter.capture_closed && !event->Header.SignalState && !increment && !wait);
        CHECK(!capture_held);
        event->Header.SignalState = 1;
        if (overlap_capture_close)
            CHECK(SetEvent(capture_release_event));
        return 0;
    }
#endif
    CHECK(event == &adapter.post.stop && !increment && !wait);
    ++post_stop_sets;
    return 0;
}
/* The thread waits on the stop event with a timeout; its owner joins it. */
static NTSTATUS post_wait(PVOID object, KWAIT_REASON reason, KPROCESSOR_MODE mode,
    BOOLEAN alertable, PLARGE_INTEGER timeout)
{
    CHECK(reason == Executive && mode == KernelMode && !alertable && !post_mutex_depth);
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
    if (object == &adapter.capture_drained) {
        CHECK(!timeout);
        if (overlap_capture_close && !adapter.capture_drained.Header.SignalState) {
            CHECK(SetEvent(capture_wait_entered));
            CHECK(WaitForSingleObject(capture_release_event, 5000) == 0);
        }
        CHECK(adapter.capture_drained.Header.SignalState);
        return STATUS_SUCCESS;
    }
#endif
    if (object == &post_thread_object) {
        CHECK(!timeout && post_stop_sets == post_joins + 1);
        ++post_joins;
        return STATUS_SUCCESS;
    }
    CHECK(object == &adapter.post.stop && timeout &&
          (timeout->QuadPart == -OSVGPU_WDDM_POST_PERIOD_100NS ||
           (timeout->QuadPart >= -OSVGPU_WDDM_POST_CACHED_PERIOD_100NS &&
            timeout->QuadPart <= -OSVGPU_WDDM_POST_MIN_WAIT_100NS)));
    post_previous_period = post_last_period;
    post_last_period = -timeout->QuadPart;
    if (post_timeouts_left) {
        --post_timeouts_left;
        if (post_drawing)
            ++*post_drawing; /* drawing that no Present announces */
        return STATUS_TIMEOUT;
    }
    return STATUS_SUCCESS;
}
static NTSTATUS post_terminate(NTSTATUS status)
{
    CHECK(status == STATUS_SUCCESS);
    ++post_terminations;
    return STATUS_SUCCESS;
}

static DXGK_DISPLAY_INFORMATION post_answer;
static NTSTATUS APIENTRY acquire_post(HANDLE device, PDXGK_DISPLAY_INFORMATION info)
{
    CHECK(device == &adapter);
    *info = post_answer;
    return STATUS_SUCCESS;
}
/* What Windows answered natively under ramfb, scaled down to the fixture. */
static void post_answer_framebuffer(void)
{
    RtlZeroMemory(&post_answer, sizeof(post_answer));
    post_answer.Width = POST_WIDTH;
    post_answer.Height = POST_HEIGHT;
    post_answer.Pitch = POST_STRIDE * 4u;
    post_answer.ColorFormat = D3DDDIFMT_X8R8G8B8;
    post_answer.PhysicAddress.QuadPart = 0x7b826000;
    post_answer.TargetId = D3DDDI_ID_UNINITIALIZED;
}
static void fill_framebuffer(ULONG value)
{
    for (UINT i = 0; i < RTL_NUMBER_OF(post_framebuffer); ++i)
        post_framebuffer[i] = i % POST_STRIDE < POST_WIDTH ? value : POST_PADDING;
}
static void check_framebuffer(ULONG value)
{
    for (UINT i = 0; i < RTL_NUMBER_OF(post_framebuffer); ++i)
        CHECK(post_framebuffer[i] ==
              (i % POST_STRIDE < POST_WIDTH ? value : POST_PADDING));
}

static void check_post_display(void)
{
    static DECLSPEC_ALIGN(16) ULONG pixels[16 * 12 + 4];
    static osvgpu_wddm_allocation primary;
    PDXGKDDI_SYSTEM_DISPLAY_ENABLE enable = osvgpu_wddm_system_display_enable;
    UINT width = 123, height = 456, x, y;
    D3DDDIFORMAT format = D3DDDIFMT_UNKNOWN;

    /* An emulated VGA card owns the POST display: Windows answers zeros, and
     * nothing is mapped, started or offered. */
    RtlZeroMemory(&adapter, sizeof(adapter));
    adapter.dxgk.DeviceHandle = &adapter;
    osvgpu_wddm_post_start(&adapter); /* no callback at all */
    adapter.dxgk.DxgkCbAcquirePostDisplayOwnership = acquire_post;
    RtlZeroMemory(&post_answer, sizeof(post_answer));
    post_answer.TargetId = D3DDDI_ID_UNINITIALIZED;
    osvgpu_wddm_post_start(&adapter);
    CHECK(!post_maps && !post_threads && !adapter.post.view && !adapter.post.thread &&
          !adapter.post.info.Width);
    /* Stop/Remove take escape_mutex through the same mock; count from here. */
    const unsigned acquires_before_refresh = post_mutex_acquires;
    osvgpu_wddm_post_refresh(&adapter);
    CHECK(post_mutex_acquires == acquires_before_refresh);
    CHECK(enable(&adapter, 0, NULL, &width, &height, &format) == STATUS_NOT_SUPPORTED);
    CHECK(width == 123 && height == 456 && format == D3DDDIFMT_UNKNOWN);
    /* A description that cannot be a 32-bit framebuffer is not used. */
    for (UINT bad = 0; bad < 4; ++bad) {
        post_answer_framebuffer();
        if (bad == 0) post_answer.Pitch = POST_WIDTH * 4u - 4u;
        if (bad == 1) post_answer.ColorFormat = D3DDDIFMT_R5G6B5;
        if (bad == 2) post_answer.PhysicAddress.QuadPart = 0;
        if (bad == 3) post_answer.Height = OSVGPU_WDDM_POST_MAX_DIMENSION + 1u;
        osvgpu_wddm_post_start(&adapter);
        CHECK(!post_maps && !post_threads && !adapter.post.info.Width);
    }

    /* The vGPU is the only display. */
    post_answer_framebuffer();
    osvgpu_wddm_post_start(&adapter);
    CHECK(!adapter.post.firmware_ram && !post_ranges_live);
    CHECK(post_maps == 1 && post_threads == 1 && adapter.post.view == (PUCHAR)post_framebuffer &&
          adapter.post.line == post_scratch && adapter.post.streaming &&
          adapter.post.thread == &post_thread_object &&
          adapter.post.info.Width == POST_WIDTH);

    /* Before a mode is on, the boot picture stays. */
    fill_framebuffer(0x00112233);
    osvgpu_wddm_post_refresh(&adapter);
    check_framebuffer(0x00112233);
    adapter.display_mode_active = 1;
    adapter.display_source_visible = TRUE;
    osvgpu_wddm_post_refresh(&adapter); /* no primary yet */
    check_framebuffer(0x00112233);
    CHECK(!adapter.post.frames && !adapter.post.drawn);

    /* Same size: rows are copied, the framebuffer's padding is left alone. */
    primary.magic = OSVGPU_WDDM_ALLOCATION_MAGIC;
    primary.desc.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    primary.desc.width = POST_WIDTH;
    primary.desc.height = POST_HEIGHT;
    primary.desc.pitch = 16 * 4;
    primary.desc.allocation_bytes = 16 * 12 * 4;
    primary.backing_system_address = pixels;
    for (y = 0; y < 12; ++y)
        for (x = 0; x < 16; ++x)
            pixels[y * 16 + x] = 0xff000000u | (y << 8) | x;
    osvgpu_wddm_primary_publish(&adapter.primary_binding, &primary, 0x1000);
    osvgpu_wddm_post_refresh(&adapter);
    CHECK(adapter.post.frames == 1 && adapter.post.drawn &&
          adapter.post.source_width == POST_WIDTH);
    for (y = 0; y < POST_HEIGHT; ++y)
        for (x = 0; x < POST_STRIDE; ++x)
            CHECK(post_framebuffer[y * POST_STRIDE + x] ==
                  (x < POST_WIDTH ? pixels[y * 16 + x] : POST_PADDING));

    /* Twice the size: each output pixel is the mean of a 2x2 block. */
    primary.desc.width = 16;
    primary.desc.height = 12;
    for (y = 0; y < 12; ++y)
        for (x = 0; x < 16; ++x)
            pixels[y * 16 + x] = ((x & 1) ? 0x00fe0000u : 0u) |
                ((y & 1) ? 0x0000fe00u : 0u) | 0x40u;
    osvgpu_wddm_post_refresh(&adapter);
    check_framebuffer(0x007f7f40);

    /* Smaller than the framebuffer: the corners stay the corners. */
    primary.desc.width = 4;
    primary.desc.height = 3;
    for (y = 0; y < 3; ++y)
        for (x = 0; x < 4; ++x)
            pixels[y * 16 + x] = 0x00808080u;
    pixels[0] = 0x00ff0000u;
    pixels[3] = 0x0000ff00u;
    pixels[2 * 16] = 0x000000ffu;
    pixels[2 * 16 + 3] = 0x00ffffffu;
    osvgpu_wddm_post_refresh(&adapter);
    CHECK(post_framebuffer[0] == 0x00ff0000u &&
          post_framebuffer[POST_WIDTH - 1] == 0x0000ff00u &&
          post_framebuffer[(POST_HEIGHT - 1) * POST_STRIDE] == 0x000000ffu &&
          post_framebuffer[(POST_HEIGHT - 1) * POST_STRIDE + POST_WIDTH - 1] == 0x00ffffffu &&
          post_framebuffer[POST_WIDTH] == POST_PADDING);

    /* The same picture with and without streaming loads: aligned rows, rows
     * that are not 16-byte aligned, and rows too short for whole 64-byte
     * pieces. */
    {
        static ULONG expected[POST_STRIDE * POST_HEIGHT];
        for (UINT size = 0; size < 3; ++size) {
            primary.desc.width = size == 0 ? POST_WIDTH : size == 1 ? 16 : 11;
            primary.desc.height = size == 0 ? POST_HEIGHT : size == 1 ? 12 : 9;
            for (UINT shift = 0; shift < 3; ++shift) {
                ULONG *base = pixels + (shift == 1 ? 1 : 0);
                primary.desc.pitch = shift == 2 ? primary.desc.width * 4u : 16 * 4;
                for (x = 0; x < 16 * 12; ++x)
                    base[x] = (x * 2654435761u) & 0x00ffffffu;
                primary.backing_system_address = base;
                adapter.post.streaming = FALSE;
                osvgpu_wddm_post_refresh(&adapter);
                RtlCopyMemory(expected, post_framebuffer, sizeof(expected));
                fill_framebuffer(0);
                adapter.post.streaming = TRUE;
                osvgpu_wddm_post_refresh(&adapter);
                for (x = 0; x < RTL_NUMBER_OF(expected); ++x)
                    CHECK(post_framebuffer[x] == expected[x]);
                if (size == 0)
                    for (y = 0; y < POST_HEIGHT; ++y)
                        for (x = 0; x < POST_WIDTH; ++x)
                            CHECK(post_framebuffer[y * POST_STRIDE + x] ==
                                  base[y * (primary.desc.pitch / 4u) + x]);
            }
        }
        primary.backing_system_address = pixels;
        primary.desc.pitch = 16 * 4;
        primary.desc.width = 4;
        primary.desc.height = 3;
    }

    /* A primary the copy must not read. */
    fill_framebuffer(0x00445566);
    const ULONG frames = adapter.post.frames;
    primary.desc.format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    osvgpu_wddm_post_refresh(&adapter);
    primary.desc.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    primary.desc.height = 100; /* rows past the allocation */
    osvgpu_wddm_post_refresh(&adapter);
    primary.desc.height = 3;
    primary.backing_system_address = NULL;
    osvgpu_wddm_post_refresh(&adapter);
    primary.backing_system_address = pixels;
    primary.magic = 0;
    osvgpu_wddm_post_refresh(&adapter);
    primary.magic = OSVGPU_WDDM_ALLOCATION_MAGIC;
    check_framebuffer(0x00445566);
    CHECK(adapter.post.frames == frames);
    /* A retired primary is not read again; the last picture stays. */
    osvgpu_wddm_primary_retire(&adapter.primary_binding, &primary);
    osvgpu_wddm_post_barrier(&adapter.post);
    osvgpu_wddm_post_refresh(&adapter);
    check_framebuffer(0x00445566);

    /* A hidden source is black, written once. */
    adapter.display_source_visible = FALSE;
    osvgpu_wddm_post_refresh(&adapter);
    check_framebuffer(0);
    fill_framebuffer(0x00778899);
    osvgpu_wddm_post_refresh(&adapter);
    check_framebuffer(0x00778899);
    adapter.display_source_visible = TRUE;
    osvgpu_wddm_primary_publish(&adapter.primary_binding, &primary, 0x1000);

    /* Without a flip the copy thread copies at every eighth look. */
    unsigned before = adapter.post.frames;
    post_timeouts_left = 2 * OSVGPU_WDDM_POST_IDLE_TICKS + 3;
    osvgpu_wddm_post_thread(&adapter);
    CHECK(adapter.post.frames == before + 2 && post_terminations == 1);
    /* A present or a flip is copied at the next look, and only once. */
    before = adapter.post.frames;
    adapter.flip_latch_count = 5;
    post_timeouts_left = 3;
    osvgpu_wddm_post_thread(&adapter);
    CHECK(adapter.post.frames == before + 1 && post_terminations == 2);
    adapter.flip_latch_count = 0;
    adapter.post.presents = 9;
    before = adapter.post.frames;
    post_timeouts_left = 3;
    osvgpu_wddm_post_thread(&adapter);
    CHECK(adapter.post.frames == before + 1 && post_terminations == 3);
    adapter.post.presents = 0;

    /* A bugcheck takes the framebuffer: no more copies, writes are clipped. */
    CHECK(enable(&adapter, 0, NULL, &width, &height, &format) == STATUS_SUCCESS);
    CHECK(width == POST_WIDTH && height == POST_HEIGHT && format == D3DDDIFMT_X8R8G8B8);
    fill_framebuffer(0);
    osvgpu_wddm_post_refresh(&adapter);
    check_framebuffer(0);
    for (x = 0; x < 16; ++x)
        pixels[x] = pixels[16 + x] = pixels[32 + x] = 0x00123456u;
    osvgpu_wddm_system_display_write(&adapter, pixels, 4, 3, 16 * 4, 6, 4);
    for (y = 0; y < POST_HEIGHT; ++y)
        for (x = 0; x < POST_STRIDE; ++x)
            CHECK(post_framebuffer[y * POST_STRIDE + x] == (x >= POST_WIDTH ? POST_PADDING :
                  (x >= 6 && y >= 4 ? 0x00123456u : 0u)));
    fill_framebuffer(0);
    osvgpu_wddm_system_display_write(&adapter, pixels, 4, 3, 16 * 4, POST_WIDTH, 0);
    osvgpu_wddm_system_display_write(&adapter, pixels, 4, 3, 16 * 4, 0, POST_HEIGHT);
    check_framebuffer(0);

    /* Stopping joins the thread, unmaps once and forgets the framebuffer. */
    osvgpu_wddm_post_stop(&adapter);
    osvgpu_wddm_post_stop(&adapter);
    CHECK(post_stop_sets == 1 && post_joins == 1 && post_dereferences == 1 &&
          post_unmaps == 1 && post_line_frees == 1 && !adapter.post.view &&
          !adapter.post.line && !adapter.post.info.Width && !adapter.post.bugcheck_owner &&
          !adapter.post.frames && !post_mutex_depth);
    /* A restart acquires it again. */
    osvgpu_wddm_post_start(&adapter);
    CHECK(post_maps == 2 && post_threads == 2);
    osvgpu_wddm_post_stop(&adapter);
    CHECK(post_unmaps == 2 && post_joins == 2);
    puts("POST framebuffer: absent under an emulated card; copy, scaling, blanking, bugcheck writes and stop passed");
}

/* The release DDI hands an owned framebuffer back black and stops the device. */
static void check_post_release(void)
{
    PDXGKDDI_STOP_DEVICE_AND_RELEASE_POST_DISPLAY_OWNERSHIP release_post =
        osvgpu_wddm_stop_and_release_post_display;
    DXGK_DISPLAY_INFORMATION info;
    const unsigned maps = post_maps, unmapped = post_unmaps, joined = post_joins;

    RtlZeroMemory(&adapter, sizeof(adapter));
    timers = flushes = waits = unmaps = pages = items = contexts = 0;
    adapter.dxgk.DeviceHandle = &adapter;
    adapter.dxgk.DxgkCbAcquirePostDisplayOwnership = acquire_post;
    adapter.vsync_timer = (PEX_TIMER)&vsync;
    adapter.graphics_completion_timer = (PEX_TIMER)&completion;
    adapter.graphics_submit_active = 1;
    adapter.preempt_pending = TRUE;
    adapter.preempt_fence_id = 91;
    adapter.preempt_report_inflight = 1;
    adapter.preempt_report_fence_id = 90;
    adapter.graphics_publication = (osvgpu_wddm_publication){
        .attempt = 17, .state = OSVGPU_PUBLICATION_POSTED, .fence = 7,
        .expected_gpget = 8, .semaphore = 0, .gpget = 6, .sampled = TRUE,
    };
    adapter.graphics_queue[0].fence_id = 7;
    adapter.graphics_queue[1].fence_id = 8;
    adapter.graphics_queue_count = 2;
    adapter.graphics_snapshot_work_queued = 1;
    adapter.graphics_timeout_work_pending = 1;
    adapter.bar0 = &bar;
    adapter.bar0_length = 1;
    post_answer_framebuffer();
    osvgpu_wddm_post_start(&adapter);
    CHECK(post_maps == maps + 1);
    fill_framebuffer(0x00abcdef);
    restart_records = 0;
    stop_exports_base = stop_exports;
    RtlFillMemory(&info, sizeof(info), 0xa5);
    CHECK(release_post(&adapter, 0, &info) == STATUS_SUCCESS);
    CHECK(restart_records == 1 && restart_status == (ULONG)STATUS_SUCCESS);
    CHECK(info.Width == POST_WIDTH && info.Height == POST_HEIGHT &&
          info.Pitch == POST_STRIDE * 4u && info.ColorFormat == D3DDDIFMT_X8R8G8B8 &&
          info.PhysicAddress.QuadPart == 0x7b826000 && info.TargetId == 0);
    check_framebuffer(0);
    CHECK(post_joins == joined + 1 && post_unmaps == unmapped + 1 && unmaps == 1 &&
          !adapter.post.view && !adapter.post.thread && !adapter.dxgk.DeviceHandle &&
          stop_exports == stop_exports_base + 1);
    puts("POST framebuffer: release hands it back black and stops the device passed");
}

/* The state stop_device expects to tear down. */
static void arm_stop_device(void)
{
    timers = flushes = waits = unmaps = pages = items = contexts = 0;
    adapter.vsync_timer = (PEX_TIMER)&vsync;
    adapter.graphics_completion_timer = (PEX_TIMER)&completion;
    adapter.graphics_submit_active = 1;
    adapter.preempt_pending = TRUE;
    adapter.preempt_fence_id = 91;
    adapter.preempt_report_inflight = 1;
    adapter.preempt_report_fence_id = 90;
    adapter.graphics_publication = (osvgpu_wddm_publication){
        .attempt = 17, .state = OSVGPU_PUBLICATION_POSTED, .fence = 7,
        .expected_gpget = 8, .semaphore = 0, .gpget = 6, .sampled = TRUE,
    };
    adapter.graphics_queue[0].fence_id = 7;
    adapter.graphics_queue[1].fence_id = 8;
    adapter.graphics_queue_head = 0;
    adapter.graphics_queue_count = 2;
    adapter.graphics_snapshot_work_queued = 1;
    adapter.graphics_timeout_work_pending = 1;
    adapter.bar0 = &bar;
    adapter.bar0_length = 1;
    stop_exports_base = stop_exports;
}

static BOOLEAN post_in_ram(ULONGLONG address, ULONG pitch, ULONG height)
{
    DXGK_DISPLAY_INFORMATION info;
    RtlZeroMemory(&info, sizeof(info));
    info.Pitch = pitch;
    info.Height = height;
    info.PhysicAddress.QuadPart = (LONGLONG)address;
    return osvgpu_wddm_post_in_ram(&info);
}

/* A start that got `handed`, our buffer after a refusal, as the boot
 * framebuffer. */
static void start_on(DXGK_DISPLAY_INFORMATION handed)
{
    RtlZeroMemory(&adapter, sizeof(adapter));
    adapter.dxgk.DeviceHandle = &adapter;
    adapter.dxgk.DxgkCbAcquirePostDisplayOwnership = acquire_post;
    post_answer = handed;
    post_answer.TargetId = D3DDDI_ID_UNINITIALIZED;
    osvgpu_wddm_post_start(&adapter);
}

/* After a refused hand-back Windows was given our buffer. A later start in the
 * same boot gets it back as the boot framebuffer. It is ordinary RAM: it is
 * never mapped as I/O space. */
static void check_post_restart_after_refusal(DXGK_DISPLAY_INFORMATION handed)
{
    PDXGKDDI_STOP_DEVICE_AND_RELEASE_POST_DISPLAY_OWNERSHIP release_post =
        osvgpu_wddm_stop_and_release_post_display;
    PDXGKDDI_SYSTEM_DISPLAY_ENABLE enable = osvgpu_wddm_system_display_enable;
    static osvgpu_wddm_allocation primary;
    DXGK_DISPLAY_INFORMATION info, other;
    const unsigned maps = post_maps, unmapped = post_unmaps;
    unsigned writes = ramfb_writes, threads;
    UINT width, height, i, pixel;
    D3DDDIFORMAT format;

    /* The same driver image: the mapping the first start kept is used. */
    CHECK(surface_live && scratch_live &&
          osvgpu_wddm_post_kept.view == (PUCHAR)ramfb_surface &&
          osvgpu_wddm_post_kept.physical.QuadPart == SURFACE_PHYSICAL &&
          osvgpu_wddm_post_kept.bytes == SURFACE_BYTES);
    for (int start = 0; start < 2; ++start) {
        start_on(handed);
        CHECK(post_maps == maps && adapter.post.firmware_ram &&
              adapter.post.view_kept && adapter.post.view == (PUCHAR)ramfb_surface &&
              !adapter.post.surface && adapter.post.info.Width == 1280 &&
              adapter.post.thread && ramfb_writes == writes && !post_ranges_live);
        CHECK(osvgpu_wddm_preferred_mode(&adapter) == &osvgpu_wddm_display_modes[2]);

        for (i = 0; i < 1280 * 800; ++i)
            ramfb_primary[i] = (i * 2246822519u + (ULONG)start) & 0x00ffffffu;
        primary.magic = OSVGPU_WDDM_ALLOCATION_MAGIC;
        primary.desc.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
        primary.desc.width = 1280;
        primary.desc.height = 800;
        primary.desc.pitch = 5120;
        primary.desc.allocation_bytes = SURFACE_BYTES;
        primary.backing_system_address = ramfb_primary;
        osvgpu_wddm_primary_publish(&adapter.primary_binding, &primary, 0x1000);
        adapter.display_mode_active = 1;
        adapter.display_source_visible = TRUE;
        adapter.post.presents = 1;
        (void)osvgpu_wddm_post_refresh(&adapter);
        for (i = 0; i < 1280 * 800; ++i)
            CHECK(ramfb_surface[i] == ramfb_primary[i]);
        /* The kept view is cached: an unchanged picture is known. */
        CHECK(osvgpu_wddm_post_refresh(&adapter) == FALSE);

        if (start == 0) {
            /* A second hand-back returns the same buffer, black. */
            arm_stop_device();
            RtlFillMemory(&info, sizeof(info), 0xa5);
            CHECK(release_post(&adapter, 0, &info) == STATUS_SUCCESS);
            CHECK(info.Width == 1280 && info.Height == 800 && info.Pitch == 5120 &&
                  info.PhysicAddress.QuadPart == SURFACE_PHYSICAL && info.TargetId == 0);
            for (i = 0; i < 1280 * 800; ++i)
                CHECK(!ramfb_surface[i]);
            check_no_system_display();
        } else {
            /* A bugcheck draws into it. */
            CHECK(enable(&adapter, 0, NULL, &width, &height, &format) == STATUS_SUCCESS);
            CHECK(width == 1280 && height == 800 && format == D3DDDIFMT_X8R8G8B8);
            pixel = 0x00654321u;
            osvgpu_wddm_system_display_write(&adapter, &pixel, 1, 1, 4, 1279, 799);
            CHECK(ramfb_surface[1280 * 800 - 1] == 0x00654321u);
            osvgpu_wddm_post_stop(&adapter);
        }
        /* The kept mapping is neither made again nor removed. */
        CHECK(post_maps == maps && post_unmaps == unmapped && ramfb_writes == writes &&
              surface_live && scratch_live && !adapter.post.view &&
              !adapter.post.view_kept && !adapter.post.firmware_ram);
    }

    /* Only exactly the kept buffer gets the kept mapping. */
    CHECK(osvgpu_wddm_post_kept_view(&handed) == (PUCHAR)ramfb_surface);
    other = handed;
    other.PhysicAddress.QuadPart += PAGE_SIZE;
    CHECK(!osvgpu_wddm_post_kept_view(&other));
    other = handed;
    other.Height = 799;
    CHECK(!osvgpu_wddm_post_kept_view(&other));
    other = handed;
    other.Pitch += 64;
    CHECK(!osvgpu_wddm_post_kept_view(&other));

    /* A newly loaded image has kept nothing. While ramfb still refuses, the
     * buffer is mapped by no one: no picture, and it can be handed on. */
    RtlZeroMemory(&osvgpu_wddm_post_kept, sizeof(osvgpu_wddm_post_kept));
    ramfb_second = TRUE;
    fwcfg_mode = FWCFG_REFUSES;
    RtlFillMemory(ramfb_surface, SURFACE_BYTES, 0x5c);
    threads = post_threads;
    start_on(handed);
    CHECK(adapter.post.firmware_ram && !adapter.post.view_kept && !adapter.post.view &&
          !adapter.post.surface && !adapter.post.thread && post_threads == threads &&
          !scratch2_live && !surface2_live && post_maps == maps);
    check_no_system_display();
    arm_stop_device();
    RtlFillMemory(&info, sizeof(info), 0xa5);
#if OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG
    const unsigned tag_saves = va_tags_saves;
#endif
    CHECK(release_post(&adapter, 0, &info) == STATUS_SUCCESS);
#if OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG
    CHECK(va_tags_saves == tag_saves + 1 && va_tags_save_reason == OSVGPU_VA_TAGS_STOP);
    puts("StopDevice asks for the last drain tag copy once");
#endif
    CHECK(info.Width == 1280 && info.PhysicAddress.QuadPart == SURFACE_PHYSICAL);
    CHECK(post_maps == maps && post_unmaps == unmapped && ramfb_writes == writes);

    /* Once ramfb takes one, a start moves to a new buffer, although the one it
     * was handed already has the size. The old one is never written; the stop
     * names it to ramfb again and frees only the new one. */
    fwcfg_mode = FWCFG_PRESENT;
    start_on(handed);
    CHECK(adapter.post.surface == (PUCHAR)ramfb_surface2 &&
          adapter.post.view == adapter.post.surface && adapter.post.thread &&
          adapter.post.info.PhysicAddress.QuadPart == SECOND_PHYSICAL &&
          ramfb_writes == writes + 1);
    check_ramfb_shows(SECOND_PHYSICAL, 1280, 800, 5120);
    osvgpu_wddm_post_stop(&adapter);
    CHECK(ramfb_writes == writes + 2 && !scratch2_live && !surface2_live &&
          post_maps == maps && post_unmaps == unmapped);
    check_ramfb_shows(SURFACE_PHYSICAL, 1280, 800, 5120);
    for (i = 0; i < 1280 * 800; ++i)
        CHECK(ramfb_surface[i] == 0x5c5c5c5cu);

    /* If that stop is refused too, the new buffer is the one kept. */
    start_on(handed);
    CHECK(surface2_live);
    fwcfg_mode = FWCFG_REFUSES;
    osvgpu_wddm_post_stop(&adapter);
    CHECK(surface2_live && scratch2_live && post_maps == maps &&
          osvgpu_wddm_post_kept.view == (PUCHAR)ramfb_surface2 &&
          osvgpu_wddm_post_kept.physical.QuadPart == SECOND_PHYSICAL);
    surface2_live = scratch2_live = 0;
    ramfb_second = FALSE;
    fwcfg_mode = FWCFG_PRESENT;
    RtlZeroMemory(&osvgpu_wddm_post_kept, sizeof(osvgpu_wddm_post_kept));

    /* RAM is whatever touches one of Windows' ranges. */
    CHECK(post_in_ram(0x100000, 5120, 800));
    CHECK(post_in_ram(0x100000 - 4096, 5120, 800));
    CHECK(post_in_ram(0x7b800000 - 4096, 5120, 800));
    CHECK(!post_in_ram(0x7b800000, 5120, 800));
    CHECK(!post_in_ram(0xa0000, 4096, 96)); /* exactly a hole */
    CHECK(!post_in_ram(0x7b826000, 3200, 600));
    CHECK(post_in_ram(0x140000000ull, 5120, 800));
    CHECK(!post_in_ram(0x180000000ull, 5120, 800));
    CHECK(!post_ranges_live);
    post_no_ranges = TRUE; /* without the list nothing is mapped as I/O */
    CHECK(post_in_ram(0x7b826000, 3200, 600));
    post_no_ranges = FALSE;
    puts("POST framebuffer: restart after a refused hand-back reuses only the exact kept mapping and maps no RAM as I/O space");
}

/* The vGPU's ramfb can be made larger than the firmware could. */
static void check_post_resize(void)
{
    PDXGKDDI_COMMITVIDPN commit = osvgpu_wddm_commit_vidpn;
    PDXGKDDI_STOP_DEVICE_AND_RELEASE_POST_DISPLAY_OWNERSHIP release_post =
        osvgpu_wddm_stop_and_release_post_display;
    static osvgpu_wddm_allocation primary;
    DXGK_DISPLAY_INFORMATION info;
    UCHAR edid[128];
    DXGK_DEVICE_DESCRIPTOR descriptor = {
        .DescriptorLength = sizeof(edid), .DescriptorBuffer = edid
    };
    unsigned maps = post_maps, unmapped = post_unmaps, writes = ramfb_writes;
    UINT width, height, x, i;
    D3DDDIFORMAT format;

    /* Each fault leaves the firmware's framebuffer in use and nothing held. */
    for (int fault = FWCFG_ABSENT; fault < FWCFG_PRESENT; ++fault) {
        RtlZeroMemory(&adapter, sizeof(adapter));
        adapter.dxgk.DeviceHandle = &adapter;
        adapter.dxgk.DxgkCbAcquirePostDisplayOwnership = acquire_post;
        post_answer_framebuffer();
        fwcfg_mode = fault;
        osvgpu_wddm_post_start(&adapter);
        CHECK(post_maps == ++maps && adapter.post.view == (PUCHAR)post_framebuffer &&
              adapter.post.info.Width == POST_WIDTH && !adapter.post.surface &&
              !scratch_live && !surface_live && ramfb_writes == writes);
        CHECK(osvgpu_wddm_preferred_mode(&adapter) == &osvgpu_wddm_display_modes[0]);
        osvgpu_wddm_post_stop(&adapter);
        CHECK(post_unmaps == ++unmapped);
    }

    RtlZeroMemory(&adapter, sizeof(adapter));
    adapter.dxgk.DeviceHandle = &adapter;
    adapter.dxgk.DxgkCbAcquirePostDisplayOwnership = acquire_post;
    post_answer_framebuffer();
    fwcfg_mode = FWCFG_PRESENT;
    osvgpu_wddm_post_start(&adapter);
    CHECK(post_maps == maps && adapter.post.surface == (PUCHAR)ramfb_surface &&
          adapter.post.view == adapter.post.surface && scratch_live && surface_live);
    CHECK(adapter.post.info.Width == 1280 && adapter.post.info.Height == 800 &&
          adapter.post.info.Pitch == 5120 &&
          adapter.post.info.PhysicAddress.QuadPart == SURFACE_PHYSICAL &&
          adapter.post.info.ColorFormat == D3DDDIFMT_X8R8G8B8 &&
          adapter.post.firmware.Width == POST_WIDTH &&
          adapter.post.firmware.PhysicAddress.QuadPart == 0x7b826000);
    CHECK(ramfb_writes == ++writes);
    check_ramfb_shows(SURFACE_PHYSICAL, 1280, 800, 5120);
    CHECK(!ramfb_surface[0] && !ramfb_surface[1280 * 800 - 1]);

    /* 1280x800 is now the native mode: in the EDID, and the one whose EDID
     * timing a mode set may use. */
    CHECK(osvgpu_wddm_preferred_mode(&adapter) == &osvgpu_wddm_display_modes[2]);
    CHECK(osvgpu_wddm_query_device_descriptor(&adapter, 0, &descriptor) == STATUS_SUCCESS);
    UCHAR sum = 0;
    for (i = 0; i < 128; ++i)
        sum = (UCHAR)(sum + edid[i]);
    const UCHAR *dtd = edid + 54;
    CHECK(!sum && edid[0] == 0 && edid[1] == 0xff && edid[10] == (OSVGPU_INTERNAL_MODE_LIST ? 4 : 2) + (OSVGPU_INTERNAL_HDR_SCANOUT ? 4 : 0));
    CHECK((dtd[2] | ((dtd[4] & 0xf0) << 4)) == 1280 && (dtd[5] | ((dtd[7] & 0xf0) << 4)) == 800);
    CHECK((dtd[3] | ((dtd[4] & 0xf) << 8)) == 160 && (dtd[6] | ((dtd[7] & 0xf) << 8)) == 23);
    CHECK((dtd[0] | (dtd[1] << 8)) == 7111 && !(dtd[17] & 0x80));

    init_vidpn();
    source_mode.Format.Graphics.PrimSurfSize.cx = 1280;
    source_mode.Format.Graphics.PrimSurfSize.cy = 800;
    D3DKMDT_VIDEO_SIGNAL_INFO *signal = &target_mode.VideoSignalInfo;
    *signal = (D3DKMDT_VIDEO_SIGNAL_INFO){
        .ActiveSize = {1280, 800}, .TotalSize = {1440, 823},
        .VSyncFreq = {71110000, 1440 * 823}, .HSyncFreq = {71110000, 1440},
        .PixelRate = 71110000, .ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE
    };
    adapter.dxgk.DxgkCbSynchronizeExecution = synchronize;
    adapter.dxgk.DxgkCbNotifyInterrupt = notify_interrupt;
    adapter.dxgk.DxgkCbQueueDpc = queue_dpc;
    CHECK(commit(&adapter, &functional) == STATUS_SUCCESS);
    CHECK(adapter.display_mode_active && adapter.display_active_lines == 800 &&
          adapter.display_frame_period == 166660);
    /* The driver's own timing for the same mode is still accepted. */
    RtlZeroMemory(signal, sizeof(*signal));
    osvgpu_wddm_fill_signal(signal, &osvgpu_wddm_display_modes[2]);
    CHECK(commit(&adapter, &functional) == STATUS_SUCCESS);
    CHECK(!vidpn_refs);
    init_vidpn();

    /* The desktop at the framebuffer's size is copied pixel for pixel. */
    for (i = 0; i < 1280 * 800; ++i)
        ramfb_primary[i] = (i * 2654435761u) & 0x00ffffffu;
    primary.magic = OSVGPU_WDDM_ALLOCATION_MAGIC;
    primary.desc.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    primary.desc.width = 1280;
    primary.desc.height = 800;
    primary.desc.pitch = 5120;
    primary.desc.allocation_bytes = SURFACE_BYTES;
    primary.backing_system_address = ramfb_primary;
    osvgpu_wddm_primary_publish(&adapter.primary_binding, &primary, 0x1000);
    adapter.display_source_visible = TRUE;
    osvgpu_wddm_post_refresh(&adapter);
    CHECK(adapter.post.frames == 1);
    for (i = 0; i < 1280 * 800; ++i)
        CHECK(ramfb_surface[i] == ramfb_primary[i]);

    /* A return to D0 describes our buffer to ramfb again. */
    RtlZeroMemory(&ramfb_shown, sizeof(ramfb_shown));
    osvgpu_wddm_post_resume(&adapter);
    CHECK(ramfb_writes == ++writes);
    check_ramfb_shows(SURFACE_PHYSICAL, 1280, 800, 5120);

    /* A bugcheck screen is written into the buffer on show. */
    PDXGKDDI_SYSTEM_DISPLAY_ENABLE enable = osvgpu_wddm_system_display_enable;
    CHECK(enable(&adapter, 0, NULL, &width, &height, &format) == STATUS_SUCCESS);
    CHECK(width == 1280 && height == 800 && format == D3DDDIFMT_X8R8G8B8);
    x = 0x00123456u;
    osvgpu_wddm_system_display_write(&adapter, &x, 1, 1, 4, 1279, 799);
    CHECK(ramfb_surface[1280 * 800 - 1] == 0x00123456u);

    /* Stopping gives ramfb back the firmware's framebuffer, black, and only
     * then frees ours. */
    fill_framebuffer(0x00abcdef);
    ++maps;
    osvgpu_wddm_post_stop(&adapter);
    CHECK(post_maps == maps && post_unmaps == ++unmapped && ramfb_writes == ++writes);
    check_ramfb_shows(0x7b826000, POST_WIDTH, POST_HEIGHT, POST_STRIDE * 4);
    for (i = 0; i < RTL_NUMBER_OF(post_framebuffer); ++i)
        CHECK(post_framebuffer[i] == 0); /* all of it, row padding too */
    CHECK(!scratch_live && !surface_live && !adapter.post.surface && !adapter.post.view &&
          !adapter.post.info.Width);
    osvgpu_wddm_post_resume(&adapter);
    CHECK(ramfb_writes == writes);

    /* If fw_cfg refuses to take it back, our buffer is still on show and is
     * not freed. */
    post_answer_framebuffer();
    osvgpu_wddm_post_start(&adapter);
    CHECK(surface_live);
    fwcfg_mode = FWCFG_REFUSES;
    ++maps;
    osvgpu_wddm_post_stop(&adapter);
    CHECK(post_maps == maps && post_unmaps == ++unmapped && surface_live && scratch_live &&
          !adapter.post.surface && !adapter.post.view);
    surface_live = scratch_live = 0;

    /* Handing back returns what Windows gave us, not our larger buffer. */
    fwcfg_mode = FWCFG_PRESENT;
    post_answer_framebuffer();
    osvgpu_wddm_post_start(&adapter);
    CHECK(surface_live);
    arm_stop_device();
    ++maps;
    writes = ramfb_writes;
    CHECK(release_post(&adapter, 0, &info) == STATUS_SUCCESS);
    CHECK(info.Width == POST_WIDTH && info.Height == POST_HEIGHT &&
          info.PhysicAddress.QuadPart == 0x7b826000 && info.TargetId == 0);
    CHECK(post_maps == maps && post_unmaps == ++unmapped && ramfb_writes == writes + 1 &&
          !surface_live && !scratch_live && !adapter.post.view);
    check_ramfb_shows(0x7b826000, POST_WIDTH, POST_HEIGHT, POST_STRIDE * 4);

    /* If ramfb will not take the firmware's framebuffer back, the one handed
     * back is the one it goes on showing: ours, black and still allocated. */
    RtlZeroMemory(&adapter, sizeof(adapter));
    adapter.dxgk.DeviceHandle = &adapter;
    adapter.dxgk.DxgkCbAcquirePostDisplayOwnership = acquire_post;
    post_answer_framebuffer();
    osvgpu_wddm_post_start(&adapter);
    CHECK(surface_live);
    check_ramfb_shows(SURFACE_PHYSICAL, 1280, 800, 5120);
    RtlFillMemory(ramfb_surface, SURFACE_BYTES, 0xee);
    arm_stop_device();
    fwcfg_mode = FWCFG_REFUSES;
    ++maps;
    writes = ramfb_writes;
    RtlFillMemory(&info, sizeof(info), 0xa5);
    CHECK(release_post(&adapter, 0, &info) == STATUS_SUCCESS);
    CHECK(info.Width == 1280 && info.Height == 800 && info.Pitch == 5120 &&
          info.ColorFormat == D3DDDIFMT_X8R8G8B8 &&
          info.PhysicAddress.QuadPart == SURFACE_PHYSICAL && info.TargetId == 0 &&
          info.AcpiId == 0);
    CHECK(ramfb_writes == writes); /* so ramfb still shows our buffer */
    check_ramfb_shows(SURFACE_PHYSICAL, 1280, 800, 5120);
    for (i = 0; i < 1280 * 800; ++i)
        CHECK(!ramfb_surface[i]);
    CHECK(post_maps == maps && post_unmaps == ++unmapped && surface_live && scratch_live &&
          !adapter.post.surface && !adapter.post.view && !adapter.post.info.Width &&
          !adapter.dxgk.DeviceHandle);
    check_no_system_display();
    check_post_restart_after_refusal(info);
    surface_live = scratch_live = 0;
    fwcfg_mode = FWCFG_ABSENT;
    puts("POST framebuffer: 1280x800 ramfb, preferred mode and EDID, faults, D0, restore and release passed");
    puts("POST framebuffer: view withdrawn before unmap and free; a refused hand-back describes the buffer on show passed");
}

/* What the log of differing idle checks holds for mismatch `number`. */
static void check_post_mismatch(ULONG number, ULONG check, ULONG pixels,
    ULONG left, ULONG top, ULONG right, ULONG bottom, ULONG shown, ULONG wrote)
{
    const osvgpu_wddm_post_mismatch_log *log = &adapter.post.mismatch_log;
    const ULONG at = (number - 1u) % OSVGPU_WDDM_POST_MISMATCHES;
    CHECK(log->entry[at].check == check);
    CHECK(log->entry[at].diff.pixels == pixels &&
          log->entry[at].diff.left == left && log->entry[at].diff.top == top &&
          log->entry[at].diff.right == right &&
          log->entry[at].diff.bottom == bottom);
    CHECK(log->entry[at].diff.shown == (shown & 0x00ffffffu) &&
          log->entry[at].diff.wrote == (wrote & 0x00ffffffu));
}

/* A Present that copied all of a cached surface over all of the primary lets
 * the copy read that surface instead of the primary. */
static void check_post_cached(void)
{
    static osvgpu_wddm_allocation primary, source, other;
    static DECLSPEC_ALIGN(16) ULONG back[1280 * 800];
    const osvgpu_wddm_post_frame whole = {&primary, &source};
    const osvgpu_wddm_post_frame part = {&primary, NULL};
    const osvgpu_wddm_post_frame elsewhere = {&other, &source};
    const osvgpu_wddm_post_frame none = {NULL, NULL};
    ULONG i, frames;

#define SHOWS(picture) do { \
    for (ULONG at = 0; at < 1280 * 800; ++at) \
        CHECK(ramfb_surface[at] == (picture)[at]); \
} while (0)
#define PRESENT(frame) do { \
    osvgpu_wddm_post_retired(&adapter.post, &(frame)); \
    (void)osvgpu_wddm_post_refresh(&adapter); \
} while (0)

    RtlZeroMemory(&adapter, sizeof(adapter));
    adapter.dxgk.DeviceHandle = &adapter;
    adapter.dxgk.DxgkCbAcquirePostDisplayOwnership = acquire_post;
    post_answer_framebuffer();
    fwcfg_mode = FWCFG_PRESENT;
    osvgpu_wddm_post_start(&adapter);
    CHECK(adapter.post.surface == (PUCHAR)ramfb_surface);
    for (i = 0; i < 1280 * 800; ++i) {
        ramfb_primary[i] = (i * 2654435761u) & 0x00ffffffu;
        back[i] = ramfb_primary[i] ^ 0x00010101u;
    }
    primary.magic = OSVGPU_WDDM_ALLOCATION_MAGIC;
    primary.desc.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    primary.desc.width = 1280;
    primary.desc.height = 800;
    primary.desc.pitch = 5120;
    primary.desc.allocation_bytes = SURFACE_BYTES;
    primary.backing_system_address = ramfb_primary;
    source = primary;
    source.backing_system_address = back;
    other = primary;
    adapter.display_mode_active = 1;
    adapter.display_source_visible = TRUE;
    osvgpu_wddm_primary_publish(&adapter.primary_binding, &primary, 0x1000);

    /* A packet that is no Present to a primary tells the copy nothing. */
    osvgpu_wddm_post_retired(&adapter.post, &none);
    CHECK(!adapter.post.presents && !adapter.post.latest.destination);
    (void)osvgpu_wddm_post_refresh(&adapter);
    SHOWS(ramfb_primary);
    CHECK(!adapter.post.copied_cached && !adapter.post.cached_frames);

    /* The cached copy takes 30 ms of the clock, so its start and its end are
     * different times (card #306). */
    source_clock_step = 300000;
    PRESENT(whole);
    source_clock_step = 1;
    SHOWS(back);
    CHECK(adapter.post.presents == 1 && adapter.post.copied_cached &&
          adapter.post.cached_frames == 1 && adapter.post.frames == 2 &&
          !adapter.post.checks && adapter.post.last_us == 30000);
    /* The first copy took no whole microsecond: the longest copy and both
     * totals are this one's (card #323). */
    CHECK(adapter.post.max_us == 30000 && adapter.post.total_us == 30000 &&
          adapter.post.cached_total_us == 30000);

    /* The next look, with nothing new, reads the primary and finds that it
     * differs: counted, and the primary's picture wins. What differed is
     * logged, with the time from the cached copy's end to this check's start:
     * here 50 ms and the clock's step to that start, 70 ms. Counted from the
     * cached copy's start it would be 100 ms; counted to this check's end,
     * whose copy takes 20 ms, 90 ms (card #323). */
    CHECK(!adapter.post.mismatch_log.mismatches);
    source_clock_step = 500000;
    (void)source_address_clock(NULL);
    source_clock_step = 200000;
    CHECK(osvgpu_wddm_post_refresh(&adapter) == TRUE);
    source_clock_step = 1;
    /* A shorter copy that was not from a cached surface: the maximum stays,
     * the total grows and the cached total does not. */
    CHECK(adapter.post.last_us == 20000 && adapter.post.max_us == 30000 &&
          adapter.post.total_us == 50000 &&
          adapter.post.cached_total_us == 30000);
    check_post_mismatch(1, 1, 1280 * 800, 0, 0, 1279, 799, back[0],
                        ramfb_primary[0]);
    CHECK(adapter.post.mismatch_log.version == 1 &&
          adapter.post.mismatch_log.entry_bytes == 40 &&
          adapter.post.mismatch_log.capacity == OSVGPU_WDDM_POST_MISMATCHES &&
          adapter.post.mismatch_log.mismatches == 1 &&
          adapter.post.mismatch_log.entry[0].frame == adapter.post.frames &&
          adapter.post.mismatch_log.entry[0].since_cached_us == 70000);
    SHOWS(ramfb_primary);
    CHECK(adapter.post.checks == 1 && adapter.post.check_mismatches == 1 &&
          !adapter.post.copied_cached);
    CHECK(osvgpu_wddm_post_refresh(&adapter) == FALSE);
    CHECK(adapter.post.checks == 1);

    /* Where they agree, the unused top byte does not count. */
    for (i = 0; i < 1280 * 800; ++i)
        back[i] = ramfb_primary[i] | 0xff000000u;
    source_clock_step = 400000;
    PRESENT(whole);
    source_clock_step = 1;
    SHOWS(back);
    /* A longer cached copy: a new maximum, and both totals grow. */
    CHECK(adapter.post.max_us == 40000 && adapter.post.total_us == 90000 &&
          adapter.post.cached_total_us == 70000);
    CHECK(osvgpu_wddm_post_refresh(&adapter) == FALSE);
    CHECK(adapter.post.checks == 2 && adapter.post.check_mismatches == 1 &&
          adapter.post.mismatch_log.mismatches == 1);

    /* Three lone pixels: the box is around all of them, each of its sides
     * moved by a row after the first, and the values are those of the first
     * in row order. */
    const ULONG high = 3 * 1280 + 900, low = 10 * 1280 + 5,
                last = 12 * 1280 + 1000;
    back[low] ^= 0x00000001u;
    back[high] ^= 0x00010000u;
    back[last] ^= 0x00000200u;
    PRESENT(whole);
    CHECK(osvgpu_wddm_post_refresh(&adapter) == TRUE);
    check_post_mismatch(2, 3, 3, 5, 3, 1000, 12, back[high],
                        ramfb_primary[high]);
    /* A change found by a look that follows no cached copy is no check, and
     * is not logged. */
    ramfb_primary[low] ^= 0x00000100u;
    CHECK(osvgpu_wddm_post_refresh(&adapter) == TRUE);
    CHECK(adapter.post.checks == 3 && adapter.post.mismatch_log.mismatches == 2);
    ramfb_primary[low] ^= 0x00000100u;
    (void)osvgpu_wddm_post_refresh(&adapter);
    back[low] = ramfb_primary[low] | 0xff000000u;
    back[high] = ramfb_primary[high] | 0xff000000u;
    back[last] = ramfb_primary[last] | 0xff000000u;
    /* The log keeps the last 16: mismatches 17 and 18 take the places of 1
     * and 2, and 3 is still there. Number n differs in pixel (n, n) only. */
    for (i = 3; i <= 18; ++i) {
        const ULONG at = i * 1280 + i;
        back[at] ^= 0x00000010u;
        PRESENT(whole);
        CHECK(osvgpu_wddm_post_refresh(&adapter) == TRUE);
        back[at] ^= 0x00000010u;
    }
    CHECK(adapter.post.mismatch_log.mismatches == 18 &&
          adapter.post.check_mismatches == 18);
    for (i = 3; i <= 18; ++i)
        check_post_mismatch(i, i + 1, 1, i, i, i, i,
                            ramfb_primary[i * 1280 + i] ^ 0x00000010u,
                            ramfb_primary[i * 1280 + i]);
    /* The trace is the log. */
    const unsigned records = post_diff_records;
    osvgpu_wddm_post_record(&adapter.post);
    CHECK(post_diff_records == records + 1 &&
          !memcmp(&post_diff_record, &adapter.post.mismatch_log,
                  sizeof(post_diff_record)));

    /* A source is read only right after its Present: its owner draws the next
     * frame into it. */
    for (i = 0; i < 1280 * 800; ++i)
        back[i] = ramfb_primary[i] ^ 0x00020202u;
    (void)osvgpu_wddm_post_refresh(&adapter);
    SHOWS(ramfb_primary);

    /* A flip since the last copy: the primary may have been drawn otherwise. */
    osvgpu_wddm_post_retired(&adapter.post, &whole);
    adapter.flip_latch_count = 1;
    (void)osvgpu_wddm_post_refresh(&adapter);
    SHOWS(ramfb_primary);
    /* The next Present after it is read from its source again. */
    PRESENT(whole);
    SHOWS(back);

    /* A Present to another primary, a partial one, and a partial one that
     * retires after a whole one all read the primary. */
    PRESENT(elsewhere);
    SHOWS(ramfb_primary);
    PRESENT(whole);
    PRESENT(part);
    SHOWS(ramfb_primary);
    PRESENT(whole);
    osvgpu_wddm_post_retired(&adapter.post, &whole);
    osvgpu_wddm_post_retired(&adapter.post, &part);
    (void)osvgpu_wddm_post_refresh(&adapter);
    SHOWS(ramfb_primary);

    /* A source that cannot be read as this picture. */
    for (UINT bad = 0; bad < 6; ++bad) {
        PRESENT(part);
        if (bad == 0) source.desc.format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
        if (bad == 1) source.desc.width = 1279;
        if (bad == 2) source.desc.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS;
        if (bad == 3) source.backing_system_address = NULL;
        if (bad == 4) source.desc.allocation_bytes = SURFACE_BYTES - 5120;
        if (bad == 5) source.magic = 0;
        PRESENT(whole);
        SHOWS(ramfb_primary);
        CHECK(!adapter.post.copied_cached);
        source = primary;
        source.backing_system_address = back;
    }
    source.desc.format = OSVGPU_DXGI_FORMAT_BGRX8_UNORM;
    PRESENT(whole);
    SHOWS(back);
    source.desc.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;

    /* An allocation that is going away is forgotten, in the last frame and in
     * packets still queued. */
    osvgpu_wddm_post_retired(&adapter.post, &whole);
    adapter.graphics_queue_head = OSVGPU_WDDM_SUBMIT_QUEUE_SIZE - 1;
    adapter.graphics_queue_count = 2;
    adapter.graphics_queue[OSVGPU_WDDM_SUBMIT_QUEUE_SIZE - 1].frame = whole;
    adapter.graphics_queue[0].frame = whole;
    osvgpu_wddm_post_drop(&adapter, &source);
    CHECK(adapter.post.latest.destination == &primary && !adapter.post.latest.source);
    for (i = 0; i < 2; ++i) {
        const osvgpu_wddm_post_frame *queued = &adapter.graphics_queue[
            (OSVGPU_WDDM_SUBMIT_QUEUE_SIZE - 1 + i) % OSVGPU_WDDM_SUBMIT_QUEUE_SIZE].frame;
        CHECK(queued->destination == &primary && !queued->source);
    }
    (void)osvgpu_wddm_post_refresh(&adapter);
    SHOWS(ramfb_primary);
    adapter.graphics_queue[0].frame = whole;
    adapter.post.latest = whole;
    osvgpu_wddm_post_drop(&adapter, &primary);
    CHECK(!adapter.post.latest.destination && !adapter.post.latest.source &&
          !adapter.graphics_queue[0].frame.destination &&
          !adapter.graphics_queue[0].frame.source);
    adapter.graphics_queue_head = adapter.graphics_queue_count = 0;

    /* A hidden source is black, and the next look is not taken for a check. */
    PRESENT(whole);
    frames = adapter.post.checks;
    adapter.display_source_visible = FALSE;
    (void)osvgpu_wddm_post_refresh(&adapter);
    CHECK(!ramfb_surface[0] && !ramfb_surface[1280 * 800 - 1] && !adapter.post.copied_cached);
    adapter.display_source_visible = TRUE;
    (void)osvgpu_wddm_post_refresh(&adapter);
    SHOWS(ramfb_primary);
    CHECK(adapter.post.checks == frames);

    /* The copy thread. A still picture: the first look with nothing new comes
     * at the eighth tick, the next ones at every thirtieth. A new thread has
     * seen no change, so the counters start from nothing. */
    adapter.post.presents = adapter.post.copied_presents = 0;
    adapter.flip_latch_count = adapter.post.copied_flips = 0;
    frames = adapter.post.frames;
    post_timeouts_left = OSVGPU_WDDM_POST_IDLE_TICKS +
        2 * OSVGPU_WDDM_POST_STATIC_TICKS - 1;
    osvgpu_wddm_post_thread(&adapter);
    CHECK(adapter.post.frames == frames + 2 &&
          post_last_period == OSVGPU_WDDM_POST_PERIOD_100NS);
    frames = adapter.post.frames;
    post_timeouts_left = OSVGPU_WDDM_POST_IDLE_TICKS +
        2 * OSVGPU_WDDM_POST_STATIC_TICKS;
    osvgpu_wddm_post_thread(&adapter);
    CHECK(adapter.post.frames == frames + 3);
    /* Drawing without a Present keeps it at every eighth tick. */
    frames = adapter.post.frames;
    post_drawing = ramfb_primary;
    post_timeouts_left = 4 * OSVGPU_WDDM_POST_IDLE_TICKS;
    osvgpu_wddm_post_thread(&adapter);
    post_drawing = NULL;
    CHECK(adapter.post.frames == frames + 4);
    /* A finished Present is copied at the next tick, from its source. The
     * wait after that copy is what the copy left of the shorter period, never
     * less than the shortest wait; a look that copies nothing waits the whole
     * shorter period again. The clock advances once during a copy. */
    static const struct { ULONG copy_us; LONGLONG wait; } paces[] = {
        {0, 300000}, {700, 293000}, {11000, 190000}, {19999, 100010},
        {20000, 100000}, {25000, 100000}, {31000, 100000},
        {1000000, 100000},
    };
    for (i = 0; i < RTL_NUMBER_OF(paces); ++i) {
        /* A new thread has seen no change. */
        adapter.post.presents = adapter.post.copied_presents = 0;
        frames = adapter.post.cached_frames;
        osvgpu_wddm_post_retired(&adapter.post, &whole);
        source_clock_step = paces[i].copy_us ?
            (LONGLONG)paces[i].copy_us * 10 : 1;
        post_timeouts_left = 2;
        osvgpu_wddm_post_thread(&adapter);
        source_clock_step = 1;
        CHECK(adapter.post.cached_frames == frames + 1 &&
              adapter.post.last_us == paces[i].copy_us &&
              post_previous_period == paces[i].wait &&
              post_last_period == OSVGPU_WDDM_POST_CACHED_PERIOD_100NS);
    }
    /* A look that reaches the refresh after a cached copy and copies nothing,
     * here with the primary unreadable, waits the whole shorter period: the
     * last copy's time is not that look's. */
    adapter.post.presents = adapter.post.copied_presents = 0;
    osvgpu_wddm_post_retired(&adapter.post, &whole);
    source_clock_step = 110000;
    (void)osvgpu_wddm_post_refresh(&adapter);
    source_clock_step = 1;
    CHECK(adapter.post.copied_cached && adapter.post.last_us == 11000);
    frames = adapter.post.frames;
    primary.backing_system_address = NULL;
    post_timeouts_left = 1;
    osvgpu_wddm_post_thread(&adapter);
    primary.backing_system_address = ramfb_primary;
    CHECK(adapter.post.frames == frames && adapter.post.copied_cached &&
          post_last_period == OSVGPU_WDDM_POST_CACHED_PERIOD_100NS);

    osvgpu_wddm_post_stop(&adapter);
    CHECK(!surface_live && !scratch_live);
    /* A restart knows nothing of the last frame. */
    adapter.post.latest = whole;
    post_answer_framebuffer();
    osvgpu_wddm_post_start(&adapter);
    CHECK(!adapter.post.latest.destination && !adapter.post.latest.source &&
          !adapter.post.copied_cached && !adapter.post.cached_frames &&
          !adapter.post.checks && !adapter.post.check_mismatches &&
          !adapter.post.mismatch_log.mismatches &&
          !adapter.post.mismatch_log.entry[0].diff.pixels &&
          adapter.post.mismatch_log.version == 1);
    osvgpu_wddm_post_stop(&adapter);
    fwcfg_mode = FWCFG_ABSENT;
#undef PRESENT
#undef SHOWS
    puts("POST framebuffer: cached source after a whole Present, fallbacks, forgetting, idle checks and schedule passed");
}

static void check_system_display_enable(void)
{
    PDXGKDDI_SYSTEM_DISPLAY_ENABLE enable = osvgpu_wddm_system_display_enable;
    UINT width = 123, height = 456;
    D3DDDIFORMAT format = D3DDDIFMT_UNKNOWN;

    RtlZeroMemory(&adapter, sizeof(adapter));
    CHECK(enable(&adapter, 0, NULL, &width, &height, &format) ==
          STATUS_NOT_SUPPORTED);
    CHECK(enable(&adapter, 1, NULL, &width, &height, &format) ==
          STATUS_NOT_SUPPORTED);
    CHECK(enable(NULL, 0, NULL, &width, &height, &format) ==
          STATUS_INVALID_PARAMETER);
    CHECK(enable(&adapter, 0, NULL, NULL, &height, &format) ==
          STATUS_INVALID_PARAMETER);
    CHECK(width == 123 && height == 456 && format == D3DDDIFMT_UNKNOWN);
}

static osvgpu_wddm_adapter *concurrent_adapter;
static ULONGLONG concurrent_reported_offset;
static VOID APIENTRY notify_interleaved_vsync(HANDLE device, DXGKARGCB_NOTIFY_INTERRUPT_DATA *data)
{
    CHECK(device == concurrent_adapter && data->InterruptType == DXGK_INTERRUPT_CRTC_VSYNC);
    concurrent_reported_offset = data->CrtcVsync.PhysicalAddress.QuadPart;
}
static void interrupt_legacy_publish(void)
{
    DXGK_MULTIPLANE_OVERLAY_PLANE3 plane = {0};
    DXGK_MULTIPLANE_OVERLAY_PLANE3 *planes[] = {&plane};
    DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 args = {
        .PlaneCount = 1, .ppPlanes = planes,
    };
    CHECK(lock_depth == 1);
    CHECK(osvgpu_wddm_set_source_address_mpo3(concurrent_adapter, &args) == STATUS_SUCCESS);
    CHECK(!osvgpu_wddm_primary_allocation(&concurrent_adapter->primary_binding));
    CHECK(!osvgpu_wddm_primary_offset(&concurrent_adapter->primary_binding));
    CHECK(osvgpu_wddm_report_vsync(concurrent_adapter) && concurrent_reported_offset == 0);
    CHECK(lock_depth == 1);
}

static void check_primary_interleave(void)
{
    static osvgpu_wddm_adapter adapter;
    osvgpu_wddm_allocation a = {.magic = OSVGPU_WDDM_ALLOCATION_MAGIC,
        .desc.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM,
        .desc.allocation_bytes = PAGE_SIZE};
    osvgpu_wddm_allocation b = a;
    a.backing_system_address = &a;
    b.backing_system_address = &b;
    DXGKARG_SETVIDPNSOURCEADDRESS mode = {
        .hAllocation = &a, .PrimaryAddress.QuadPart = 0x1000,
        .PrimarySegment = OSVGPU_APERTURE_SEGMENT_ID,
    };
    DXGKARG_SETVIDPNSOURCEVISIBILITY visible = {.Visible = TRUE};
    CHECK(osvgpu_wddm_set_vidpn_source_visibility(&adapter, &visible) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_set_vidpn_source_address(&adapter, &mode) == STATUS_SUCCESS);
    concurrent_adapter = &adapter;
    adapter.dxgk.DeviceHandle = &adapter;
    adapter.dxgk.DxgkCbNotifyInterrupt = notify_interleaved_vsync;
    before_primary_exchange = interrupt_legacy_publish;
    mode.hAllocation = &b;
    mode.PrimaryAddress.QuadPart = 0x2000;
    CHECK(osvgpu_wddm_set_vidpn_source_address(&adapter, &mode) == STATUS_SUCCESS);
    CHECK(!before_primary_exchange && !lock_depth);
    DECLSPEC_ALIGN(16) LONG64 snapshot[2];
    osvgpu_wddm_primary_read(&adapter.primary_binding, snapshot);
    CHECK(snapshot[0] == (LONG64)(ULONG_PTR)&b && snapshot[1] == 0x2000);
    CHECK(osvgpu_wddm_report_vsync(&adapter) && concurrent_reported_offset == 0x2000);
    after_primary_exchange = interrupt_legacy_publish;
    CHECK(osvgpu_wddm_set_vidpn_source_address(&adapter, &mode) == STATUS_SUCCESS);
    CHECK(!after_primary_exchange && !lock_depth);
    osvgpu_wddm_primary_read(&adapter.primary_binding, snapshot);
    CHECK(!snapshot[0] && !snapshot[1]);
    CHECK(osvgpu_wddm_report_vsync(&adapter) && concurrent_reported_offset == 0);
    puts("MPO3 disable before and after legacy atomic publication: coherent binding and vblank offset");
}

/* The form a GPU-MMU boot used to name a primary, segment 0 at address 0, is
 * taken in a GPU-MMU build only (card #240). Nothing else about segment 0 is. */
static void check_segment0_primary(void)
{
    static osvgpu_wddm_adapter adapter;
    static osvgpu_wddm_allocation a, bad;
    a.magic = OSVGPU_WDDM_ALLOCATION_MAGIC;
    a.desc.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    a.desc.allocation_bytes = PAGE_SIZE;
    a.backing_system_address = &a;
    adapter.dxgk.DeviceHandle = &adapter;
    adapter.dxgk.DxgkCbNotifyInterrupt = notify_interleaved_vsync;
    concurrent_adapter = &adapter;
    DECLSPEC_ALIGN(16) LONG64 snapshot[2];
    DXGKARG_SETVIDPNSOURCEADDRESS mode = {.hAllocation = &a, .PrimarySegment = 0};
    CHECK(osvgpu_wddm_set_vidpn_source_address(&adapter, &mode) ==
          (OSVGPU_INTERNAL_GPUMMU ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER));
    osvgpu_wddm_primary_read(&adapter.primary_binding, snapshot);
    CHECK(snapshot[0] == (OSVGPU_INTERNAL_GPUMMU ? (LONG64)(ULONG_PTR)&a : 0) &&
          snapshot[1] == 0);
    CHECK(osvgpu_wddm_report_vsync(&adapter) && concurrent_reported_offset == 0);
    osvgpu_wddm_primary_publish(&adapter.primary_binding, NULL, 0);
    mode.PrimaryAddress.QuadPart = 0x1000;
    CHECK(osvgpu_wddm_set_vidpn_source_address(&adapter, &mode) ==
          STATUS_INVALID_PARAMETER);
    /* Nor segment 0 at the aperture's base address, which is offset 0 in the
     * aperture segment. */
    mode.PrimaryAddress.QuadPart = OSVGPU_APERTURE_BASE;
    CHECK(osvgpu_wddm_set_vidpn_source_address(&adapter, &mode) ==
          STATUS_INVALID_PARAMETER);
    mode.PrimaryAddress.QuadPart = 0;
    mode.PrimarySegment = OSVGPU_APERTURE_SEGMENT_ID + 1u;
    CHECK(osvgpu_wddm_set_vidpn_source_address(&adapter, &mode) ==
          STATUS_INVALID_PARAMETER);
    /* The rest of the checks on the primary still hold for the segment 0 form. */
    mode.PrimarySegment = 0;
    bad = a;
    mode.hAllocation = &bad;
    bad.backing_system_address = NULL;
    CHECK(osvgpu_wddm_set_vidpn_source_address(&adapter, &mode) ==
          STATUS_INVALID_PARAMETER);
    bad = a;
    bad.desc.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM + 1u;
    CHECK(osvgpu_wddm_set_vidpn_source_address(&adapter, &mode) ==
          STATUS_INVALID_PARAMETER);
    bad = a;
    bad.magic = 0;
    CHECK(osvgpu_wddm_set_vidpn_source_address(&adapter, &mode) ==
          STATUS_INVALID_PARAMETER);
    /* The primary extends one page past the end, even on a 4 GiB aperture. */
    bad = a;
    bad.desc.allocation_bytes = 2 * PAGE_SIZE;
    mode.PrimarySegment = OSVGPU_APERTURE_SEGMENT_ID;
    mode.PrimaryAddress.QuadPart = OSVGPU_APERTURE_BASE + OSVGPU_APERTURE_SIZE - PAGE_SIZE;
    CHECK(osvgpu_wddm_set_vidpn_source_address(&adapter, &mode) ==
          STATUS_INVALID_PARAMETER);
    CHECK(!osvgpu_wddm_primary_allocation(&adapter.primary_binding) && !lock_depth);
    puts(OSVGPU_INTERNAL_GPUMMU ? "segment 0 primary: taken at address 0 (GPU-MMU build)" :
         "segment 0 primary: refused (default build)");
}

static void check_admission_identity(void)
{
    static osvgpu_wddm_adapter isolated;
    isolated.source_identity_chars = 8;
    isolated.physical_device = (PDEVICE_OBJECT)&isolated;
    isolated.graphics_publication.attempt = 7;
    isolated.graphics_stop_publication_valid = TRUE;
    isolated.graphics_stop_publication.attempt = 5;
    osvgpu_wddm_open_graphics_admission(&isolated, isolated.physical_device);
    const LONG64 start = isolated.source_identity_start;
    CHECK(start && isolated.graphics_accepting_submissions &&
          !isolated.graphics_publication.attempt && !isolated.graphics_stop_publication_valid);
    isolated.graphics_publication.attempt = 8;
    osvgpu_wddm_stop_graphics_completion(&isolated);
    CHECK(!isolated.source_identity_start && !isolated.graphics_accepting_submissions &&
          isolated.graphics_stop_publication_valid && isolated.graphics_stop_publication.attempt == 8);
    isolated.graphics_publication.attempt = 9;
    osvgpu_wddm_stop_graphics_completion(&isolated);
    CHECK(isolated.graphics_stop_publication.attempt == 8);
    osvgpu_wddm_open_graphics_admission(&isolated, isolated.physical_device);
    CHECK(isolated.source_identity_start && isolated.source_identity_start != start &&
          isolated.graphics_accepting_submissions && !isolated.graphics_publication.attempt &&
          !isolated.graphics_stop_publication_valid);
    osvgpu_wddm_stop_graphics_completion(&isolated);
    osvgpu_wddm_open_graphics_admission(&isolated, NULL);
    CHECK(!isolated.source_identity_start && isolated.graphics_accepting_submissions);
    puts("WDDM admission identity and publication reset/freeze passed");
}

#if OSVGPU_INTERNAL_SCREEN_CAPTURE
static void check_capture_power_down(void)
{
    RtlZeroMemory(&adapter, sizeof(adapter));
    timers = flushes = unmaps = 0;
    adapter.source_identity_start = 3;
    adapter.bar0 = &bar;
    adapter.dxgk.DeviceHandle = &adapter;
    capture_held = TRUE;
    CHECK(osvgpu_wddm_set_power_state(&adapter, 0, PowerDeviceD3,
        PowerActionSleep) == STATUS_SUCCESS);
    CHECK(capture_held && !adapter.capture_closed);
    CHECK(osvgpu_wddm_set_power_state(&adapter, (ULONG)-1, PowerDeviceD3,
        PowerActionSleep) == STATUS_SUCCESS);
    CHECK(!capture_held && adapter.capture_closed && adapter.capture_drained.Header.SignalState);
    CHECK(adapter.source_identity_start == 3 && adapter.bar0 == &bar &&
        adapter.dxgk.DeviceHandle == &adapter && !unmaps);
    puts("Capture rundown: adapter power-down waits; child power-down leaves admission open");
}
#endif

static void check_destroy_pageable_batch(void)
{
    HANDLE handles[9];
    for (UINT i = 0; i < RTL_NUMBER_OF(handles); ++i)
        handles[i] = &private_backing;
    RtlZeroMemory(&adapter, sizeof(adapter));
    adapter.d16_active_source = &private_backing;
    /* Distinct from NULL, so a handle read after the raise cannot match. */
    adapter.d16_active_destination = (osvgpu_wddm_allocation *)&message;
    for (UINT count = 1; count <= RTL_NUMBER_OF(handles); count += 8) {
        pageable_handle = &handles[0];
        CHECK(osvgpu_wddm_mark_allocations_destroying(&adapter, count, handles) ==
            STATUS_DEVICE_BUSY);
        CHECK(handles[0] == NULL && pageable_handle_value == &private_backing);
        handles[0] = pageable_handle_value;
        pageable_handle = NULL;
        CHECK(allocation_count == allocation_frees);
    }
}

static void arm_private_backing(BOOLEAN remote)
{
    adapter.texture_backing = ExAllocatePool2(POOL_FLAG_NON_PAGED,
        sizeof(private_backing), OSVGPU_WDDM_ALLOCATION_TAG);
    CHECK(adapter.texture_backing == &private_backing);
    remote_backing_live = remote;
}

/* Stop releases an idle adapter's private backing: after its own acknowledged
 * unmap, or (adopt) after the root FREE without a per-object RPC. */
static void check_private_backing_cycles(void)
{
    for (UINT cycle = 0; cycle != 5; ++cycle) {
        RtlZeroMemory(&adapter, sizeof(adapter));
        adapter.bar0 = &bar;
        adapter.bar0_length = 1;
        adapter.message_page = &message;
        adapter.message_published = TRUE;
        arm_private_backing(TRUE);
#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
        if (cycle != 0) {
            /* The adopt fixture verifies the corresponding root FREE. */
            adapter.adopt_client_freed = TRUE;
            remote_backing_live = FALSE;
        }
#endif
        private_abandoned_trace = 0;
        osvgpu_wddm_release_private_backings(&adapter, FALSE);
        CHECK(!adapter.texture_backing && !private_backing_live);
        CHECK(!remote_backing_live && !private_abandoned_trace);
        osvgpu_wddm_release_private_backings(&adapter, TRUE);
        CHECK(!private_abandoned_trace && !lock_depth);
        CHECK(allocation_count == allocation_frees);
    }
}

/* Unproven host release: Stop keeps the backing; Remove frees only the
 * descriptor and keeps its pages, so no driver pool outlives the image. */
static void check_private_backing_abandon(void)
{
    RtlZeroMemory(&adapter, sizeof(adapter));
    adapter.dxgk.DeviceHandle = &adapter;
    adapter.dxgk.DxgkCbSynchronizeExecution = synchronize;
    adapter.dxgk.DxgkCbNotifyInterrupt = notify_interrupt;
    adapter.dxgk.DxgkCbQueueDpc = queue_dpc;
    adapter.graphics_snapshot_work_item = (PIO_WORKITEM)&snapshot;
    adapter.graphics_timeout_work_item = (PIO_WORKITEM)&timeout;
    arm_stop_device();
    adapter.message_page = &message;
    adapter.message_published = TRUE;
    arm_private_backing(TRUE);
    private_abandoned_trace = 0;
    /* An active submission at Stop blocks restart: no unmap RPC is sent. */
    CHECK(osvgpu_wddm_stop_device(&adapter) == STATUS_SUCCESS);
    CHECK(adapter.graphics_restart_blocked);
    CHECK(adapter.texture_backing == &private_backing && private_backing_live);
    CHECK(remote_backing_live && !private_abandoned_trace);
    /* The fixture's documented Stop, Stop, Remove sequence. */
    CHECK(osvgpu_wddm_stop_device(&adapter) == STATUS_SUCCESS);
    CHECK(adapter.texture_backing == &private_backing && !private_abandoned_trace);
    CHECK(osvgpu_wddm_remove_device(&adapter) == STATUS_SUCCESS);
    CHECK(!private_backing_live && remote_backing_live);
    CHECK(private_abandoned_trace == 1);
    CHECK(allocation_count == allocation_frees);
    remote_backing_live = FALSE;
    timers = flushes = waits = unmaps = pages = items = contexts = 0;
    CHECK(!post_mutex_depth);
    puts("private backing: released when the host release is proven, descriptor "
         "freed and pages kept otherwise passed");
}

#if OSVGPU_INTERNAL_HW_CURSOR
static void check_cursor_ddis(void)
{
    static osvgpu_wddm_adapter cursor_adapter;
    ULONG scanout[] = {0xff111111, 0xff222222, 0xff333333, 0xff444444};
    ULONG argb = 0xff123456;
    cursor_adapter.pointer = &replay_cursor;
    cursor_adapter.post.view = (PUCHAR)scanout;
    cursor_adapter.post.drawn = TRUE;
    cursor_adapter.post.source_width = cursor_adapter.post.info.Width = 2;
    cursor_adapter.post.source_height = cursor_adapter.post.info.Height = 2;
    cursor_adapter.post.info.Pitch = 8;
    cursor_adapter.display_source_visible = TRUE;
    DXGKARG_SETPOINTERPOSITION position = {.X = 1, .Y = 1, .Flags.Visible = 1};
    DXGKARG_SETPOINTERSHAPE shape = {
        .Width = 1, .Height = 1, .Pitch = 4, .pPixels = &argb, .Flags.Color = 1,
    };
    CHECK(osvgpu_wddm_set_pointer_position(&cursor_adapter, &position) == STATUS_SUCCESS &&
        !replay_cursor.visible && !replay_cursor.generation);
    cursor_adapter.display_mode_active = TRUE;
    CHECK(osvgpu_wddm_set_pointer_shape(&cursor_adapter, &shape) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_set_pointer_position(&cursor_adapter, &position) == STATUS_SUCCESS);
    argb = 0;
    osvgpu_wddm_post_cursor_only(&cursor_adapter);
    CHECK(scanout[3] == 0xff123456 && replay_cursor.generation == 2);
    position.X = 0;
    CHECK(osvgpu_wddm_set_pointer_position(&cursor_adapter, &position) == STATUS_SUCCESS);
    osvgpu_wddm_post_cursor_only(&cursor_adapter);
    CHECK(scanout[2] == 0xff123456 && scanout[3] == 0xff444444);
    position.Flags.Visible = 0;
    CHECK(osvgpu_wddm_set_pointer_position(&cursor_adapter, &position) == STATUS_SUCCESS);
    osvgpu_wddm_post_cursor_only(&cursor_adapter);
    CHECK(scanout[2] == 0xff333333 && !replay_cursor.under.height && !cursor_mutex_depth);
    puts("Cursor DDIs: retained shape and position, disabled path, overlay move and hide passed");
}
#endif

void mainCRTStartup(void)
{
    check_admission_identity();
    check_destroy_pageable_batch();
    check_private_backing_cycles();
    check_private_backing_abandon();
    check_primary_interleave();
    check_segment0_primary();
    check_system_display_enable();
    check_vidpn_timing();
    check_display_modes();
    check_vsync();
    check_stop(FALSE, FALSE);
    check_stop(TRUE, FALSE);
    check_stop(FALSE, TRUE);
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
    puts("Capture rundown: StopDevice and RemoveDevice wait before identity/BAR/DXGK teardown; overlapping closer waits");
    check_capture_power_down();
#endif
    check_post_display();
    check_post_release();
    check_post_resize();
    check_post_cached();
#if OSVGPU_INTERNAL_HW_CURSOR
    check_cursor_ddis();
#endif
    printf("WDDM ordinary stop, POST fallback, RemoveDevice cleanup, and system-display enable rejection passed\n");
    ExitProcess(0);
}
