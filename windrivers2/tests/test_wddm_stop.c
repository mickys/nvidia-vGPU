// SPDX-License-Identifier: MIT
/* CPU-only fixture using WDK DDIs and mocked teardown services. */
#include <ntddk.h>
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
#undef InterlockedCompareExchange128
#include <stdio.h>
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

#define OSVGPU_WDDM_TAG '2gvO'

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
static volatile LONG osvgpu_wddm_scanline_call_count;
static volatile LONG osvgpu_wddm_control_interrupt_call_count;
static volatile LONG osvgpu_wddm_source_address_count;
static DECLSPEC_ALIGN(8) volatile LONG64 osvgpu_wddm_identity_start_sequence;
static volatile LONG osvgpu_wddm_display_commit_count;
static volatile LONG osvgpu_wddm_is_supported_vidpn_count;
static volatile LONG osvgpu_wddm_enum_vidpn_cofunc_count;
static volatile LONG osvgpu_wddm_recommend_monitor_modes_count;

static NTSTATUS osvgpu_wddm_mode_result(ULONG tag, NTSTATUS status)
{
    UNREFERENCED_PARAMETER(tag);
    return status;
}

static void osvgpu_wddm_record_qword(PCWSTR name, ULONGLONG value)
{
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

/* Intercept only the registry write; extract the real telemetry formatter. */
static void osvgpu_wddm_record_value(PCWSTR name, ULONG type,
    const void *data, ULONG bytes)
{
    struct {
        ULONGLONG time_100ns;
        ULONG version, status, uid, state, action, reserved;
    } record;

    CHECK(!wcscmp(name, L"StopReleasePostDisplayTrace"));
    CHECK(type == REG_BINARY && bytes == sizeof(record));
    RtlCopyMemory(&record, data, sizeof(record));
    CHECK(record.time_100ns == 1 && record.version == 1 &&
          !record.state && !record.action && !record.reserved);
    restart_status = record.status;
    restart_target = record.uid;
    ++restart_records;
}

static volatile LONG osvgpu_wddm_source_visibility_count;
static volatile LONG osvgpu_wddm_device_descriptor_sequence;
static volatile LONG osvgpu_wddm_child_callback_count;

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

static void check_lock_acquire(void)
{
    CHECK(lock_depth++ == 0);
    ++lock_acquires;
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
static volatile LONG osvgpu_wddm_informational_etw_enabled;

static LARGE_INTEGER source_address_clock(PLARGE_INTEGER frequency)
{
    static LONGLONG tick;
    CHECK(frequency == NULL);
    return (LARGE_INTEGER){.QuadPart = ++tick};
}

#undef KeGetCurrentIrql
#define KeGetCurrentIrql() PASSIVE_LEVEL
#define KeQueryPerformanceCounter source_address_clock
#define PsGetCurrentProcessId() ((HANDLE)(ULONG_PTR)17)
#define PsGetCurrentThreadId() ((HANDLE)(ULONG_PTR)23)
#include "stop_callbacks.inc"
#include "../src/kmd/osvgpu_wddm_mpo.inc"

static osvgpu_wddm_stop_preempt_receipt stop_preempt_record;
static void osvgpu_wddm_record_binary(PWSTR name, const void *data, ULONG bytes)
{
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

static void unmap_bar(PVOID address, SIZE_T size)
{
    CHECK(address == &bar && size == 1 && !unmaps && waits == 2);
    CHECK(adapter.dxgk.DeviceHandle == &adapter);
    ++unmaps;
}

static void free_page(PVOID address)
{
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

static void free_context(PVOID context, ULONG tag)
{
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
#define OFFER_LIMIT 8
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
    CHECK(period == 165792 && due == -158400 && arms == 1);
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
    clock_ticks += period;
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
    CHECK(!vidpn_refs && arms == 1 && !cancels && period == 165792);
    CHECK(osvgpu_wddm_primary_offset(&adapter.primary_binding) == 0x1234000 &&
          osvgpu_wddm_primary_allocation(&adapter.primary_binding) == &primary);
    clock_ticks += period;
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 3 && reported_address == 0x1234000);

    *signal = nominal;
    CHECK(commit(&adapter, &functional) == STATUS_SUCCESS);
    CHECK(!vidpn_refs && period == 166667 && arms == 2 && due < 0);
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
    clock_ticks += period;
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 4);
    power.Flags.PathPoweredOff = FALSE;
    CHECK(commit(&adapter, &power) == STATUS_SUCCESS);
    CHECK(!vidpn_refs && period == 166667 && arms == 3);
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
    clock_ticks += period;
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 5 && dpc_requests == 5);

    num_paths = 1;
    *signal = edid_signal;
    CHECK(commit(&adapter, &functional) == STATUS_SUCCESS);
    CHECK(!vidpn_refs && period == 165792 && arms == 4);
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
    CHECK(period == 165792 && arms == 4);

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
    CHECK(!vidpn_refs && period == 165792 && arms == 4);

    *signal = nominal;
    signal->PixelRate = 40000000;
    CHECK(commit(&adapter, &functional) == STATUS_NOT_SUPPORTED);
    *signal = edid_signal;
    signal->HSyncFreq.Numerator = 1;
    signal->HSyncFreq.Denominator = 1;
    CHECK(commit(&adapter, &functional) == STATUS_NOT_SUPPORTED);
    signal->HSyncFreq.Denominator = 0;
    CHECK(commit(&adapter, &functional) == STATUS_NOT_SUPPORTED);
    CHECK(!vidpn_refs && period == 165792 && arms == 4);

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
    clock_ticks += period;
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
    CHECK(period == 166667 && due < 0);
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
    clock_ticks += period;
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
    CHECK(arms == 1);
    clock_ticks += 3 * period;
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 2 && dpc_requests == 2 && reported_address == 0x987000);

    CHECK(control(&adapter, DXGK_INTERRUPT_CRTC_VSYNC, FALSE) == STATUS_SUCCESS);
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 2 && cancels == 1);
    CHECK(control(&adapter, DXGK_INTERRUPT_CRTC_VSYNC, TRUE) == STATUS_SUCCESS);
    CHECK(arms == 2);
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 2); /* Old expiry before the new deadline. */

    fail_synchronize = TRUE;
    clock_ticks += period;
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 2 && dpc_requests == 2 && adapter.vsync_report_count == 2);
    CHECK(adapter.vsync_notify_status == STATUS_UNSUCCESSFUL && !adapter.vsync_callback_ran);
    fail_synchronize = FALSE;

    CHECK(commit(&adapter, &empty) == STATUS_SUCCESS);
    CHECK(!adapter.display_mode_active && !osvgpu_wddm_primary_offset(&adapter.primary_binding) &&
          !osvgpu_wddm_primary_allocation(&adapter.primary_binding));
    clock_ticks += period;
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 2 && dpc_requests == 2);

    adapter.display_mode_active = 1;
    osvgpu_wddm_stop_vsync(&adapter);
    CHECK(timers == 1 && !adapter.vsync_timer);
    CHECK(control(&adapter, DXGK_INTERRUPT_CRTC_VSYNC, TRUE) == STATUS_DEVICE_NOT_READY);
    osvgpu_wddm_vsync_timer((PEX_TIMER)&vsync, &adapter);
    CHECK(reports == 2 && dpc_requests == 2 && arms == 2);
    printf("WDDM synthetic vblank phase, rebind, accounting and timer detach passed\n");
}

static const ULONG expected_modes[][2] = {
    {800, 600}, {1024, 768}, {1280, 800}, {1920, 1080}
};
#define EXPECTED_MODES ARRAYSIZE(expected_modes)

static void check_signal(const D3DKMDT_VIDEO_SIGNAL_INFO *signal, unsigned mode)
{
    CHECK(signal->ActiveSize.cx == expected_modes[mode][0] &&
          signal->ActiveSize.cy == expected_modes[mode][1]);
    CHECK(signal->TotalSize.cx > signal->ActiveSize.cx &&
          signal->TotalSize.cy > signal->ActiveSize.cy);
    CHECK(signal->VSyncFreq.Numerator == 60 && signal->VSyncFreq.Denominator == 1);
    CHECK(signal->PixelRate ==
          (ULONGLONG)signal->TotalSize.cx * signal->TotalSize.cy * 60);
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
    const unsigned count = only < 0 ? EXPECTED_MODES : 1;

    source_adds = target_adds = source_assigns = target_assigns = 0;
    CHECK(cofunc(&adapter, &args) == STATUS_SUCCESS);
    CHECK(!vidpn_refs);
    CHECK(source_adds == (want_sources ? count : 0) && source_assigns == want_sources);
    CHECK(target_adds == (want_targets ? count : 0) && target_assigns == want_targets);
    for (unsigned i = 0; i < source_adds; ++i) {
        const unsigned mode = only < 0 ? i : (unsigned)only;
        const D3DKMDT_GRAPHICS_RENDERING_FORMAT *format =
            &offered_sources[i].Format.Graphics;
        CHECK(offered_sources[i].Type == D3DKMDT_RMT_GRAPHICS);
        CHECK(format->PrimSurfSize.cx == expected_modes[mode][0] &&
              format->PrimSurfSize.cy == expected_modes[mode][1]);
        CHECK(format->VisibleRegionSize.cx == format->PrimSurfSize.cx &&
              format->VisibleRegionSize.cy == format->PrimSurfSize.cy);
        CHECK(format->Stride == format->PrimSurfSize.cx * 4);
    }
    for (unsigned i = 0; i < target_adds; ++i) {
        const unsigned mode = only < 0 ? i : (unsigned)only;
        check_signal(&offered_targets[i].VideoSignalInfo, mode);
        /* A two-bit enum field: NOTPREFERRED reads back as negative. */
        CHECK((offered_targets[i].Preference & 3) ==
              (mode ? D3DKMDT_MP_NOTPREFERRED : D3DKMDT_MP_PREFERRED));
        CHECK(offered_targets[i].WireFormatAndPreference.Rgb ==
              D3DKMDT_BITS_PER_COMPONENT_08);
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
    for (unsigned i = 0; i < EXPECTED_MODES; ++i) {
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
    CHECK(!supported()); /* not offered */
    target_unpinned = TRUE;
    CHECK(!supported());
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

    /* Commit each offered mode, largest last, then go back to the first. The
     * frame period is the same for all, so only the raster tells them apart. */
    for (unsigned i = 0; i <= EXPECTED_MODES; ++i) {
        const unsigned mode = i % EXPECTED_MODES;
        D3DKMDT_VIDEO_SIGNAL_INFO *signal = &target_mode.VideoSignalInfo;
        const ULONG height = expected_modes[mode][1];
        const unsigned armed = arms;
        pin_sizes(expected_modes[mode][0], height, expected_modes[mode][0], height);
        RtlZeroMemory(signal, sizeof(*signal));
        osvgpu_wddm_fill_signal(signal, &osvgpu_wddm_display_modes[mode]);
        clock_ticks = 0;
        CHECK(commit(&adapter, &functional) == STATUS_SUCCESS);
        CHECK(!vidpn_refs);
        if (i == 0)
            CHECK(control(&adapter, DXGK_INTERRUPT_CRTC_VSYNC, TRUE) == STATUS_SUCCESS);
        CHECK(arms == armed + 1 && period == 166667);
        CHECK(adapter.display_active_lines == height &&
              adapter.display_total_lines == signal->TotalSize.cy);
        const ULONG total = signal->TotalSize.cy;
        CHECK(-due == (166667LL * height + total - 1) / total);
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

    if (!remove_without_stop) {
        /* Model the documented fallback after a failed POST release. */
        CHECK(stop(&adapter) == STATUS_SUCCESS);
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

void mainCRTStartup(void)
{
    check_admission_identity();
    check_primary_interleave();
    check_system_display_enable();
    check_vidpn_timing();
    check_display_modes();
    check_vsync();
    check_stop(FALSE, FALSE);
    check_stop(TRUE, FALSE);
    check_stop(FALSE, TRUE);
    printf("WDDM ordinary stop, POST fallback, RemoveDevice cleanup, and system-display enable rejection passed\n");
    ExitProcess(0);
}
