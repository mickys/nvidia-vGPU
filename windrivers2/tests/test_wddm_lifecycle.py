#!/usr/bin/env python3
"""Exercise the miniport's teardown functions with offline kernel API stubs."""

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
typedef int KIRQL;
typedef void *PEX_TIMER;
typedef int32_t NTSTATUS;
typedef uint32_t ULONG, *PULONG;
typedef unsigned char *PUCHAR;
typedef uint64_t ULONGLONG;
typedef struct { int64_t QuadPart; } LARGE_INTEGER;
typedef LARGE_INTEGER PHYSICAL_ADDRESS;
#define STATUS_SUCCESS 0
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
typedef struct {
    int rings_published;
    int rpc_poisoned, guest_info_complete;
    void *bar0;
    ULONG bar0_length;
    PHYSICAL_ADDRESS bar0_physical;
    ULONG pci_bar0[2];
    void *send_page, *recv_page, *message_page;
    uint64_t send_pfn, recv_pfn;
    int graphics_submit_lock;
    PEX_TIMER graphics_completion_timer;
    int graphics_submit_active, graphics_restart_blocked, preempt_pending;
    unsigned graphics_queue_head, graphics_queue_count;
} osvgpu_wddm_adapter;

static unsigned freed, deleted;
static int locked;
static unsigned inherited_descriptor;
static unsigned bar_writes;
static osvgpu_wddm_adapter *bootstrap;
enum bootstrap_reply { NO_REPLY, WRONG_SEQUENCE, NO_RING_ACK, MATCHING_REPLY };
static enum bootstrap_reply reply;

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
        ULONG *message = bootstrap->message_page;
        ULONG *send = bootstrap->send_page;
        ULONG *recv = bootstrap->recv_page;
        message[4] = 0;
        message[6] = reply == WRONG_SEQUENCE ? 2 : 1;
        if (reply != NO_RING_ACK) {
            send[3] = send[2];
            recv[2] = OSVGPU_RING_ENTRY_BYTES;
        }
    }
    return STATUS_SUCCESS;
}
static void KeQuerySystemTimePrecise(LARGE_INTEGER *time)
{
    time->QuadPart = 1;
}
static void osvgpu_wddm_record_qword(const wchar_t *name, ULONGLONG value)
{
    if (wcscmp(name, L"RingInheritedDescriptorTrace") == 0)
        inherited_descriptor = (unsigned)value;
}
static void *osvgpu_wddm_alloc_page(void)
{
    assert(0 && "inherited descriptors must block ring allocation");
    return NULL;
}
static LARGE_INTEGER MmGetPhysicalAddress(void *page)
{
    assert(page);
    return (LARGE_INTEGER){3 * PAGE_SIZE};
}

static void MmFreeContiguousMemory(void *page)
{
    assert(page != NULL);
    ++freed;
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
static void InterlockedExchange(int *value, int replacement)
{
    assert(locked);
    *value = replacement;
}
static void ExDeleteTimer(PEX_TIMER timer, int cancel, int wait, void *reserved)
{
    assert(!locked && timer && cancel && wait && !reserved);
    ++deleted;
}
"""
    cases = r"""
static void check_bootstrap(enum bootstrap_reply scenario, NTSTATUS expected)
{
    static ULONG bar[(OSVGPU_BAR0_RPC + OSVGPU_RPC_DOORBELL) / sizeof(ULONG) + 1];
    ULONG send[PAGE_SIZE / sizeof(ULONG)], recv[PAGE_SIZE / sizeof(ULONG)];
    ULONG message[PAGE_SIZE / sizeof(ULONG)], late_message[PAGE_SIZE / sizeof(ULONG)];
    osvgpu_wddm_adapter adapter = {
        .bar0 = bar, .bar0_length = sizeof(bar),
        .send_page = send, .recv_page = recv, .message_page = message,
        .send_pfn = 1, .recv_pfn = 2,
    };
    unsigned writes;

    bootstrap = &adapter;
    reply = scenario;
    assert(osvgpu_wddm_rpc_guest_info(&adapter) == expected);
    assert(adapter.rings_published);
    if (expected == STATUS_SUCCESS) {
        assert(adapter.guest_info_complete && !adapter.rpc_poisoned);
        assert(recv[2] == recv[3]);
        return;
    }

    assert(!adapter.guest_info_complete && adapter.rpc_poisoned);
    assert(recv[3] == 0);
    /* The first request's matching reply and ring entry arrive before retry. */
    reply = MATCHING_REPLY;
    LARGE_INTEGER delay = { -1 };
    KeDelayExecutionThread(KernelMode, FALSE, &delay);
    memcpy(late_message, message, sizeof(message));
    writes = bar_writes;
    assert(osvgpu_wddm_rpc_guest_info(&adapter) == STATUS_IO_TIMEOUT);
    assert(memcmp(late_message, message, sizeof(message)) == 0);
    assert(bar_writes == writes && recv[3] == 0 && !adapter.guest_info_complete);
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

int main(void)
{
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
    adapter.graphics_completion_timer = &timer;
    adapter.graphics_submit_active = 1;
    adapter.graphics_queue_head = 3;
    adapter.graphics_queue_count = 2;
    adapter.preempt_pending = TRUE;
    osvgpu_wddm_stop_graphics_completion(&adapter);
    assert(deleted == 2 && !adapter.graphics_completion_timer &&
           !adapter.graphics_submit_active && adapter.graphics_restart_blocked &&
           !adapter.graphics_queue_head && !adapter.graphics_queue_count &&
           !adapter.preempt_pending);
    osvgpu_wddm_stop_graphics_completion(&adapter);
    assert(deleted == 2 && adapter.graphics_restart_blocked);

    check_one_stale_descriptor(OSVGPU_RPC_SEND_LO);
    check_one_stale_descriptor(OSVGPU_RPC_RECV_LO);
    check_bootstrap(NO_REPLY, STATUS_IO_TIMEOUT);
    check_bootstrap(WRONG_SEQUENCE, STATUS_DEVICE_PROTOCOL_ERROR);
    check_bootstrap(NO_RING_ACK, STATUS_IO_TIMEOUT);
    check_bootstrap(MATCHING_REPLY, STATUS_SUCCESS);
    return 0;
}
"""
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
            ring,
            function("static NTSTATUS osvgpu_wddm_ack_rpc_reply("),
            function("static NTSTATUS osvgpu_wddm_rpc_guest_info("),
            function("static VOID osvgpu_wddm_stop_graphics_completion("),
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
