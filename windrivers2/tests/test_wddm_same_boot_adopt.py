#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Card #393 arm C: a driver restart in the same boot adopts the old RPC rings
and re-creates the RM session the host still holds.

Extracts the miniport's own ring setup, record, adopt, guest-info, session
and object-setup code and runs it with OSVGPU_INTERNAL_SAME_BOOT_ADOPT=1
against a mocked BAR0, a mocked volatile registry, mocked kernel mappings and
a mock host that behaves as the 535 plugin did natively: it keeps the first
ring pages it was given, ignores the rings after function 47, answers guest
info 0x40 while the session lives, refuses a duplicate ALLOC_ROOT with
0xff100004 and drops a freed client with everything below it.

Checked: disable frees the root client and records; enable adopts without a
descriptor write, accepts 0x40, allocates the root again and reaches a working
start, three cycles in a row; a refused or ignored free at stop is repaired at
start (each parent form, one retry); a refused free everywhere and a lost reply
fail in a traced, bounded way; the old refusal rules for records, mappings,
positions, warm reboots and context still hold. Also checked: record version
and transport layout, the message descriptor and last FREE reply, admission
during StopDevice, and retirement of adapter pages over 50 cycles."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SRC = (ROOT / "src/kmd/wddm.c").read_text()


def function(signature):
    start = SRC.index(signature)
    return SRC[start:SRC.index("\n}", start) + 2]


TYPES = SRC[SRC.index("typedef struct {\n    ULONGLONG send, recv;"):
            SRC.index("static KMUTEX osvgpu_wddm_unload_mutex;")]
_STEPS = SRC.index("enum {\n    OSVGPU_RPC_FAILED_DESCRIPTOR")
TYPES += SRC[_STEPS:SRC.index("\n};", _STEPS) + 4]

STUBS = r"""
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "osvgpu/wire.h"
#include "osvgpu/rpc_poll.h"
#define TRUE 1
#define FALSE 0
#define VOID void
#define PASSIVE_LEVEL 0
#define APC_LEVEL 1
typedef int32_t NTSTATUS;
typedef int32_t LONG;
typedef int64_t LONGLONG;
typedef uint32_t ULONG, *PULONG;
typedef uint64_t ULONGLONG;
typedef unsigned char UCHAR, *PUCHAR;
typedef unsigned char BOOLEAN;
typedef void *PVOID, *HANDLE, **PHANDLE;
typedef uintptr_t ULONG_PTR;
typedef const wchar_t *PCWSTR;
typedef struct { int64_t QuadPart; } LARGE_INTEGER, PHYSICAL_ADDRESS;
typedef struct { unsigned short Length, MaximumLength; const wchar_t *Buffer; } UNICODE_STRING;
typedef struct { ULONG TitleIndex, Type, DataLength; UCHAR Data[1]; }
    KEY_VALUE_PARTIAL_INFORMATION, *PKEY_VALUE_PARTIAL_INFORMATION;
#define KeyValuePartialInformation 2
#define REG_BINARY 3u
#define REG_QWORD 11u
#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
#define STATUS_SUCCESS 0
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xc000000du)
#define STATUS_PENDING 0x103
#define STATUS_ALERTED ((NTSTATUS)0x101)
#define STATUS_DEVICE_BUSY ((NTSTATUS)0x80000011u)
#define STATUS_DEVICE_NOT_READY ((NTSTATUS)0xc00000a3u)
#define STATUS_DATA_ERROR ((NTSTATUS)0xc000003eu)
#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xc0000001u)
#define STATUS_IO_TIMEOUT ((NTSTATUS)0xc00000b5u)
#define STATUS_DEVICE_PROTOCOL_ERROR ((NTSTATUS)0xc0000186u)
#define STATUS_DEVICE_CONFIGURATION_ERROR ((NTSTATUS)0xc0000182u)
#define STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xc000009au)
#define STATUS_OBJECT_NAME_NOT_FOUND ((NTSTATUS)0xc0000034u)
#define STATUS_BUFFER_OVERFLOW ((NTSTATUS)0x80000005u)
#define STATUS_ACCESS_DENIED ((NTSTATUS)0xc0000022u)
#define PAGE_SHIFT 12
#define PAGE_SIZE 4096u
#define RtlCopyMemory memcpy
static size_t RtlCompareMemory(const void *x, const void *y, size_t n)
{
    size_t i = 0;
    while (i < n && ((const UCHAR *)x)[i] == ((const UCHAR *)y)[i]) ++i;
    return i;
}
#define RtlZeroMemory(d, n) memset(d, 0, n)
#define RTL_NUMBER_OF(a) (sizeof(a) / sizeof((a)[0]))
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define Executive 0
#define KernelMode 0
#define KeMemoryBarrier() __sync_synchronize()
typedef struct { int held; } FAST_MUTEX, KMUTEX;
""" + TYPES + r"""
typedef struct { ULONG waited_us; } osvgpu_wddm_rpc_failure;
typedef struct { PVOID userd_page, gpfifo_page, push_page; } test_channel;
typedef struct osvgpu_wddm_adapter {
    PVOID bar0; ULONG bar0_length; PHYSICAL_ADDRESS bar0_physical; ULONG pci_bar0[2];
    ULONG source_identity_chars; wchar_t source_identity_instance[200];
    PVOID send_page, recv_page, message_page;
    uint64_t send_pfn, recv_pfn;
    BOOLEAN rings_published, rings_adopted, message_published, guest_info_complete;
    BOOLEAN rpc_poisoned, graphics_restart_blocked, rpc_closing, adopt_client_freed;
    BOOLEAN rpc_failure_waiting;
    osvgpu_wddm_rpc_failure rpc_failure;
    ULONG rpc_latency_buckets[OSVGPU_RPC_LATENCY_BUCKETS], rpc_latency_max_us;
    PVOID system_memory_page, destination_page, graphics_target_page;
    PVOID ce_userd_page, ce_gpfifo_page, ce_push_page;
    PVOID graphics_userd_page, graphics_gpfifo_page, graphics_push_page;
    PVOID nvenc_userd_page, nvenc_gpfifo_page, nvenc_push_page;
    test_channel shared_compute;
    FAST_MUTEX escape_mutex, rpc_mutex;
    volatile LONG rpc_sequence;
    ULONG adopt_session_state, object_stage;
} osvgpu_wddm_adapter;

/* IRQL: a held fast mutex raises to APC_LEVEL. */
static int fast_held, raised;
static int KeGetCurrentIrql(void) { return raised || fast_held ? APC_LEVEL : PASSIVE_LEVEL; }
static KMUTEX osvgpu_wddm_unload_mutex;
static void KeWaitForSingleObject(KMUTEX *m, int a, int b, int c, void *d)
{ (void)a; (void)b; (void)c; (void)d; assert(!m->held && !fast_held); m->held = 1; }
static void KeReleaseMutex(KMUTEX *m, int w) { (void)w; assert(m->held); m->held = 0; }
static void ExAcquireFastMutex(FAST_MUTEX *m) { assert(!m->held); m->held = 1; ++fast_held; }
static void (*after_unlock)(FAST_MUTEX *);
static void ExReleaseFastMutex(FAST_MUTEX *m)
{
    assert(m->held); m->held = 0; --fast_held;
    if (after_unlock) after_unlock(m);
}
static void osvgpu_wddm_escape_unlock(osvgpu_wddm_adapter *a) { ExReleaseFastMutex(&a->escape_mutex); }
static void RtlInitUnicodeString(UNICODE_STRING *u, const wchar_t *s)
{ u->Buffer = s; u->Length = (unsigned short)(wcslen(s) * 2); u->MaximumLength = u->Length + 2; }
static void KeQuerySystemTimePrecise(LARGE_INTEGER *t) { t->QuadPart = 1; }
static LONGLONG clock_ticks;
static LARGE_INTEGER KeQueryPerformanceCounter(LARGE_INTEGER *frequency)
{
    if (frequency) frequency->QuadPart = 1000000;
    return (LARGE_INTEGER){++clock_ticks};
}
static void KeStallExecutionProcessor(uint32_t us) { clock_ticks += us; }
static NTSTATUS KeDelayExecutionThread(int mode, int alertable, LARGE_INTEGER *delay)
{ (void)mode; (void)alertable; clock_ticks -= delay->QuadPart / 10; return STATUS_SUCCESS; }
static void osvgpu_wddm_fill_rpc_failure(const osvgpu_wddm_adapter *a,
    osvgpu_wddm_rpc_failure *f, ULONG step, ULONG function, ULONG length, ULONG sequence)
{ (void)a; (void)f; (void)step; (void)function; (void)length; (void)sequence; }
static void osvgpu_wddm_write_rpc_failure(osvgpu_wddm_adapter *a) { (void)a; }

/* Traces: the last value of each name. */
static struct { wchar_t name[64]; ULONGLONG value; } traces[128];
static unsigned trace_count;
static void osvgpu_wddm_record_qword(PCWSTR name, ULONGLONG value)
{
    unsigned i;
    for (i = 0; i < trace_count && wcscmp(traces[i].name, name) != 0; ++i) {}
    if (i == trace_count) { assert(trace_count < 128); wcscpy(traces[trace_count++].name, name); }
    traces[i].value = value;
}
static ULONGLONG trace(PCWSTR name)
{
    for (unsigned i = 0; i < trace_count; ++i)
        if (wcscmp(traces[i].name, name) == 0) return traces[i].value;
    return ~0ull;
}
static void osvgpu_wddm_record_rpc_trace(ULONG result, ULONG put, ULONG get, const ULONG *r)
{ (void)result; (void)put; (void)get; (void)r; }
static ULONG bootstrap_failure_step;
static void osvgpu_wddm_record_bootstrap_failure(osvgpu_wddm_adapter *a, ULONG step)
{ (void)a; bootstrap_failure_step = step; }
static ULONG osvgpu_wddm_next_rpc_sequence(osvgpu_wddm_adapter *a) { return 0x1000u + (ULONG)++a->rpc_sequence; }

/* Guest RAM: page i has PFN pfn_base + i + pfn_shift[i] while mapped. */
#define POOL 32
static unsigned char pages[POOL][PAGE_SIZE] __attribute__((aligned(4096)));
static int allocated[POOL], mapped[POOL], freed[POOL], pfn_shift[POOL];
static const uint64_t pfn_base = 0x27ffc0;
#define MM_SYSTEM_RANGE_START ((PVOID)pages)
static int page_index(const void *p)
{
    const unsigned char *b = p;
    if (b < pages[0] || b >= pages[POOL - 1] + PAGE_SIZE) return -1;
    return (int)((b - pages[0]) / PAGE_SIZE);
}
static void *osvgpu_wddm_alloc_page(void)
{
    for (int i = 0; i < POOL; ++i)
        if (!allocated[i]) { allocated[i] = mapped[i] = 1; memset(pages[i], 0x5a, PAGE_SIZE); return pages[i]; }
    return NULL;
}
static int host_refs[POOL];
static void MmFreeContiguousMemory(void *p)
{
    int i = page_index(p);
    assert(i >= 0 && allocated[i] && !host_refs[i]);
    allocated[i] = mapped[i] = 0;
    freed[i] = 1;
}
static BOOLEAN MmIsAddressValid(PVOID p)
{ assert((unsigned char *)p >= pages[0]); int i = page_index(p); return i >= 0 && mapped[i]; }
static PHYSICAL_ADDRESS MmGetPhysicalAddress(void *p)
{
    int i = page_index(p);
    PHYSICAL_ADDRESS pa = {0};
    if (i >= 0 && mapped[i])
        pa.QuadPart = (int64_t)(((pfn_base + (uint64_t)i + (uint64_t)pfn_shift[i]) << PAGE_SHIFT) +
                                (uint64_t)((unsigned char *)p - pages[i]));
    return pa;
}
static void *page_of_pfn(uint64_t pfn)
{
    for (int i = 0; i < POOL; ++i)
        if (mapped[i] && pfn_base + (uint64_t)i + (uint64_t)pfn_shift[i] == pfn) return pages[i];
    return NULL;
}
static uint64_t pfn_of(const void *p) { return (uint64_t)MmGetPhysicalAddress((void *)p).QuadPart >> PAGE_SHIFT; }
static ULONG *pos(void *page, int offset) { return (ULONG *)((unsigned char *)page + offset); }

/* BAR0 and the host. The host keeps the first valid ring pair it is given
 * (the plugin's "Ring is already valid" behaviour) and serves the send ring
 * from that page: the message descriptor at offset 0, put at +8, get at +12.
 * It also keeps the RM session the way the 535 plugin did natively (G03,
 * 2026-12-03): after an accepted function 47 the rings are invalid and every
 * kick is ignored; without it, guest info is answered 0x40 once the VGX
 * version is set, a second ALLOC_ROOT of a live client is a duplicate
 * (0xff100004), and freeing the client drops it and every object below it, so
 * the root can be allocated again. */
static ULONG bar[OSVGPU_BAR0_BYTES / 4];
static unsigned descriptor_writes, doorbells, host_messages;
static uint64_t host_send_pfn, host_recv_pfn;
static int host_alive = 1, host_vgx_set;
static ULONG host_last_function;
#define HOST_DUPLICATE 0xff100004u
#define HOST_VGX_ALREADY 0x40u
#define HOST_BAD_CLIENT 0x19u       /* stand-in for RM's refusal codes */
#define HOST_BAD_PARENT 0x1fu
static struct { ULONG handle, parent; int live; } objects[32];
static unsigned host_free_forms = 1;  /* bit 0: parent 0 accepted; bit 1: parent = client */
static int host_free_ignored, host_drop_next, host_frees, host_allocs;
static int rpc_changes_descriptors, rpc_leaves_reply;
static int live(ULONG handle)
{
    for (unsigned i = 0; i < 32; ++i) if (objects[i].live && objects[i].handle == handle) return 1;
    return 0;
}
static unsigned live_count(void)
{
    unsigned n = 0;
    for (unsigned i = 0; i < 32; ++i) n += objects[i].live != 0;
    return n;
}
static ULONG host_add(ULONG handle, ULONG parent)
{
    if (live(handle)) return HOST_DUPLICATE;
    if (parent != 0 && !live(parent)) return HOST_BAD_PARENT;
    for (unsigned i = 0; i < 32; ++i)
        if (!objects[i].live) { objects[i].handle = handle; objects[i].parent = parent; objects[i].live = 1; ++host_allocs; return 0; }
    assert(0);
    return 0;
}
static void host_drop(ULONG handle)
{
    for (unsigned i = 0; i < 32; ++i)
        if (objects[i].live && objects[i].parent == handle) host_drop(objects[i].handle);
    for (unsigned i = 0; i < 32; ++i)
        if (objects[i].live && objects[i].handle == handle) objects[i].live = 0;
}
static ULONG host_handle(uint32_t *m)
{
    const uint32_t *payload = m + OSVGPU_RPC_HEADER_BYTES / 4;
    host_last_function = m[3];
    switch (m[3]) {
    case OSVGPU_FN_NOP: return 0;
    case OSVGPU_FN_SET_GUEST_SYSTEM_INFO:
        if (host_vgx_set) return HOST_VGX_ALREADY;
        host_vgx_set = 1;
        return 0;
    case OSVGPU_FN_ALLOC_ROOT: return host_add(payload[0], 0);
    case OSVGPU_FN_ALLOC_SHARE_DEVICE:
        return live(payload[0]) ? host_add(payload[1], payload[0]) : HOST_BAD_CLIENT;
    case OSVGPU_FN_ALLOC_SUBDEVICE:
        return live(payload[2]) ? host_add(payload[4], payload[3]) : HOST_BAD_CLIENT;
    case OSVGPU_FN_GET_STATIC_INFO: return live(0xc1d20001u) ? 0 : HOST_BAD_CLIENT;
    case OSVGPU_FN_ALLOC_MEMORY: {
        const uint64_t pfn = (uint64_t)payload[0x38 / 4] |
            ((uint64_t)payload[0x3c / 4] << 32);
        const int i = page_index(page_of_pfn(pfn));
        assert(payload[0x28 / 4] == 1 && i >= 0);
        const ULONG result = host_add(payload[2], payload[1]);
        if (result == 0) host_refs[i] = 1;
        return result;
    }
    case OSVGPU_FN_FREE:
        ++host_frees;
        assert(payload[0] == payload[2]);                 /* only client frees here */
        if (!(host_free_forms & (payload[1] == 0 ? 1u : payload[1] == payload[0] ? 2u : 0u)))
            return HOST_BAD_PARENT;
        if (!live(payload[0])) return HOST_BAD_CLIENT;
        if (host_free_ignored) { host_free_ignored = 0; return 0; }
        host_drop(payload[0]);
        memset(host_refs, 0, sizeof(host_refs));
        return 0;
    case OSVGPU_FN_UNLOADING_GUEST_DRIVER:
        host_alive = 0; host_vgx_set = 0;                 /* "RPC RINGs are not valid" after */
        return 0;
    default: assert(0); return 0;
    }
}
static ULONG reg(ULONG offset) { return bar[(OSVGPU_BAR0_RPC + offset) / 4]; }
static void host_doorbell(void)
{
    void *send = page_of_pfn(host_send_pfn), *recv = page_of_pfn(host_recv_pfn);
    uint64_t message_pfn;
    int in_page;
    ++doorbells;
    if (!host_alive || send == NULL || recv == NULL) return;
    while (*pos(send, 12) != *pos(send, 8)) {
        assert(osvgpu_ring_desc_decode(*pos(send, 4), *pos(send, 0), &message_pfn, &in_page) == OSVGPU_OK);
        assert(!in_page);
        uint32_t *message = page_of_pfn(message_pfn);
        assert(message != NULL);
        if (host_drop_next && message[3] != OSVGPU_FN_SET_GUEST_SYSTEM_INFO) {
            host_drop_next = 0;
            /* Result dword appeared without a consumed send or posted reply. */
            message[4] = HOST_BAD_PARENT;
            return;
        }
        if (rpc_changes_descriptors && message[3] == OSVGPU_FN_FREE)
            bar[(OSVGPU_BAR0_RPC + OSVGPU_RPC_SEND_LO) / 4] = 0;
        message[4] = host_handle(message);                /* RM result */
        *pos(send, 12) = osvgpu_ring_advance_put(*pos(send, 12));
        *pos(recv, 8) = osvgpu_ring_advance_put(*pos(recv, 8));
        ++host_messages;
    }
}
static ULONG READ_REGISTER_ULONG(PULONG r) { return *r; }
static void WRITE_REGISTER_ULONG(PULONG r, ULONG v)
{
    const ULONG offset = (ULONG)((r - bar) * 4) - OSVGPU_BAR0_RPC;
    *r = v;
    if (offset == OSVGPU_RPC_SEND_LO || offset == OSVGPU_RPC_SEND_HI ||
        offset == OSVGPU_RPC_RECV_LO || offset == OSVGPU_RPC_RECV_HI) {
        uint64_t pfn; int in_page;
        ++descriptor_writes;
        if (offset == OSVGPU_RPC_SEND_LO && host_send_pfn == 0 &&
            osvgpu_ring_desc_decode(reg(OSVGPU_RPC_SEND_HI), v, &pfn, &in_page) == OSVGPU_OK)
            host_send_pfn = pfn;
        if (offset == OSVGPU_RPC_RECV_LO && host_recv_pfn == 0 &&
            osvgpu_ring_desc_decode(reg(OSVGPU_RPC_RECV_HI), v, &pfn, &in_page) == OSVGPU_OK)
            host_recv_pfn = pfn;
    }
    if (offset == OSVGPU_RPC_DOORBELL) host_doorbell();
}

/* The volatile HARDWARE key: a few named values. */
static int key_open_ok = 1, key_handles;
static struct { wchar_t name[200]; int present; ULONG type, len; unsigned char data[sizeof(osvgpu_wddm_adopt_record)] __attribute__((aligned(8))); } values[4];
static NTSTATUS delete_override;
static NTSTATUS osvgpu_wddm_open_unload_key(PHANDLE key, BOOLEAN create)
{ (void)create; if (!key_open_ok) return STATUS_ACCESS_DENIED; ++key_handles; *key = (HANDLE)1; return STATUS_SUCCESS; }
static NTSTATUS ZwClose(HANDLE k) { assert(k == (HANDLE)1); --key_handles; return STATUS_SUCCESS; }
static int value_slot(const wchar_t *name)
{
    for (int i = 0; i < 4; ++i) if (values[i].present && wcscmp(values[i].name, name) == 0) return i;
    return -1;
}
static NTSTATUS ZwQueryValueKey(HANDLE k, UNICODE_STRING *n, int cls, PVOID buf, ULONG len, PULONG out)
{
    (void)k; assert(cls == KeyValuePartialInformation);
    int i = value_slot(n->Buffer);
    if (i < 0) return STATUS_OBJECT_NAME_NOT_FOUND;
    ULONG need = (ULONG)offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data) + values[i].len;
    *out = need;
    if (len < need) return STATUS_BUFFER_OVERFLOW;
    PKEY_VALUE_PARTIAL_INFORMATION v = buf;
    v->TitleIndex = 0; v->Type = values[i].type; v->DataLength = values[i].len;
    memcpy(v->Data, values[i].data, values[i].len);
    return STATUS_SUCCESS;
}
static NTSTATUS ZwDeleteValueKey(HANDLE k, UNICODE_STRING *n)
{
    (void)k;
    if (delete_override) return delete_override;
    int i = value_slot(n->Buffer);
    if (i < 0) return STATUS_OBJECT_NAME_NOT_FOUND;
    values[i].present = 0;
    return STATUS_SUCCESS;
}
static void put_value(const wchar_t *name, ULONG type, const void *d, ULONG len)
{
    int i = value_slot(name);
    for (int j = 0; i < 0 && j < 4; ++j) if (!values[j].present) i = j;
    assert(i >= 0 && len <= sizeof(values[i].data));
    wcscpy(values[i].name, name); values[i].present = 1; values[i].type = type;
    values[i].len = len; memcpy(values[i].data, d, len);
}
static NTSTATUS ZwSetValueKey(HANDLE k, UNICODE_STRING *n, ULONG ti, ULONG type, PVOID d, ULONG len)
{ (void)k; (void)ti; put_value(n->Buffer, type, d, len); return STATUS_SUCCESS; }
"""

RPC_WAIT = SRC[SRC.index("typedef struct osvgpu_wddm_rpc_waiter {"):
               SRC.index("/* Why an exchange poisoned the channel")]

RPC_EXCHANGE = SRC[SRC.index("#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT\n"
                             "static BOOLEAN osvgpu_wddm_rpc_admitted("):
                   SRC.index("/* RM's result for the exchange")] + "#endif\n"

BODY = RPC_WAIT + "\n".join(function(sig) for sig in (
    "static void osvgpu_wddm_free_unpublished(",
    "static BOOLEAN osvgpu_wddm_bar_has_dword(",
    "static ULONG osvgpu_wddm_read_bar_dword(",
    "static BOOLEAN osvgpu_wddm_read_ring_pair(",
    "static BOOLEAN osvgpu_wddm_same_ring_pair(",
    "static BOOLEAN osvgpu_wddm_ring_descriptors(",
    "static BOOLEAN osvgpu_wddm_adopt_record_valid(",
    "static ULONGLONG osvgpu_wddm_ring_positions(",
    "static BOOLEAN osvgpu_wddm_ring_at_rest(",
    "static PVOID osvgpu_wddm_kept_mapping(",
    "static ULONG osvgpu_wddm_consume_adopt_record(",
    "static ULONG osvgpu_wddm_adopt_rings(",
    "static NTSTATUS osvgpu_wddm_prepare_rings(",
    "static NTSTATUS osvgpu_wddm_ack_rpc_reply(",
    "static NTSTATUS osvgpu_wddm_rpc_guest_info(",
)) + "\n" + RPC_EXCHANGE + "\n".join(function(sig) for sig in (
    "static ULONG osvgpu_wddm_rm_result(",
    "static NTSTATUS osvgpu_wddm_free_root_client(",
    "static NTSTATUS osvgpu_wddm_alloc_root_client(",
    "static NTSTATUS osvgpu_wddm_resume_session(",
    "static NTSTATUS osvgpu_wddm_setup_objects(",
    "static NTSTATUS osvgpu_wddm_alloc_system_page(",
    "static void osvgpu_wddm_record_adopt_state(",
    "static void osvgpu_wddm_release_adopt_session_pages(",
))

CASES = r"""
#define ID L"PCI\\VEN_10DE&DEV_26B1&SUBSYS_170E10DE&REV_A1\\4&28aa03cd&0&0012"
#define OTHER L"PCI\\VEN_10DE&DEV_26B1&SUBSYS_170E10DE&REV_A1\\4&28aa03cd&0&0018"
#define ROOT 0xc1d00001u
#define DEVICE 0xc1d10001u
#define SUBDEVICE 0xc1d20001u

static void reset_world(void)
{
    memset(bar, 0, sizeof(bar)); memset(values, 0, sizeof(values));
    memset(allocated, 0, sizeof(allocated)); memset(mapped, 0, sizeof(mapped));
    memset(freed, 0, sizeof(freed)); memset(pfn_shift, 0, sizeof(pfn_shift));
    memset(objects, 0, sizeof(objects));
    descriptor_writes = doorbells = host_messages = 0;
    host_send_pfn = host_recv_pfn = 0; host_alive = 1; host_vgx_set = 0;
    host_free_forms = 1; host_free_ignored = host_drop_next = host_frees = host_allocs = 0;
    rpc_changes_descriptors = rpc_leaves_reply = 0;
    memset(host_refs, 0, sizeof(host_refs));
    after_unlock = NULL; clock_ticks = 0;
    key_open_ok = 1; delete_override = 0; raised = 0; trace_count = 0;
}
static void fresh(osvgpu_wddm_adapter *a, const wchar_t *id)
{
    memset(a, 0, sizeof(*a)); a->bar0 = bar; a->bar0_length = sizeof(bar);
    wcscpy(a->source_identity_instance, id); a->source_identity_chars = (ULONG)wcslen(id);
}
/* StartDevice up to its RM objects: rings, a message page, guest info, then
 * the root client, device, subdevice and static info. */
static NTSTATUS start(osvgpu_wddm_adapter *a)
{
    NTSTATUS status = osvgpu_wddm_prepare_rings(a);
    if (!NT_SUCCESS(status)) return status;
    if (a->message_page == NULL) a->message_page = osvgpu_wddm_alloc_page();
    status = osvgpu_wddm_rpc_guest_info(a);
    if (!NT_SUCCESS(status)) { osvgpu_wddm_free_unpublished(a); return status; }
    return osvgpu_wddm_setup_objects(a);
}
/* The session a working start leaves on the host: one of each. */
static int working(const osvgpu_wddm_adapter *a)
{
    return a->object_stage == 4 && !a->rpc_poisoned && a->guest_info_complete &&
        live(ROOT) && live(DEVICE) && live(SUBDEVICE) && live_count() == 3;
}
/* RPCs of a running driver: each one moves both rings by one entry. */
static void run(osvgpu_wddm_adapter *a, unsigned count)
{
    while (count--) {
        uint32_t hi, lo;
        ((uint32_t *)a->message_page)[3] = OSVGPU_FN_NOP;
        assert(osvgpu_ring_desc_encode(pfn_of(a->message_page), 0, &hi, &lo) == OSVGPU_OK);
        *pos(a->send_page, 0) = lo; *pos(a->send_page, 4) = hi;
        *pos(a->send_page, 8) = osvgpu_ring_advance_put(*pos(a->send_page, 8));
        bar[(OSVGPU_BAR0_RPC + OSVGPU_RPC_SEND_PUT) / 4] = *pos(a->send_page, 8);
        host_doorbell();
        *pos(a->recv_page, 12) = *pos(a->recv_page, 8);
    }
}
/* Offer a competing ordinary exchange precisely when StopDevice releases
 * rpc_mutex, both before its FREE and immediately after the FREE reply. */
static osvgpu_wddm_adapter *interleaved;
static unsigned interleave_attempts;
static void interleave_rpc(FAST_MUTEX *mutex)
{
    if (mutex != &interleaved->rpc_mutex || interleave_attempts == 2)
        return;
    if (interleave_attempts == 1 && host_last_function != OSVGPU_FN_FREE)
        return;
    ++interleave_attempts;
    const unsigned before = doorbells;
    after_unlock = NULL;
    assert(osvgpu_wddm_rpc_exchange(interleaved, OSVGPU_FN_NOP,
        OSVGPU_RPC_HEADER_BYTES, 0) == STATUS_DEVICE_PROTOCOL_ERROR);
    assert(doorbells == before);
    after_unlock = interleave_rpc;
}

static osvgpu_wddm_adapter *late_reply_adapter;
static void leave_late_reply(FAST_MUTEX *mutex)
{
    if (mutex == &late_reply_adapter->rpc_mutex && host_last_function == OSVGPU_FN_FREE) {
        *pos(late_reply_adapter->recv_page, 8) =
            osvgpu_ring_advance_put(*pos(late_reply_adapter->recv_page, 8));
        after_unlock = NULL;
    }
}

/* StopDevice then RemoveDevice. The published transport pages stay. */
static void stop_and_remove(osvgpu_wddm_adapter *a)
{
    if (rpc_leaves_reply) {
        late_reply_adapter = a;
        after_unlock = leave_late_reply;
    }
    osvgpu_wddm_record_adopt_state(a);
    osvgpu_wddm_free_unpublished(a);
    osvgpu_wddm_release_adopt_session_pages(a);
    assert(key_handles == 0 && !osvgpu_wddm_unload_mutex.held && fast_held == 0);
}
static osvgpu_wddm_adopt_record *stored(const wchar_t *id)
{
    int i = value_slot(id);
    return i < 0 ? NULL : (osvgpu_wddm_adopt_record *)values[i].data;
}
static void refuse(osvgpu_wddm_adapter *n, ULONG code)
{
    const unsigned writes = descriptor_writes, bells = doorbells;
    assert(osvgpu_wddm_prepare_rings(n) == STATUS_DEVICE_CONFIGURATION_ERROR);
    assert(trace(L"RingAdoptTrace") == code);
    assert(n->send_page == NULL && n->recv_page == NULL && n->message_page == NULL);
    assert(!n->rings_adopted && !n->rings_published);
    assert(descriptor_writes == writes && doorbells == bells);
}
/* A running instance that was stopped and has left its record. */
static void stopped(osvgpu_wddm_adapter *old)
{
    reset_world(); fresh(old, ID);
    assert(start(old) == STATUS_SUCCESS && working(old));
    assert(descriptor_writes == 4 && host_send_pfn == old->send_pfn);
    run(old, 82);
    stop_and_remove(old);
    assert(stored(ID) != NULL);
}
/* One enable on adopted rings; the host's answer to message 1 is traced. */
static NTSTATUS enable(osvgpu_wddm_adapter *n)
{
    const unsigned writes = descriptor_writes;
    fresh(n, ID);
    const NTSTATUS status = start(n);
    assert(trace(L"RingAdoptTrace") == OSVGPU_ADOPT_DONE && n->rings_adopted);
    assert(descriptor_writes == writes && stored(ID) == NULL);
    return status;
}

/* V3 reader's registry contract from card #393. It requires the exact
 * byte count, then reads a binary record with version 3 and mode 3. */
static BOOLEAN v3_reader_accepts(void)
{
    enum { record_size = 72 };
    ULONG storage[(offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data) + record_size) / sizeof(ULONG)];
    PKEY_VALUE_PARTIAL_INFORMATION value = (PKEY_VALUE_PARTIAL_INFORMATION)storage;
    UNICODE_STRING name;
    ULONG bytes;
    RtlInitUnicodeString(&name, ID);
    return ZwQueryValueKey((HANDLE)1, &name, KeyValuePartialInformation, value,
                           sizeof(storage), &bytes) == STATUS_SUCCESS &&
        bytes == sizeof(storage) && value->Type == REG_BINARY &&
        value->DataLength == record_size && value->Data[0] == 3 &&
        value->Data[4] == OSVGPU_ADOPT_MODE;
}

static void allocate_session_pages(osvgpu_wddm_adapter *a)
{
    PVOID *const pages[] = {
        &a->ce_userd_page, &a->ce_gpfifo_page, &a->ce_push_page,
        &a->graphics_userd_page, &a->graphics_gpfifo_page, &a->graphics_push_page,
        &a->nvenc_userd_page, &a->nvenc_gpfifo_page, &a->nvenc_push_page,
        &a->shared_compute.userd_page, &a->shared_compute.gpfifo_page, &a->shared_compute.push_page,
        &a->destination_page, &a->system_memory_page, &a->graphics_target_page,
    };
    for (unsigned i = 0; i < RTL_NUMBER_OF(pages); ++i)
        assert(osvgpu_wddm_alloc_system_page(a, pages[i], 0xc1d80000u + i,
            osvgpu_wddm_next_rpc_sequence(a)) == STATUS_SUCCESS);
}

static unsigned guest_pages(void)
{
    unsigned count = 0;
    for (unsigned i = 0; i < POOL; ++i) count += allocated[i] != 0;
    return count;
}

int main(void)
{
    osvgpu_wddm_adapter old, n, m;
    osvgpu_wddm_adopt_record r;

    /* Cold start: no descriptors, no record, no session work. */
    reset_world(); fresh(&n, ID);
    assert(start(&n) == STATUS_SUCCESS && trace(L"RingAdoptTrace") == OSVGPU_ADOPT_NONE);
    assert(!n.rings_adopted && descriptor_writes == 4 && host_messages == 5 && working(&n));
    assert(trace(L"SessionResumeTrace") == ~0ull && host_frees == 0);
    puts("cold start unchanged");

    /* The mock host is the native one: a second root is a duplicate, and
     * guest info is answered 0x40, while the session lives. */
    assert(host_add(ROOT, 0) == HOST_DUPLICATE);
    { uint32_t msg[64] = {0}; msg[3] = OSVGPU_FN_SET_GUEST_SYSTEM_INFO;
      assert(host_handle(msg) == HOST_VGX_ALREADY); }
    puts("mock host keeps the session like the 535 plugin");

    /* Disable frees the root client and records; enable adopts, takes 0x40
     * for message 1, allocates the root again and starts. Three cycles. */
    stopped(&old);
    r = *stored(ID);
    assert(r.version == 4 && r.flags == OSVGPU_ADOPT_MODE && r.session_state == 0);
    assert(r.send_pfn == old.send_pfn && r.recv_pfn == old.recv_pfn &&
           r.message_pfn == pfn_of(old.message_page));
    assert(r.send_va == (uint64_t)(ULONG_PTR)old.send_page && r.message_va == (uint64_t)(ULONG_PTR)old.message_page);
    assert(r.send_put == *pos(old.send_page, 8) && r.recv_put == *pos(old.recv_page, 8));
    assert(host_frees == 1 && live_count() == 0 && host_alive && host_vgx_set);
    assert(trace(L"SessionFreeStopTrace") == (0xffffffff00000000ull | 0));
    assert(old.graphics_restart_blocked && old.rpc_poisoned);
    assert(trace(L"UnloadProofStatusTrace") == STATUS_SUCCESS && trace(L"UnloadRpcStatusTrace") == 0);
    for (int i = 0; i < POOL; ++i) assert(!freed[i]);
    {
        void *const send = old.send_page, *const recv = old.recv_page, *const message = old.message_page;
        for (int cycle = 0; cycle < 3; ++cycle) {
            const ULONG put = *pos(send, 8);
            assert(enable(&n) == STATUS_SUCCESS && working(&n));
            assert(trace(L"RingPreparePathTrace") == 4);
            assert(n.send_page == send && n.recv_page == recv && n.message_page == message);
            assert(trace(L"RingAdoptGuestInfoTrace") == HOST_VGX_ALREADY);
            assert(trace(L"RingAdoptSessionTrace") == 0);
            assert(trace(L"SessionResumeTrace") == ((ULONGLONG)OSVGPU_RESUME_DIRECT << 32));
            assert(trace(L"SessionFreeStartTrace") == ~0ull && trace(L"SessionResumeStatusTrace") == 0);
            assert(trace(L"RingAdoptSendPositionsTrace") == ((ULONGLONG)put << 32 | put));
            assert(reg(OSVGPU_RPC_SEND_PUT) == *pos(send, 8));
            assert(*pos(recv, 8) == *pos(recv, 12));        /* replies drained */
            run(&n, 5);
            fresh(&m, ID);                                    /* record not yet written */
            refuse(&m, OSVGPU_ADOPT_NO_RECORD);
            stop_and_remove(&n);
            assert(stored(ID) != NULL && stored(ID)->session_state == 0 && live_count() == 0);
            assert(stored(ID)->send_va == (uint64_t)(ULONG_PTR)send);
        }
        for (int i = 0; i < POOL; ++i) assert(!freed[i]);
        assert(host_send_pfn == pfn_of(send) && host_recv_pfn == pfn_of(recv));
    }
    puts("free at stop: three disable/enable cycles reach a working start");

    /* The free at stop refused: the start frees first, then allocates. */
    reset_world(); fresh(&old, ID); assert(start(&old) == STATUS_SUCCESS);
    host_free_forms = 0; stop_and_remove(&old);
    assert(stored(ID) != NULL && stored(ID)->session_state == HOST_BAD_PARENT && live_count() == 3);
    assert(trace(L"SessionFreeStopTrace") == ((ULONGLONG)HOST_BAD_PARENT << 32 | HOST_BAD_PARENT));
    assert(trace(L"UnloadRpcStatusTrace") == (ULONG)STATUS_UNSUCCESSFUL);
    host_free_forms = 1;
    for (int cycle = 0; cycle < 3; ++cycle) {
        assert(enable(&n) == STATUS_SUCCESS && working(&n));
        assert(trace(L"RingAdoptSessionTrace") == (cycle ? 0 : HOST_BAD_PARENT));
        if (cycle == 0) {
            assert(trace(L"SessionResumeTrace") == ((ULONGLONG)OSVGPU_RESUME_FREED_AT_START << 32));
            assert(trace(L"SessionFreeStartTrace") == (0xffffffff00000000ull | 0));
        }
        stop_and_remove(&n); assert(stored(ID) != NULL);
    }
    puts("free refused at stop: the start frees, three cycles");

    /* A refusal at stop leaves the session live. At start only the second
     * parent form is accepted. */
    reset_world(); fresh(&old, ID); assert(start(&old) == STATUS_SUCCESS);
    host_free_forms = 0; stop_and_remove(&old); host_free_forms = 2;
    assert(enable(&n) == STATUS_SUCCESS && working(&n));
    assert(trace(L"SessionFreeStartTrace") == ((ULONGLONG)0 << 32 | HOST_BAD_PARENT));
    assert(trace(L"SessionResumeTrace") == ((ULONGLONG)OSVGPU_RESUME_FREED_AT_START << 32));
    stop_and_remove(&n);
    assert(trace(L"SessionFreeStopTrace") == ((ULONGLONG)0 << 32 | HOST_BAD_PARENT));
    assert(stored(ID)->session_state == 0);
    assert(enable(&n) == STATUS_SUCCESS && working(&n));
    puts("old session freed at start; parent = client form used when parent 0 is refused");

    /* The stop's free acknowledged but the client still there: the duplicate
     * ALLOC_ROOT makes the start free once more and retry. */
    reset_world(); fresh(&old, ID); assert(start(&old) == STATUS_SUCCESS);
    host_free_ignored = 1; stop_and_remove(&old);
    assert(stored(ID)->session_state == 0 && live(ROOT));
    assert(enable(&n) == STATUS_SUCCESS && working(&n));
    assert(trace(L"SessionResumeTrace") == ((ULONGLONG)OSVGPU_RESUME_RETRIED << 32));
    assert(trace(L"SessionFreeStartTrace") == (0xffffffff00000000ull | 0));
    puts("duplicate root after a reported free: freed again and retried once");

    /* The host refuses every client free: the start ends at ALLOC_ROOT with
     * the duplicate, the channel stays sane, nothing is retried twice. */
    reset_world(); fresh(&old, ID); assert(start(&old) == STATUS_SUCCESS);
    host_free_forms = 0; stop_and_remove(&old);
    {
        const int frees = host_frees;
        assert(enable(&n) == STATUS_UNSUCCESSFUL && !n.rpc_poisoned && n.object_stage == 0);
        assert(host_frees == frees + 2);
        assert(trace(L"SessionResumeTrace") == ((ULONGLONG)OSVGPU_RESUME_FREED_AT_START << 32 | HOST_DUPLICATE));
        assert(trace(L"SessionFreeStartTrace") == ((ULONGLONG)HOST_BAD_PARENT << 32 | HOST_BAD_PARENT));
        assert(trace(L"SessionFreeStartStatusTrace") == (ULONG)STATUS_UNSUCCESSFUL);
        assert(trace(L"SessionResumeStatusTrace") == (ULONG)STATUS_UNSUCCESSFUL);
        assert(live_count() == 3);
    }
    reset_world(); fresh(&old, ID); assert(start(&old) == STATUS_SUCCESS);
    host_free_ignored = 1; stop_and_remove(&old); host_free_forms = 0;
    assert(enable(&n) == STATUS_UNSUCCESSFUL && !n.rpc_poisoned);
    assert(trace(L"SessionResumeTrace") == ((ULONGLONG)OSVGPU_RESUME_RETRIED << 32 | HOST_DUPLICATE));
    puts("client free refused everywhere: start fails at ALLOC_ROOT, traced");

    /* After an accepted function 47 the host ignores the old rings: the
     * guest side adopts, message 1 gets no reply, the start times out. */
    stopped(&old);
    { uint32_t msg[64] = {0}; msg[3] = OSVGPU_FN_UNLOADING_GUEST_DRIVER; assert(host_handle(msg) == 0); }
    assert(enable(&n) == STATUS_IO_TIMEOUT && n.rpc_poisoned && !n.guest_info_complete);
    assert(trace(L"RingAdoptGuestInfoTrace") == OSVGPU_RPC_RESULT_PENDING);
    assert(trace(L"SessionResumeTrace") == ~0ull);
    puts("after an unload the adopted rings get no reply, as natively");

    /* No reply to a free: the channel is poisoned and no record is left. */
    reset_world(); fresh(&old, ID); assert(start(&old) == STATUS_SUCCESS);
    host_drop_next = 1; stop_and_remove(&old);
    assert(stored(ID) == NULL && old.rpc_poisoned && old.graphics_restart_blocked);
    assert(trace(L"SessionFreeStopTrace") == ~0ull && trace(L"UnloadProofStatusTrace") != STATUS_SUCCESS);
    stopped(&old); host_drop_next = 1;
    assert(enable(&n) == STATUS_DEVICE_PROTOCOL_ERROR);   /* stop freed: ALLOC_ROOT direct */
    assert(n.rpc_poisoned && trace(L"SessionResumeTrace") == ((ULONGLONG)OSVGPU_RESUME_DIRECT << 32 | OSVGPU_RPC_RESULT_PENDING));
    reset_world(); fresh(&old, ID); assert(start(&old) == STATUS_SUCCESS);
    host_free_forms = 0; stop_and_remove(&old); host_drop_next = 1;
    assert(enable(&n) == STATUS_DEVICE_PROTOCOL_ERROR && n.rpc_poisoned && live(ROOT));
    assert(trace(L"SessionResumeTrace") == ((ULONGLONG)OSVGPU_RESUME_FREED_AT_START << 32 | OSVGPU_RPC_RESULT_PENDING));
    assert(trace(L"SessionFreeStartTrace") == ~0ull);
    /* Keep the original request on a transport failure. */
    assert(*(ULONG *)((PUCHAR)n.message_page + 12) == OSVGPU_FN_FREE);
    puts("a lost free reply poisons and records nothing");

    /* Missing record: refused. */
    stopped(&old); memset(values, 0, sizeof(values)); fresh(&n, ID);
    refuse(&n, OSVGPU_ADOPT_NO_RECORD);
    puts("missing record refused");

    /* Consumed once: a second start in the same boot finds nothing. */
    stopped(&old); fresh(&n, ID); assert(osvgpu_wddm_prepare_rings(&n) == STATUS_SUCCESS);
    fresh(&m, ID); refuse(&m, OSVGPU_ADOPT_NO_RECORD);
    puts("record consumed once");

    /* Wrong instance: refused, and the other instance's record stays. */
    stopped(&old); fresh(&n, OTHER);
    refuse(&n, OSVGPU_ADOPT_NO_RECORD); assert(stored(ID) != NULL);
    puts("wrong instance refused");

    /* Stale: a record from an earlier pair of pages. */
    stopped(&old); r = *stored(ID);
    r.send_pfn = old.recv_pfn + 2; put_value(ID, REG_BINARY, &r, sizeof(r)); fresh(&n, ID);
    refuse(&n, OSVGPU_ADOPT_DESCRIPTORS); assert(stored(ID) == NULL);
    stopped(&old); r = *stored(ID);
    r.recv_pfn = old.recv_pfn + 2; put_value(ID, REG_BINARY, &r, sizeof(r)); fresh(&n, ID);
    refuse(&n, OSVGPU_ADOPT_DESCRIPTORS);
    puts("stale record refused and deleted");

    /* Mismatched PFNs: a kept mapping that no longer maps its page. */
    for (int which = 0; which < 3; ++which) {
        stopped(&old);
        void *const p = which == 0 ? old.send_page : which == 1 ? old.recv_page : old.message_page;
        pfn_shift[page_index(p)] = 7; fresh(&n, ID);
        refuse(&n, OSVGPU_ADOPT_MAPPING);
    }
    for (int which = 0; which < 3; ++which) {
        stopped(&old); r = *stored(ID);
        if (which == 0) r.message_pfn = r.send_pfn + 9;
        if (which == 1) r.message_va += PAGE_SIZE;
        if (which == 2) r.send_va = 0x10000;                 /* not a kernel address */
        put_value(ID, REG_BINARY, &r, sizeof(r)); fresh(&n, ID);
        refuse(&n, OSVGPU_ADOPT_MAPPING);
    }
    stopped(&old); mapped[page_index(old.message_page)] = 0; fresh(&n, ID);
    refuse(&n, OSVGPU_ADOPT_MAPPING);
    puts("mismatched PFNs and mappings refused");

    /* Coherent VA and PFN naming an unrelated page still fail. */
    stopped(&old); r = *stored(ID);
    void *unrelated = osvgpu_wddm_alloc_page();
    r.message_va = (uint64_t)(ULONG_PTR)unrelated;
    r.message_pfn = pfn_of(unrelated);
    put_value(ID, REG_BINARY, &r, sizeof(r)); fresh(&n, ID);
    refuse(&n, OSVGPU_ADOPT_MESSAGE_ENTRY);
    assert(*(ULONG *)unrelated == 0x5a5a5a5au);

    /* Each dynamic field has a live check, even for an in-range position. */
    for (int which = 0; which < 4; ++which) {
        stopped(&old); r = *stored(ID);
        if (which == 0) r.send_put = osvgpu_ring_advance_put(r.send_put);
        if (which == 1) r.recv_put = osvgpu_ring_advance_put(r.recv_put);
        if (which == 2) ++r.rpc_sequence;
        if (which == 3) ++r.session_state;
        put_value(ID, REG_BINARY, &r, sizeof(r)); fresh(&n, ID);
        refuse(&n, which < 2 ? OSVGPU_ADOPT_POSITIONS : OSVGPU_ADOPT_FREE_REPLY);
    }

    /* Positions: out of range, unaligned, or not at rest. */
    for (int which = 0; which < 5; ++which) {
        stopped(&old);
        if (which == 0) *pos(old.send_page, 8) = *pos(old.send_page, 12) = OSVGPU_RING_BYTES;
        if (which == 1) *pos(old.send_page, 8) = *pos(old.send_page, 12) = 0x2a4;
        if (which == 2) *pos(old.send_page, 12) = osvgpu_ring_advance_put(*pos(old.send_page, 12));
        if (which == 3) *pos(old.recv_page, 8) = osvgpu_ring_advance_put(*pos(old.recv_page, 8));
        if (which == 4) *pos(old.recv_page, 8) = *pos(old.recv_page, 12) = 0xffffffffu;
        fresh(&n, ID); refuse(&n, OSVGPU_ADOPT_POSITIONS);
    }
    puts("out-of-range and busy positions refused");

    /* Malformed records, and records of the retired arms A and B. */
    for (int which = 0; which < 7; ++which) {
        stopped(&old); r = *stored(ID);
        ULONG type = REG_BINARY, len = sizeof(r);
        if (which == 0) r.version = 2;                       /* arm A or B media */
        if (which == 1) r.flags = 1;                         /* arm A: after function 47 */
        if (which == 2) r.flags = 2;                         /* arm B */
        if (which == 3) type = REG_QWORD;
        if (which == 4) len = 24;                            /* a #197 proof */
        if (which == 5) r.recv_pfn = r.send_pfn;
        if (which == 6) r.message_pfn = 0;
        put_value(ID, type, &r, len); fresh(&n, ID);
        refuse(&n, OSVGPU_ADOPT_BAD_RECORD); assert(stored(ID) == NULL);
    }
    stopped(&old); delete_override = STATUS_ACCESS_DENIED; fresh(&n, ID);
    refuse(&n, OSVGPU_ADOPT_NO_RECORD); delete_override = 0;
    puts("malformed, retired-arm and undeletable records refused");

    /* Warm reboot: the host keeps its descriptors, Windows drops the volatile
     * hive and every mapping; the pages may be reused. */
    stopped(&old);
    memset(values, 0, sizeof(values)); memset(mapped, 0, sizeof(mapped));
    memset(allocated, 0, sizeof(allocated));
    fresh(&n, ID); refuse(&n, OSVGPU_ADOPT_NO_RECORD);
    /* Even a record that survived could not adopt: its mappings are gone. */
    stopped(&old); r = *stored(ID);
    memset(mapped, 0, sizeof(mapped)); memset(allocated, 0, sizeof(allocated));
    (void)osvgpu_wddm_alloc_page(); (void)osvgpu_wddm_alloc_page();
    pfn_shift[0] = pfn_shift[1] = 0x100;                       /* reused for other memory */
    fresh(&n, ID); refuse(&n, OSVGPU_ADOPT_MAPPING);
    puts("warm reboot never adopts");

    /* A cold start also consumes a leftover record, and frees nothing. */
    reset_world(); put_value(ID, REG_BINARY, &r, sizeof(r)); fresh(&n, ID);
    assert(start(&n) == STATUS_SUCCESS && stored(ID) == NULL && !n.rings_adopted && host_frees == 0);
    puts("cold start deletes a leftover record");

    /* Upgrade across an incompatible format in both directions. The first
     * 72 bytes of v4 deliberately preserve the v3 field layout. */
    stopped(&old); r = *stored(ID);
    assert(!v3_reader_accepts());                              /* new writer, old reader */
    r.version = 3;
    put_value(ID, REG_BINARY, &r, offsetof(osvgpu_wddm_adopt_record, layout));
    assert(v3_reader_accepts());
    fresh(&n, ID); refuse(&n, OSVGPU_ADOPT_BAD_RECORD);          /* old writer, new reader */
    assert(stored(ID) == NULL);
    stopped(&old); r = *stored(ID); ++r.version;                /* unknown future version */
    put_value(ID, REG_BINARY, &r, sizeof(r)); fresh(&n, ID); refuse(&n, OSVGPU_ADOPT_BAD_RECORD);
    stopped(&old); r = *stored(ID); ++r.layout.entry_bytes;     /* known version, wrong ABI */
    put_value(ID, REG_BINARY, &r, sizeof(r)); fresh(&n, ID); refuse(&n, OSVGPU_ADOPT_BAD_RECORD);
    puts("both incompatible version directions and a layout mismatch refused");

    /* Context: elevated IRQL, no instance ID, truncated BAR. */
    stopped(&old); raised = 1; fresh(&n, ID); refuse(&n, OSVGPU_ADOPT_CONTEXT); raised = 0;
    assert(stored(ID) != NULL);
    fresh(&n, L""); n.source_identity_chars = 0; refuse(&n, OSVGPU_ADOPT_CONTEXT);
    fresh(&n, ID); n.bar0_length = OSVGPU_BAR0_RPC + OSVGPU_RPC_RECV_HI + 3;
    assert(osvgpu_wddm_prepare_rings(&n) == STATUS_DEVICE_CONFIGURATION_ERROR && stored(ID) != NULL);
    puts("context checks refuse");

    /* Stop drains under rpc_mutex and keeps ordinary exchanges out on both
     * sides of the FREE, including an exchange without escape_mutex. */
    reset_world(); fresh(&old, ID); assert(start(&old) == STATUS_SUCCESS);
    interleaved = &old; interleave_attempts = 0; after_unlock = interleave_rpc;
    stop_and_remove(&old);
    after_unlock = NULL;
    assert(interleave_attempts == 2 && stored(ID) != NULL && host_frees == 1);
    assert(enable(&n) == STATUS_SUCCESS);
    puts("ordinary RPC rejected before and immediately after the stop FREE");

    /* Stop: no free and no record unless the rings are intact. */
    reset_world(); fresh(&old, ID); assert(start(&old) == STATUS_SUCCESS);
    old.rpc_poisoned = TRUE; stop_and_remove(&old);
    assert(stored(ID) == NULL && host_frees == 0 && live(ROOT));
    reset_world(); fresh(&old, ID); assert(start(&old) == STATUS_SUCCESS);
    bar[(OSVGPU_BAR0_RPC + OSVGPU_RPC_RECV_LO) / 4] ^= 0x1000; stop_and_remove(&old);
    assert(stored(ID) == NULL && host_frees == 0);
    reset_world(); fresh(&old, ID); assert(start(&old) == STATUS_SUCCESS);
    key_open_ok = 0; stop_and_remove(&old);
    assert(host_frees == 0 && !old.graphics_restart_blocked);
    reset_world(); fresh(&old, ID); assert(start(&old) == STATUS_SUCCESS);
    rpc_changes_descriptors = 1; stop_and_remove(&old); assert(stored(ID) == NULL && old.rpc_poisoned);
    reset_world(); fresh(&old, ID); assert(start(&old) == STATUS_SUCCESS);
    rpc_leaves_reply = 1; stop_and_remove(&old); assert(stored(ID) == NULL);
    /* A stale record of this instance is removed before anything else. */
    reset_world(); fresh(&old, ID); assert(start(&old) == STATUS_SUCCESS);
    put_value(ID, REG_BINARY, &r, sizeof(r)); old.rpc_poisoned = TRUE;
    stop_and_remove(&old); assert(stored(ID) == NULL);
    puts("stop frees and records only with intact rings at rest");

    /* Populate every adapter-owned slot using the real registration
     * exchange. The allocator asserts that the host dropped its reference
     * before freeing a page and can return pages to subsequent starts. */
    stopped(&old);
    const unsigned baseline = guest_pages();
    assert(baseline == 3);
    for (unsigned cycle = 0; cycle < 50; ++cycle) {
        assert(enable(&n) == STATUS_SUCCESS && working(&n));
        allocate_session_pages(&n);
        assert(guest_pages() == baseline + 15);
        stop_and_remove(&n);
        assert(guest_pages() == baseline && live_count() == 0);
        assert(trace(L"SessionPagesReleasedTrace") == 15);
    }
    assert(enable(&n) == STATUS_SUCCESS);
    allocate_session_pages(&n);
    host_free_forms = 0; stop_and_remove(&n);
    assert(guest_pages() == baseline + 15 && live(ROOT));
    puts("50 cycles return to the three-page baseline; a refused FREE retains live pages");

    assert(key_handles == 0 && !osvgpu_wddm_unload_mutex.held && fast_held == 0);
    puts("same-boot adopt arm C passed");
    return 0;
}
"""


def main():
    cc = shlex.split(os.environ.get("CC", "cc"))
    with tempfile.TemporaryDirectory() as tmp:
        source = Path(tmp) / "adopt.c"
        source.write_text(STUBS + BODY + CASES)
        exe = Path(tmp) / "adopt"
        subprocess.run([*cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                        "-Wno-unused-function", "-g", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=undefined",
                        "-DOSVGPU_INTERNAL_SAME_BOOT_ADOPT=1",
                        "-I", str(ROOT / "include"), "-o", str(exe), str(source),
                        str(ROOT / "src/wire.c")], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
