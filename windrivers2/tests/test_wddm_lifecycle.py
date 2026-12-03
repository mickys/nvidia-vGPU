#!/usr/bin/env python3
"""Exercise miniport startup and teardown with offline kernel API stubs."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "src/kmd/wddm.c").read_text()


def function(signature):
    start = SOURCE.index(signature)
    return SOURCE[start:SOURCE.index("\n}", start) + 2]


def main():
    stubs = r"""
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <wchar.h>

#include "osvgpu/wire.h"

#define TRUE 1
#define FALSE 0
#define VOID void
#define NTAPI
typedef int KIRQL;
typedef void *PVOID;
typedef const wchar_t *PCWSTR;
typedef void *PEX_TIMER;
typedef int32_t NTSTATUS;
typedef uint32_t ULONG, *PULONG;
typedef unsigned char *PUCHAR;
typedef uint64_t ULONGLONG;
typedef int BOOLEAN;
/* PUBLICATION_TYPES */
typedef struct { int64_t QuadPart; } LARGE_INTEGER;
typedef struct {
    ULONG version, pending, fence, report_inflight, report_fence, reserved;
    ULONGLONG capture_time_100ns, publication_attempt;
    ULONG publication_state, publication_fence, queue_depth;
} osvgpu_wddm_stop_preempt_receipt;
typedef LARGE_INTEGER PHYSICAL_ADDRESS;
typedef struct { int unused; } DXGK_START_INFO, *PDXGK_START_INFO;
typedef struct {
    ULONG Type;
    union { struct { PHYSICAL_ADDRESS Start; ULONG Length; } Memory; } u;
} CM_PARTIAL_RESOURCE_DESCRIPTOR, *PCM_PARTIAL_RESOURCE_DESCRIPTOR;
typedef struct {
    struct {
        ULONG Count;
        CM_PARTIAL_RESOURCE_DESCRIPTOR PartialDescriptors[1];
    } PartialResourceList;
} CM_FULL_RESOURCE_DESCRIPTOR, *PCM_FULL_RESOURCE_DESCRIPTOR;
typedef struct { ULONG Count; CM_FULL_RESOURCE_DESCRIPTOR List[1]; } CM_RESOURCE_LIST, *PCM_RESOURCE_LIST;
typedef void *PDEVICE_OBJECT;
typedef struct {
    PCM_RESOURCE_LIST TranslatedResourceList;
    PDEVICE_OBJECT PhysicalDeviceObject;
} DXGK_DEVICE_INFO;
typedef struct {
    ULONG VendorID, DeviceID;
    union { struct { ULONG BaseAddresses[2]; } type0; } u;
} PCI_COMMON_HEADER;
typedef struct {
    PVOID DeviceHandle;
    NTSTATUS (*DxgkCbGetDeviceInformation)(PVOID, DXGK_DEVICE_INFO *);
    NTSTATUS (*DxgkCbReadDeviceSpace)(PVOID, ULONG, PVOID, ULONG, ULONG, PULONG);
} DXGKRNL_INTERFACE, *PDXGKRNL_INTERFACE;
#define DXGK_WHICHSPACE_CONFIG 1
#define CmResourceTypeMemory 1
#define MmNonCached 0
#define EX_TIMER_HIGH_RESOLUTION 1
#define STATUS_SUCCESS 0
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xc000000du)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xc00000bbu)
#define STATUS_DEVICE_DOES_NOT_EXIST ((NTSTATUS)0xc00000c0u)
#define OSVGPU_WDDM_TAG 1
#define OSVGPU_WDDM_SUBMIT_QUEUE_SIZE 128u
#define STATUS_ALERTED 0x101
#define STATUS_PENDING 0x103
#define STATUS_DEVICE_BUSY ((NTSTATUS)0x80000011u)
#define STATUS_DEVICE_NOT_READY ((NTSTATUS)0xc00000a3u)
#define STATUS_DEVICE_PROTOCOL_ERROR ((NTSTATUS)0xc0000186u)
#define STATUS_DATA_ERROR ((NTSTATUS)0xc000003eu)
#define STATUS_IO_TIMEOUT ((NTSTATUS)0xc00000b5u)
#define STATUS_DEVICE_CONFIGURATION_ERROR ((NTSTATUS)0xc0000182u)
#define STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xc000009au)
#define PAGE_SHIFT 12
#define PAGE_SIZE (1u << PAGE_SHIFT)
#define NT_SUCCESS(status) ((status) >= 0)
#define RTL_NUMBER_OF(array) (sizeof(array) / sizeof((array)[0]))
#define RtlZeroMemory(ptr, size) memset(ptr, 0, size)
#define UNREFERENCED_PARAMETER(value) ((void)(value))
#define KernelMode 0
typedef struct { ULONG untouched, TargetId, Width; } DXGK_DISPLAY_INFORMATION, *PDXGK_DISPLAY_INFORMATION;
typedef struct {
    int rings_published, message_published;
    int rpc_poisoned, guest_info_complete;
    void *bar0;
    ULONG bar0_length;
    PHYSICAL_ADDRESS bar0_physical;
    ULONG pci_bar0[2];
    void *send_page, *recv_page, *message_page;
    uint64_t send_pfn, recv_pfn;
    int graphics_submit_lock, graphics_accepting_submissions;
    osvgpu_wddm_publication graphics_publication, graphics_stop_publication;
    BOOLEAN graphics_stop_publication_valid;
    osvgpu_wddm_stop_preempt_receipt graphics_stop_preempt_receipt;
    ULONG graphics_stop_queue_count;
    unsigned graphics_stop_queue_fences[128];
    struct { unsigned fence_id; } graphics_queue[128];
    int64_t source_identity_start;
    ULONG source_identity_chars;
    PDEVICE_OBJECT physical_device;
    PEX_TIMER graphics_completion_timer;
    int graphics_submit_active, graphics_restart_blocked, preempt_pending;
    unsigned preempt_fence_id, preempt_report_fence_id;
    int preempt_report_inflight;
    struct { int enabled, stopped; } preempt_capture;
    int graphics_completion_state;
    uint64_t graphics_report_deadline;
    unsigned graphics_queue_head, graphics_queue_count;
    void *graphics_snapshot_work_item, *graphics_timeout_work_item;
    DXGKRNL_INTERFACE dxgk;
    PEX_TIMER vsync_timer;
    /* No POST framebuffer here; test_wddm_stop.c covers one. */
    struct { DXGK_DISPLAY_INFORMATION info, firmware; void *view, *surface; } post;
} osvgpu_wddm_adapter;
/* RPC_FAILURE_STEPS */
/* tests/test_wddm_rpc_failure.py runs the miniport's record of a failed guest
 * info (card #230). */
static void osvgpu_wddm_record_bootstrap_failure(
    const osvgpu_wddm_adapter *adapter, ULONG step)
{
    assert(adapter->rpc_poisoned && step >= OSVGPU_RPC_POISONED_BOOTSTRAP_SEND);
}
static unsigned post_starts, post_stops;
static void osvgpu_wddm_post_resume(osvgpu_wddm_adapter *adapter)
{
    assert(adapter);
}
static void osvgpu_wddm_post_start(osvgpu_wddm_adapter *adapter)
{
    /* Only after every step of StartDevice that can fail. */
    assert(adapter->graphics_accepting_submissions);
    ++post_starts;
}
static void osvgpu_wddm_post_stop(osvgpu_wddm_adapter *adapter)
{
    assert(adapter);
    ++post_stops;
}

static unsigned freed, deleted;
static unsigned unmapped, work_items_freed, contexts_freed;
static void *last_page_freed;
static int locked;
static unsigned inherited_descriptor;
static unsigned bar_writes;
static unsigned stop_exports, remove_exports;
static ULONG *host_message, *host_send, *host_recv;
enum bootstrap_reply { NO_REPLY, WRONG_SEQUENCE, NO_RING_ACK, MATCHING_REPLY };
static enum bootstrap_reply reply;
static int osvgpu_wddm_start_attempt_id;
static int64_t osvgpu_wddm_identity_start_sequence;
static ULONG startup_bar[OSVGPU_BAR0_BYTES / sizeof(ULONG)];
static ULONG *startup_pages[3];
static unsigned allocated, first_pfn, setup_stages;
static const ULONG osvgpu_start_copy_data[] = {1, 2, 3, 4};

static ULONG READ_REGISTER_ULONG(PULONG reg)
{
    return *reg;
}
static void WRITE_REGISTER_ULONG(PULONG reg, ULONG value)
{
    ++bar_writes;
    *reg = value;
}
static void KeMemoryBarrier(void) {}
static void osvgpu_wddm_record_rpc_trace(ULONG result, ULONG put, ULONG get,
                                        const ULONG *response)
{
    (void)result;
    (void)put;
    (void)get;
    (void)response;
}
static NTSTATUS KeDelayExecutionThread(int mode, int alertable,
                                      const LARGE_INTEGER *delay)
{
    assert(mode == KernelMode && !alertable && delay->QuadPart < 0);
    if (reply != NO_REPLY) {
        host_message[4] = 0;
        host_message[6] = reply == WRONG_SEQUENCE ? 2 : 1;
        if (reply != NO_RING_ACK) {
            host_send[3] = host_send[2];
            host_recv[2] = OSVGPU_RING_ENTRY_BYTES;
        }
    }
    return STATUS_SUCCESS;
}
static void KeQuerySystemTimePrecise(LARGE_INTEGER *time)
{
    time->QuadPart = 1;
}
static void osvgpu_wddm_record_binary(const wchar_t *name, const void *data, ULONG bytes)
{
    (void)name; (void)data; (void)bytes;
}
static void osvgpu_wddm_record_qword(const wchar_t *name, ULONGLONG value)
{
    if (wcscmp(name, L"RingInheritedDescriptorTrace") == 0)
        inherited_descriptor = (unsigned)value;
}
static NTSTATUS osvgpu_wddm_preempt_export(osvgpu_wddm_adapter *adapter, PCWSTR name)
{
    assert(!adapter->preempt_capture.enabled && adapter->preempt_capture.stopped);
    if (wcscmp(name, L"StopDevicePreemptTelemetryV1") == 0)
        ++stop_exports;
    else {
        assert(wcscmp(name, L"RemoveDevicePreemptTelemetryV1") == 0);
        ++remove_exports;
    }
    return STATUS_SUCCESS;
}
#define APIENTRY
#define IN_CONST_PVOID const void *
#define IN_ULONG ULONG
#define IN_DEVICE_POWER_STATE unsigned
#define IN_POWER_ACTION unsigned
#define PowerDeviceD0 1u
#define PowerDeviceD3 4u
#define PowerActionSleep 2u
#define PowerActionShutdownReset 5u
#define REG_BINARY 3u
typedef int BOOLEAN;
typedef ULONG D3DDDI_VIDEO_PRESENT_TARGET_ID;
#define osvgpu_wddm_post_usable(information) ((void)(information), 0)
static void osvgpu_wddm_post_stop_copy(osvgpu_wddm_adapter *adapter)
{
    (void)adapter;
    assert(!"no POST framebuffer to hand back");
}
static void osvgpu_wddm_post_restore(void *adapter)
{
    (void)adapter;
    assert(!"no POST framebuffer to hand back");
}
static void osvgpu_wddm_post_black(const void *post)
{
    (void)post;
    assert(!"no POST framebuffer to hand back");
}
/* Private backings are covered by test_wddm_stop. */
static void osvgpu_wddm_release_private_backings(osvgpu_wddm_adapter *adapter,
    BOOLEAN remove)
{
    (void)adapter;
    (void)remove;
}
static NTSTATUS osvgpu_wddm_stop_device(PVOID context);
static const wchar_t *restart_name;
static uint32_t restart_words[8];
static void osvgpu_wddm_record_value(PCWSTR name, ULONG type, PVOID data, ULONG size)
{
    assert(type == REG_BINARY && size == sizeof(restart_words));
    restart_name = name;
    memcpy(restart_words, data, size);
}
static void *osvgpu_wddm_alloc_page(void)
{
    assert(allocated < RTL_NUMBER_OF(startup_pages) && startup_pages[allocated]);
    return startup_pages[allocated++];
}
static LARGE_INTEGER MmGetPhysicalAddress(void *page)
{
    assert(page);
    for (unsigned index = 0; index < allocated; ++index) {
        if (page == startup_pages[index])
            return (LARGE_INTEGER){(index + first_pfn) * PAGE_SIZE};
    }
    return (LARGE_INTEGER){3 * PAGE_SIZE};
}

static void MmFreeContiguousMemory(void *page)
{
    assert(page != NULL);
    last_page_freed = page;
    ++freed;
}
static void MmUnmapIoSpace(void *bar, ULONG bytes)
{
    assert(bar && bytes);
    ++unmapped;
}
static PVOID MmMapIoSpace(PHYSICAL_ADDRESS start, ULONG bytes, int cache)
{
    assert(start.QuadPart && bytes == sizeof(startup_bar) && cache == MmNonCached);
    return startup_bar;
}
static void osvgpu_wddm_stop_vsync(osvgpu_wddm_adapter *adapter)
{
    adapter->vsync_timer = NULL;
}
static void KeFlushQueuedDpcs(void) {}
static void osvgpu_wddm_wait_graphics_snapshot_workers(osvgpu_wddm_adapter *adapter)
{
    assert(adapter);
}
static void IoFreeWorkItem(void *item)
{
    assert(item);
    ++work_items_freed;
}
static void ExFreePoolWithTag(void *context, unsigned tag)
{
    assert(context && tag == OSVGPU_WDDM_TAG);
    ++contexts_freed;
}
static void KeAcquireSpinLock(int *lock, KIRQL *irql)
{
    (void)lock;
    assert(!locked);
    locked = 1;
    *irql = 0;
}
static void KeReleaseSpinLock(int *lock, KIRQL irql)
{
    (void)lock;
    assert(locked && irql == 0);
    locked = 0;
}
#define InterlockedExchange64(field, value) (*(field) = (value))
#define InterlockedIncrement64(field) (++*(field))

static void InterlockedExchange(int *value, int replacement)
{
    *value = replacement;
}
static int InterlockedIncrement(int *value) { return ++*value; }
static int InterlockedCompareExchange(int *value, int replacement, int expected)
{
    int old = *value;
    if (old == expected)
        *value = replacement;
    return old;
}
#define OSVGPU_COMPLETION_POLLING 0

static void ExDeleteTimer(PEX_TIMER timer, int cancel, int wait, void *reserved)
{
    assert(!locked && timer && cancel && wait && !reserved);
    ++deleted;
}
static void osvgpu_wddm_record_start_phase(ULONG phase, NTSTATUS status)
{
    (void)phase;
    (void)status;
}
#define osvgpu_wddm_record_start_trace osvgpu_wddm_record_start_phase
static NTSTATUS osvgpu_wddm_setup_objects(osvgpu_wddm_adapter *adapter)
{
    assert(adapter->guest_info_complete && setup_stages++ == 0);
    return STATUS_SUCCESS;
}
static NTSTATUS osvgpu_wddm_setup_system_memory(osvgpu_wddm_adapter *adapter)
{
    assert(adapter->bar0 && setup_stages++ == 1);
    return STATUS_SUCCESS;
}
static NTSTATUS osvgpu_wddm_setup_ce_channel(osvgpu_wddm_adapter *adapter)
{
    assert(adapter->bar0 && setup_stages++ == 2);
    return STATUS_SUCCESS;
}
static NTSTATUS osvgpu_wddm_setup_nvenc_channel(osvgpu_wddm_adapter *adapter)
{
    (void)adapter;
    return STATUS_DEVICE_NOT_READY;
}

static NTSTATUS osvgpu_wddm_probe_nvenc_channel(osvgpu_wddm_adapter *adapter)
{
    (void)adapter;
    return STATUS_DEVICE_NOT_READY;
}

static NTSTATUS osvgpu_wddm_run_copy(osvgpu_wddm_adapter *adapter,
                                   const ULONG *expected, ULONG *actual, size_t bytes)
{
    assert(adapter->bar0 && setup_stages++ == 3);
    memcpy(actual, expected, bytes);
    return STATUS_SUCCESS;
}
static void osvgpu_wddm_vsync_timer(void) {}
static void osvgpu_wddm_graphics_completion_timer(void) {}
static int fail_completion_timer;
static PEX_TIMER ExAllocateTimer(void (*callback)(void), PVOID context, ULONG flags)
{
    osvgpu_wddm_adapter *adapter = context;
    assert(callback && adapter && flags == EX_TIMER_HIGH_RESOLUTION);
    assert(!adapter->graphics_accepting_submissions);
    if (callback == osvgpu_wddm_graphics_completion_timer && fail_completion_timer)
        return NULL;
    return context;
}
static NTSTATUS device_info(PVOID device, DXGK_DEVICE_INFO *info)
{
    static CM_RESOURCE_LIST resources = {
        .Count = 1,
        .List = {{.PartialResourceList = {
            .Count = 1,
            .PartialDescriptors = {{.Type = CmResourceTypeMemory,
                                    .u.Memory = {{1}, OSVGPU_BAR0_BYTES}}},
        }}},
    };
    assert(device);
    info->TranslatedResourceList = &resources;
    info->PhysicalDeviceObject = device;
    return STATUS_SUCCESS;
}
static NTSTATUS read_pci(PVOID device, ULONG space, PVOID data, ULONG offset,
                         ULONG bytes, PULONG bytes_read)
{
    PCI_COMMON_HEADER pci = {
        .VendorID = OSVGPU_PCI_VENDOR_NVIDIA, .DeviceID = OSVGPU_PCI_DEVICE_W11_04,
    };
    assert(device && space == DXGK_WHICHSPACE_CONFIG && !offset && bytes == sizeof(pci));
    memcpy(data, &pci, bytes);
    *bytes_read = bytes;
    return STATUS_SUCCESS;
}
"""
    cases = r"""
static void check_bootstrap(enum bootstrap_reply scenario, NTSTATUS expected)
{
    ULONG send[PAGE_SIZE / sizeof(ULONG)], recv[PAGE_SIZE / sizeof(ULONG)];
    ULONG message[PAGE_SIZE / sizeof(ULONG)], late_message[PAGE_SIZE / sizeof(ULONG)];
    osvgpu_wddm_adapter adapter = {
        .graphics_snapshot_work_item = send, .graphics_timeout_work_item = recv,
    };
    adapter.physical_device = &adapter;
    adapter.source_identity_chars = 8;
    adapter.source_identity_start = 99;
    adapter.graphics_publication.attempt = 77;
    DXGK_START_INFO start_info = {0};
    DXGKRNL_INTERFACE interface = {&adapter, device_info, read_pci};
    ULONG sources = 0, children = 0;
    unsigned writes, frees_before = freed, unmaps_before = unmapped;
    const unsigned post_starts_before = post_starts, post_stops_before = post_stops;
    unsigned contexts_before = contexts_freed, work_items_before = work_items_freed;

    memset(startup_bar, 0, sizeof(startup_bar));
    allocated = setup_stages = 0;
    first_pfn = 1;
    startup_pages[0] = send;
    startup_pages[1] = recv;
    startup_pages[2] = message;
    host_message = message;
    host_send = send;
    host_recv = recv;
    reply = scenario;
    assert(osvgpu_wddm_start_device(&adapter, &start_info,
                                     &interface, &sources, &children) == expected);
    assert(adapter.graphics_accepting_submissions == (expected == STATUS_SUCCESS));
    assert((adapter.source_identity_start != 0) == (expected == STATUS_SUCCESS));
    assert(adapter.graphics_publication.attempt == (expected == STATUS_SUCCESS ? 0 : 77));
    assert(allocated == 3);
    assert(adapter.rings_published && adapter.message_published);
    adapter.preempt_capture.enabled = 1;
    unsigned stop_before = stop_exports, remove_before = remove_exports;
    assert(post_starts == post_starts_before + (expected == STATUS_SUCCESS));
    assert(osvgpu_wddm_stop_device(&adapter) == STATUS_SUCCESS);
    assert(post_stops == post_stops_before + 1);
    assert(stop_exports == stop_before + 1 && !adapter.preempt_capture.enabled &&
           adapter.preempt_capture.stopped);
    assert(!adapter.bar0 && !adapter.dxgk.DeviceHandle && unmapped == unmaps_before + 1);
    assert(!adapter.graphics_accepting_submissions && !adapter.source_identity_start);
    assert(freed == frees_before && adapter.message_page == message);
    if (expected == STATUS_SUCCESS) {
        assert(adapter.guest_info_complete && !adapter.rpc_poisoned);
        assert(recv[2] == recv[3]);
        assert(setup_stages == 4 && sources == 1 && children == 1);
    } else if (fail_completion_timer) {
        assert(expected == STATUS_INSUFFICIENT_RESOURCES && adapter.guest_info_complete);
        assert(setup_stages == 4 && !adapter.vsync_timer && !adapter.graphics_completion_timer);
        assert(!sources && !children);
    } else {
        assert(!setup_stages && !sources && !children);
        assert(!adapter.guest_info_complete && adapter.rpc_poisoned);
        assert(recv[3] == 0);
        reply = MATCHING_REPLY;
        LARGE_INTEGER delay = { -1 };
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
        memcpy(late_message, message, sizeof(message));
        writes = bar_writes;
        assert(osvgpu_wddm_start_device(&adapter, &start_info,
                                         &interface, &sources, &children) == STATUS_IO_TIMEOUT);
        assert(memcmp(late_message, message, sizeof(message)) == 0);
        assert(allocated == 3 && bar_writes == writes && recv[3] == 0 &&
               !adapter.guest_info_complete);
    }

    adapter.preempt_capture.enabled = 1;
    assert(osvgpu_wddm_remove_device(&adapter) == STATUS_SUCCESS);
    assert(remove_exports == remove_before + 1 && !adapter.preempt_capture.enabled &&
           adapter.preempt_capture.stopped);
    assert(unmapped == unmaps_before + (expected == STATUS_SUCCESS || fail_completion_timer ? 1 : 2));
    assert(freed == frees_before);
    assert(contexts_freed == contexts_before + 1 &&
           work_items_freed == work_items_before + 2);
    /* The injected host write uses only the captured backing. */
    message[4] = OSVGPU_RPC_RESULT_PENDING;
    reply = MATCHING_REPLY;
    LARGE_INTEGER delay = { -1 };
    KeDelayExecutionThread(KernelMode, FALSE, &delay);
    assert(message[4] == 0);

    osvgpu_wddm_adapter fresh = {0};
    writes = bar_writes;
    for (unsigned attempt = 0; attempt < 64; ++attempt)
        assert(osvgpu_wddm_start_device(&fresh, &start_info, &interface,
                                         &sources, &children) ==
               STATUS_DEVICE_CONFIGURATION_ERROR);
    assert(!fresh.bar0 && !fresh.message_page && !fresh.send_page && !fresh.recv_page);
    assert(allocated == 3 && bar_writes == writes && freed == frees_before);

    if (expected != STATUS_SUCCESS && !fail_completion_timer) {
        /* Model a host clearing descriptors without retiring its captured PFNs. */
        ULONG second_send[PAGE_SIZE / sizeof(ULONG)], second_recv[PAGE_SIZE / sizeof(ULONG)];
        ULONG second_message[PAGE_SIZE / sizeof(ULONG)];
        memset(startup_bar, 0, sizeof(startup_bar));
        allocated = 0;
        first_pfn = 4;
        startup_pages[0] = second_send;
        startup_pages[1] = second_recv;
        startup_pages[2] = second_message;
        fresh.graphics_timeout_work_item = second_message;
        reply = NO_REPLY;
        assert(osvgpu_wddm_start_device(&fresh, &start_info, &interface,
                                         &sources, &children) == STATUS_IO_TIMEOUT);
        assert(allocated == 3 && fresh.message_page == second_message);
        assert(osvgpu_wddm_remove_device(&fresh) == STATUS_SUCCESS);
        assert(freed == frees_before);

        /* Reassignment at an OS boundary would turn the old write into a
         * write to the replacement owner. Keep that canary in the same backing. */
        message[4] = 0x12345678;
        reply = MATCHING_REPLY;
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
        assert(message[4] == 0 && second_message[4] == OSVGPU_RPC_RESULT_PENDING);
    }
}

static void check_failure_before_message_publication(void)
{
    static ULONG bar[(OSVGPU_BAR0_RPC + OSVGPU_RPC_DOORBELL) / sizeof(ULONG) + 1];
    ULONG send[PAGE_SIZE / sizeof(ULONG)] = {0}, recv[PAGE_SIZE / sizeof(ULONG)];
    ULONG message[PAGE_SIZE / sizeof(ULONG)];
    osvgpu_wddm_adapter adapter = {
        .bar0 = bar, .bar0_length = sizeof(bar), .rings_published = TRUE,
        .send_page = send, .recv_page = recv, .send_pfn = 1, .recv_pfn = 2,
    };
    unsigned writes = bar_writes, frees_before = freed;
    send[2] = OSVGPU_RING_ENTRY_BYTES;

    for (unsigned attempt = 1; attempt <= 64; ++attempt) {
        adapter.message_page = message;
        assert(osvgpu_wddm_rpc_guest_info(&adapter) == STATUS_DEVICE_BUSY);
        assert(!adapter.message_published && !adapter.rpc_poisoned);
        osvgpu_wddm_free_unpublished(&adapter);
        assert(freed == frees_before + attempt && last_page_freed == message);
        assert(!adapter.message_page && adapter.send_page == send &&
               adapter.recv_page == recv && bar_writes == writes);
    }
}

static void check_stopped_queued_fault(void)
{
    int send, recv, message, timer;
    /* The prior fence retired, but an accepted successor failed to start.
     * No packet is active and the accepted head still belongs to VidSch. */
    osvgpu_wddm_adapter adapter = {
        .rings_published = TRUE, .message_published = TRUE,
        .send_page = &send, .recv_page = &recv, .message_page = &message,
        .graphics_completion_timer = &timer,
        .graphics_queue_head = 3, .graphics_queue_count = 1,
    };
    DXGK_START_INFO start_info = {0};
    DXGKRNL_INTERFACE interface = {&adapter, device_info, read_pci};
    ULONG sources = 0, children = 0;
    unsigned writes = bar_writes, frees_before = freed;
    assert(!adapter.graphics_submit_active);
    assert(osvgpu_wddm_stop_device(&adapter) == STATUS_SUCCESS);
    assert(adapter.graphics_restart_blocked && !adapter.graphics_queue_count);
    assert(osvgpu_wddm_stop_device(&adapter) == STATUS_SUCCESS);
    assert(osvgpu_wddm_start_device(&adapter, &start_info, &interface,
        &sources, &children) == STATUS_DEVICE_CONFIGURATION_ERROR);
    assert(!sources && !children && !adapter.bar0 && bar_writes == writes);
    assert(freed == frees_before && adapter.send_page == &send &&
           adapter.recv_page == &recv && adapter.message_page == &message);
}

static void check_one_stale_descriptor(unsigned offset)
{
    static ULONG bar[(OSVGPU_BAR0_RPC + OSVGPU_RPC_RECV_HI) / sizeof(ULONG) + 1];
    osvgpu_wddm_adapter fresh = { .bar0 = bar };
    ULONG *descriptor = &bar[(OSVGPU_BAR0_RPC + offset) / sizeof(ULONG)];
    const ULONG stale = 0x7ffce000u;

    *descriptor = stale | OSVGPU_DESC_VALID;
    inherited_descriptor = 2;
    assert(osvgpu_wddm_prepare_rings(&fresh) == STATUS_DEVICE_CONFIGURATION_ERROR);
    assert(inherited_descriptor == 1 && !fresh.rings_published &&
           !fresh.send_page && !fresh.recv_page && !fresh.message_page);
    assert(*descriptor == (stale | OSVGPU_DESC_VALID));
    *descriptor = 0;
}

static void expect_restart_callback(PCWSTR name, NTSTATUS status,
                                    ULONG uid, ULONG state, ULONG action)
{
    assert(wcscmp(restart_name, name) == 0);
    assert(restart_words[0] == 1 && restart_words[1] == 0);
    assert(restart_words[2] == 1 && restart_words[3] == (ULONG)status);
    assert(restart_words[4] == uid && restart_words[5] == state);
    assert(restart_words[6] == action && restart_words[7] == 0);
}
static void test_restart_observation(void)
{
    int context = 0;
    DXGK_DISPLAY_INFORMATION display = {0xabcdef, 0, 0};
    assert(osvgpu_wddm_set_power_state(&context, (ULONG)-1, PowerDeviceD3,
                                      PowerActionShutdownReset) == STATUS_SUCCESS);
    expect_restart_callback(L"AdapterShutdownResetTrace", STATUS_SUCCESS,
                            (ULONG)-1, PowerDeviceD3, PowerActionShutdownReset);
    assert(osvgpu_wddm_set_power_state(&context, (ULONG)-1, PowerDeviceD0,
                                      PowerActionShutdownReset) == STATUS_SUCCESS);
    expect_restart_callback(L"AdapterPowerD0Trace", STATUS_SUCCESS,
                            (ULONG)-1, PowerDeviceD0, PowerActionShutdownReset);
    assert(osvgpu_wddm_set_power_state(&context, 7, PowerDeviceD3,
                                      PowerActionShutdownReset) == STATUS_SUCCESS);
    expect_restart_callback(L"ChildShutdownResetTrace", STATUS_SUCCESS,
                            7, PowerDeviceD3, PowerActionShutdownReset);
    assert(osvgpu_wddm_set_power_state(NULL, 7, PowerDeviceD3, PowerActionSleep) ==
           STATUS_SUCCESS);
    expect_restart_callback(L"ChildPowerTransitionTrace", STATUS_SUCCESS,
                            7, PowerDeviceD3, PowerActionSleep);
    assert(osvgpu_wddm_stop_and_release_post_display(&context, 0, &display) ==
           STATUS_NOT_SUPPORTED);
    expect_restart_callback(L"StopReleasePostDisplayTrace", STATUS_NOT_SUPPORTED, 0, 0, 0);
    assert(osvgpu_wddm_stop_and_release_post_display(&context, 1, &display) ==
           STATUS_INVALID_PARAMETER);
    expect_restart_callback(L"StopReleasePostDisplayTrace", STATUS_INVALID_PARAMETER, 1, 0, 0);
    assert(osvgpu_wddm_stop_and_release_post_display(NULL, 0, &display) ==
           STATUS_INVALID_PARAMETER);
    assert(osvgpu_wddm_stop_and_release_post_display(&context, 0, NULL) ==
           STATUS_INVALID_PARAMETER);
    assert(display.untouched == 0xabcdef);
}

int main(void)
{
    test_restart_observation();
    int send, recv, message, timer;
    osvgpu_wddm_adapter adapter = {
        .send_page = &send, .message_page = &message, .send_pfn = 1
    };

    osvgpu_wddm_free_unpublished(&adapter);
    assert(freed == 2 && !adapter.send_page && !adapter.recv_page &&
           !adapter.message_page && !adapter.send_pfn && !adapter.recv_pfn);
    osvgpu_wddm_free_unpublished(&adapter);
    assert(freed == 2);

    adapter.rings_published = TRUE;
    adapter.message_published = TRUE;
    adapter.send_page = &send;
    adapter.recv_page = &recv;
    adapter.message_page = &message;
    adapter.send_pfn = 1;
    adapter.recv_pfn = 2;
    osvgpu_wddm_free_unpublished(&adapter);
    assert(freed == 2 && adapter.send_page == &send &&
           adapter.recv_page == &recv && adapter.message_page == &message &&
           adapter.send_pfn == 1 && adapter.recv_pfn == 2);

    adapter.graphics_completion_timer = &timer;
    osvgpu_wddm_stop_graphics_completion(&adapter);
    assert(deleted == 1 && !adapter.graphics_restart_blocked);
    /* A new StartDevice epoch opens a fresh Stop snapshot. */
    adapter.graphics_stop_publication_valid = FALSE;
    adapter.graphics_completion_timer = &timer;
    adapter.graphics_submit_active = 1;
    adapter.graphics_queue_head = 3;
    adapter.graphics_queue_count = 2;
    adapter.graphics_queue[3].fence_id = 41;
    adapter.graphics_queue[4].fence_id = 42;
    adapter.preempt_pending = TRUE;
    adapter.preempt_fence_id = 91;
    adapter.preempt_report_inflight = 1;
    adapter.preempt_report_fence_id = 90;
    osvgpu_wddm_stop_graphics_completion(&adapter);
    assert(deleted == 2 && !adapter.graphics_completion_timer &&
           !adapter.graphics_submit_active && adapter.graphics_restart_blocked &&
           !adapter.graphics_queue_head && !adapter.graphics_queue_count &&
           !adapter.preempt_pending && adapter.graphics_stop_queue_count == 2 &&
           adapter.graphics_stop_queue_fences[0] == 41 &&
           adapter.graphics_stop_queue_fences[1] == 42);
    assert(adapter.graphics_stop_preempt_receipt.version == 1 &&
           adapter.graphics_stop_preempt_receipt.pending == 1 &&
           adapter.graphics_stop_preempt_receipt.fence == 91 &&
           adapter.graphics_stop_preempt_receipt.report_inflight == 1 &&
           adapter.graphics_stop_preempt_receipt.report_fence == 90 &&
           adapter.graphics_stop_preempt_receipt.capture_time_100ns == 1 &&
           adapter.graphics_stop_preempt_receipt.queue_depth == 2);
    osvgpu_wddm_stop_graphics_completion(&adapter);
    assert(deleted == 2 && adapter.graphics_restart_blocked &&
           adapter.graphics_stop_queue_count == 2 &&
           adapter.graphics_stop_queue_fences[0] == 41 &&
           adapter.graphics_stop_queue_fences[1] == 42 &&
           adapter.graphics_stop_preempt_receipt.fence == 91 &&
           adapter.graphics_stop_preempt_receipt.report_fence == 90);

    check_stopped_queued_fault();
    check_one_stale_descriptor(OSVGPU_RPC_SEND_LO);
    check_one_stale_descriptor(OSVGPU_RPC_RECV_LO);
    check_bootstrap(NO_REPLY, STATUS_IO_TIMEOUT);
    check_bootstrap(WRONG_SEQUENCE, STATUS_DEVICE_PROTOCOL_ERROR);
    check_bootstrap(NO_RING_ACK, STATUS_IO_TIMEOUT);
    check_bootstrap(MATCHING_REPLY, STATUS_SUCCESS);
    fail_completion_timer = 1;
    check_bootstrap(MATCHING_REPLY, STATUS_INSUFFICIENT_RESOURCES);
    fail_completion_timer = 0;
    check_failure_before_message_publication();
    return 0;
}
"""
    begin = SOURCE.index("typedef enum osvgpu_wddm_publication_state {")
    end = SOURCE.index("#define OSVGPU_APERTURE_PAGE_COUNT", begin)
    stubs = stubs.replace("/* PUBLICATION_TYPES */", SOURCE[begin:end])
    begin = SOURCE.index("enum {\n    OSVGPU_RPC_FAILED_DESCRIPTOR")
    stubs = stubs.replace("/* RPC_FAILURE_STEPS */",
                          SOURCE[begin:SOURCE.index("\n};", begin) + 3])
    start = function("static NTSTATUS NTAPI osvgpu_wddm_start_device(")
    assert start.index("if (adapter->graphics_restart_blocked)") < start.index(
        "osvgpu_wddm_unmap_bar(adapter)"
    )
    assert "osvgpu_wddm_free_unpublished(adapter);" in start.split(
        "status = osvgpu_wddm_rpc_guest_info(adapter);", 1
    )[1].split("status = osvgpu_wddm_setup_objects(adapter);", 1)[0]
    ring = function("static NTSTATUS osvgpu_wddm_prepare_rings(")
    assert ring.index("if (((send_lo | recv_lo) & OSVGPU_DESC_VALID) != 0)") < (
        ring.index("osvgpu_wddm_alloc_page()")
    )

    with tempfile.TemporaryDirectory() as directory:
        source = Path(directory) / "lifecycle.c"
        binary = source.with_suffix("")
        source.write_text("\n".join((
            stubs,
            function("static void osvgpu_wddm_free_unpublished("),
            function("static void osvgpu_wddm_unmap_bar("),
            ring,
            function("static NTSTATUS osvgpu_wddm_ack_rpc_reply("),
            function("static NTSTATUS osvgpu_wddm_rpc_guest_info("),
            function("static VOID osvgpu_wddm_stop_graphics_completion("),
            function("static void osvgpu_wddm_record_teardown_status("),
            function("static void osvgpu_wddm_record_restart_callback("),
            function("static NTSTATUS APIENTRY osvgpu_wddm_stop_and_release_post_display("),
            function("static NTSTATUS APIENTRY osvgpu_wddm_set_power_state("),
            function("static NTSTATUS NTAPI osvgpu_wddm_stop_device("),
            function("static NTSTATUS NTAPI osvgpu_wddm_remove_device("),
            function("static void osvgpu_wddm_open_source_identity("),
            function("static void osvgpu_wddm_open_graphics_admission("),
            start,
            cases,
        )))
        compiler = shlex.split(os.environ.get("CC", "cc"))
        subprocess.run(
            [*compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
             "-I", ROOT / "include",
             "-o", binary, source, ROOT / "src/wire.c"], check=True
        )
        subprocess.run([binary], check=True)

    print("WDDM offline lifecycle tests passed")


if __name__ == "__main__":
    main()
