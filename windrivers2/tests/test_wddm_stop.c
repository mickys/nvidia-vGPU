// SPDX-License-Identifier: MIT
/* CPU-only fixture using WDK DDIs and mocked teardown services. */
#include <ntddk.h>
#include <dispmprt.h>
#include <stdio.h>
#include "osvgpu/draw.h"
#include "osvgpu/texture.h"
#include "osvgpu/wire.h"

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
static void query_time(PLARGE_INTEGER);

static void osvgpu_wddm_record_qword(PCWSTR name, ULONGLONG value)
{
    UNREFERENCED_PARAMETER(name);
    UNREFERENCED_PARAMETER(value);
}

#undef KeAcquireSpinLock
#undef KeReleaseSpinLock
#define KeAcquireSpinLock(lock, irql) (*(irql) = PASSIVE_LEVEL)
#define KeReleaseSpinLock(lock, irql) ((void)(irql))
#define ExDeleteTimer delete_timer
#define KeFlushQueuedDpcs flush_dpcs
#define KeDelayExecutionThread wait_workers
#define MmUnmapIoSpace unmap_bar
#define MmFreeContiguousMemory free_page
#define IoFreeWorkItem free_item
#define ExFreePoolWithTag free_context
#define KeQuerySystemTimePrecise query_time
#include "stop_callbacks.inc"

static osvgpu_wddm_adapter adapter;
static ULONG timers, flushes, waits, unmaps, pages, items, contexts;
static char vsync, completion, bar, send, recv, message, push, userd, gpfifo;
static char snapshot, timeout;

static BOOLEAN delete_timer(PEX_TIMER timer, BOOLEAN cancel, BOOLEAN wait,
                            PVOID parameters)
{
    CHECK(cancel && wait && parameters == NULL);
    CHECK(adapter.dxgk.DeviceHandle == &adapter && unmaps == 0 && flushes == 0);
    if (timers == 0) {
        CHECK(timer == (PEX_TIMER)&vsync && adapter.vsync_enabled == 0);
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

static void query_time(PLARGE_INTEGER time)
{
    time->QuadPart = 1;
}

static void check_stop(BOOLEAN post, BOOLEAN remove_without_stop)
{
    PDXGKDDI_STOP_DEVICE stop = osvgpu_wddm_stop_device;
    PDXGKDDI_REMOVE_DEVICE remove = osvgpu_wddm_remove_device;
    PDXGKDDI_STOP_DEVICE_AND_RELEASE_POST_DISPLAY_OWNERSHIP release_post =
        osvgpu_wddm_stop_and_release_post_display;
    DXGK_DISPLAY_INFORMATION info;

    RtlZeroMemory(&adapter, sizeof(adapter));
    timers = flushes = waits = unmaps = pages = items = contexts = 0;
    adapter.dxgk.DeviceHandle = &adapter;
    adapter.vsync_timer = (PEX_TIMER)&vsync;
    adapter.vsync_enabled = 1;
    adapter.graphics_completion_timer = (PEX_TIMER)&completion;
    adapter.graphics_submit_active = 1;
    adapter.preempt_pending = TRUE;
    adapter.graphics_queue_count = 1;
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
        CHECK(release_post(&adapter, 0, &info) == STATUS_NOT_SUPPORTED);
        CHECK(release_post(NULL, 0, &info) == STATUS_INVALID_PARAMETER);
        CHECK(release_post(&adapter, 1, &info) == STATUS_INVALID_PARAMETER);
        CHECK(release_post(&adapter, 0, NULL) == STATUS_INVALID_PARAMETER);
        for (SIZE_T byte = 0; byte < sizeof(info); ++byte)
            CHECK(((PUCHAR)&info)[byte] == 0xa5);
        CHECK(!timers && !flushes && !waits && !unmaps && !pages);
    }

    if (!remove_without_stop) {
        /* Model the documented fallback after a failed POST release. */
        CHECK(stop(&adapter) == STATUS_SUCCESS);
        CHECK(timers == 2 && flushes == 1 && waits == 2 && unmaps == 1);
        CHECK(!items && !contexts && !adapter.dxgk.DeviceHandle);
        CHECK(stop(&adapter) == STATUS_SUCCESS);
        CHECK(timers == 2 && flushes == 2 && waits == 2 && unmaps == 1);
    }
    CHECK(remove(&adapter) == STATUS_SUCCESS);
    CHECK(timers == 2 && waits == 2 && unmaps == 1);
    CHECK(flushes == (remove_without_stop ? 1u : 3u));
    CHECK(pages == (post ? 0u : 1u) && items == 2 && contexts == 1);
    CHECK(adapter.graphics_restart_blocked && !adapter.graphics_submit_active);
    CHECK(adapter.send_page == &send && adapter.recv_page == &recv);
    CHECK(adapter.message_page == (post ? &message : NULL));
    CHECK(adapter.graphics_push_page == &push && adapter.graphics_userd_page == &userd &&
          adapter.graphics_gpfifo_page == &gpfifo);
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

void mainCRTStartup(void)
{
    check_system_display_enable();
    check_stop(FALSE, FALSE);
    check_stop(TRUE, FALSE);
    check_stop(FALSE, TRUE);
    printf("WDDM ordinary stop, POST fallback, RemoveDevice cleanup, and system-display enable rejection passed\n");
    ExitProcess(0);
}
