#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the miniport's RPC exchange against a mock host and check the failure
record (card #159): one record for the exchange that poisons the channel, with
the step it failed at, written only once rpc_mutex is released; none for a reply
that succeeds or that the host refuses. With the BAR unmapped it writes
nothing (card #174). The copy channel's token step of StartDevice runs on the
same exchange, for the record of a refused token. Both records name the start
that wrote them (card #203).

What poisons the channel outside the exchange is run too (card #230): guest
info, the dynamic page map, a compute alias that cannot be freed and a
copy-engine timeout. Each writes the same record with a step of its own, and
none replaces the record of an exchange that had poisoned the channel first.

The mocks model the IRQL a fast mutex gives (card #251): its holder is at
APC_LEVEL, and the registry takes a value only at PASSIVE_LEVEL. The record is
written by the miniport's own registry writer. Failures under escape_mutex are
run too, and the source is checked for a release of that mutex that does not go
through the helper which writes a waiting record."""
import os
import re
import shlex
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
kmd = (ROOT / "src/kmd/wddm.c").read_text()


def block(first, last):
    start = kmd.index(first)
    return kmd[start:kmd.index(last, start) + len(last)]



# A raw release would leave a waiting record unwritten. Outside comments, the
# mutex may only be declared, initialised, acquired, and released by the helper.
releases = []
for path in sorted((ROOT / "src/kmd").iterdir()):
    code = re.sub(r"/\*.*?\*/|//[^\n]*", lambda m: "\n" * m[0].count("\n"),
                  path.read_text(), flags=re.S)
    for number, line in enumerate(code.splitlines(), 1):
        if not re.search(r"\bescape_mutex\b", line):
            continue
        if re.fullmatch(r"\s*(FAST_MUTEX escape_mutex;|Ex(Acquire|Initialize)FastMutex"
                        r"\(&(\w+->)*escape_mutex\);)\s*", line):
            continue
        assert re.fullmatch(r"\s*ExReleaseFastMutex\(&adapter->escape_mutex\);\s*", line), \
            f"{path.name}:{number}: unexpected use of escape_mutex: {line.strip()}"
        releases.append((path.name, number))
unlock = re.search(r"^static void osvgpu_wddm_escape_unlock\([^;{]*\{.*?^\}", kmd,
                   re.M | re.S)
first_line = kmd[:unlock.start()].count("\n") + 1
assert len(releases) == 1 and releases[0][0] == "wddm.c" and \
    first_line < releases[0][1] <= first_line + unlock[0].count("\n"), \
    f"release escape_mutex with osvgpu_wddm_escape_unlock: {releases}"

types = (block("typedef struct osvgpu_capture_probe_result {", "} osvgpu_capture_probe_result;") + "\n" +
         block("typedef struct osvgpu_wddm_rpc_waiter {", "} osvgpu_wddm_rpc_waiter;") + "\n" +
         block("enum {\n    OSVGPU_RPC_FAILED_DESCRIPTOR", "\n};") + "\n" +
         block("typedef struct osvgpu_wddm_rpc_failure {", "} osvgpu_wddm_rpc_failure;") + "\n" +
         block("typedef struct osvgpu_wddm_ce_token_refusal {", "} osvgpu_wddm_ce_token_refusal;"))
# The stamp and the refusal record, and StartDevice's token step as it stands.
stamp = re.search(r"^static void osvgpu_wddm_failure_stamp\([^;{]*\{.*?^\}", kmd, re.M | re.S)[0]
refusal = re.search(r"^static void osvgpu_wddm_record_ce_token_refusal\([^;{]*\{.*?^\}",
                    kmd, re.M | re.S)[0]
token_step = block("    if (adapter->ce_stage == 6) {\n", "        adapter->ce_stage = 7;\n    }\n")
body = re.search(r"^static NTSTATUS osvgpu_wddm_rpc_exchange\([^;{]*\{.*?^\}",
                 kmd, re.M | re.S)[0]
# This fixture compiles the switch-off signature, which ends the signature
# selection before the common function body.
body = body.replace("\n#endif\n{", "\n{", 1)
def function(name):
    return re.search(rf"^static (?:NTSTATUS|void) {name}\([^;{{]*\{{.*?^\}}",
                     kmd, re.M | re.S)[0]


# The registry writer and what keeps a record until it can be used.
writer = "\n".join(function(name) for name in (
    "osvgpu_wddm_record_binary", "osvgpu_wddm_write_rpc_failure",
    "osvgpu_wddm_escape_unlock"))
helpers = function("osvgpu_wddm_fill_rpc_failure")
sites = "\n".join(function(name) for name in (
    "osvgpu_wddm_record_bootstrap_failure", "osvgpu_wddm_rpc_guest_info"))
after = "\n".join(function(name) for name in (
    "osvgpu_wddm_poison_rpc", "osvgpu_wddm_map_dynamic_system_page",
    "osvgpu_wddm_map_compute_alias", "osvgpu_wddm_run_copy_locked"))
local = sorted(name for name in set(re.findall(r"\b(OSVGPU_[A-Z0-9_]+)\b",
                                              writer + body + token_step + helpers + sites + after))
               if re.search(rf"^#define {name}\b", kmd, re.M))
defines = "\n".join(re.search(rf"^#define {name}\b(?:[^\n]*\\\n)*[^\n]*$", kmd, re.M)[0]
                    for name in local)

fixture = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#define OSVGPU_INTERNAL_SCREEN_CAPTURE 1
#include "osvgpu/compute_qmd.h"
#include "osvgpu/escape.h"
#include "osvgpu/rpc_poll.h"
#include "osvgpu/wire.h"

typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uint64_t ULONGLONG;
typedef int32_t NTSTATUS;
typedef uint8_t UCHAR, BOOLEAN, *PUCHAR;
typedef ULONG *PULONG;
typedef size_t SIZE_T;
typedef wchar_t *PWSTR;
typedef struct { int64_t QuadPart; } LARGE_INTEGER, PHYSICAL_ADDRESS;
#define TRUE 1
#define FALSE 0
#define NT_SUCCESS(s) ((s) >= 0)
#define STATUS_SUCCESS 0
#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xc0000001u)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xc000000du)
#define STATUS_DEVICE_PROTOCOL_ERROR ((NTSTATUS)0xc0000186u)
#define STATUS_DEVICE_NOT_READY ((NTSTATUS)0xc00000a3u)
#define STATUS_DATA_ERROR ((NTSTATUS)0xc000003eu)
#define STATUS_IO_TIMEOUT ((NTSTATUS)0xc00000b5u)
#define STATUS_DEVICE_BUSY ((NTSTATUS)0x80000011u)
#define STATUS_DEVICE_CONFIGURATION_ERROR ((NTSTATUS)0xc0000182u)
#define STATUS_CONFLICTING_ADDRESSES ((NTSTATUS)0xc0000018u)
#define STATUS_ALERTED ((NTSTATUS)0x101)
#define PAGE_SIZE 4096u
#define PAGE_SHIFT 12
#define MAXULONGLONG UINT64_MAX
#define VOID void
#define KernelMode 0
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define RtlCopyMemory(to, from, bytes) memcpy(to, from, bytes)
#define RtlZeroMemory(to, bytes) memset(to, 0, bytes)
#define RtlFillMemory(to, bytes, value) memset(to, value, bytes)
#define RTL_NUMBER_OF(a) (sizeof(a) / sizeof((a)[0]))
#define min(a, b) ((a) < (b) ? (a) : (b))

typedef struct osvgpu_wddm_adapter osvgpu_wddm_adapter;
static size_t RtlCompareMemory(const void *a, const void *b, size_t bytes)
{
    return memcmp(a, b, bytes) ? 0 : bytes;
}
#define READ_REGISTER_ULONG(where) (*(where))

static ULONG message[1024], send_ring[1024], recv_ring[1024];
static ULONG bar[(OSVGPU_BAR0_RPC + 0x1000u) / 4u];
/* A fast mutex is not recursive, and its holder runs at APC_LEVEL. */
static int mutex_depth;
static void ExAcquireFastMutex(int *mutex)
{
    assert(!*mutex);
    *mutex = 1;
    ++mutex_depth;
}
static void ExReleaseFastMutex(int *mutex)
{
    assert(*mutex && mutex_depth);
    *mutex = 0;
    --mutex_depth;
}
#define PASSIVE_LEVEL 0
#define APC_LEVEL 1
static int KeGetCurrentIrql(void) { return mutex_depth ? APC_LEVEL : PASSIVE_LEVEL; }

/* The registry, as the miniport's writer uses it. */
typedef struct { const wchar_t *name; } UNICODE_STRING;
typedef int OBJECT_ATTRIBUTES;
typedef void *HANDLE, *PVOID;
#define RTL_CONSTANT_STRING(text) {text}
#define RtlInitUnicodeString(string, text) ((string)->name = (text))
#define InitializeObjectAttributes(a, path, flags, root, security) \
    ((void)(path), *(a) = 0)
#define OBJ_CASE_INSENSITIVE 0x40
#define OBJ_KERNEL_HANDLE 0x200
#define KEY_SET_VALUE 2
#define REG_OPTION_NON_VOLATILE 0
#define REG_BINARY 3
#define KeMemoryBarrier() ((void)0)
#define RtlCopyMemory(to, from, bytes) memcpy(to, from, bytes)
static volatile LONG osvgpu_wddm_start_attempt_id;
static LONG InterlockedCompareExchange(volatile LONG *at, LONG value, LONG comparand)
{
    const LONG old = *at;
    if (old == comparand) *at = value;
    return old;
}
static int64_t system_time;
static void KeQuerySystemTimePrecise(LARGE_INTEGER *now) { now->QuadPart = system_time; }
#define WRITE_REGISTER_ULONG(where, value) (*(where) = (value))

static PHYSICAL_ADDRESS page_address = {0x12345000};
static PHYSICAL_ADDRESS MmGetPhysicalAddress(void *page)
{
    (void)page;
    return page_address;
}
static LARGE_INTEGER KeQueryPerformanceCounter(LARGE_INTEGER *frequency)
{
    LARGE_INTEGER now = {0};
    if (frequency) frequency->QuadPart = 10000000;
    return now;
}

/* What the mock host does for the next exchange. */
static int consumes, replies, acks;
static ULONG reply_sequence, reply_result, reply_token;
static ULONG sent_function, sent_length, sent_sequence;
static uint64_t clock_us;
static int echo, calls, silent_from;
static ULONG results[4];
static ULONGLONG reply_va;
static uint64_t mock_elapsed(void *c) { (void)c; return clock_us; }
static void mock_pause(void *c, uint32_t us) { (void)c; clock_us += us; }
static int mock_consumed(void *c) { (void)c; return consumes; }
static int mock_replied(void *c)
{
    (void)c;
    if (!replies) return 0;
    if (echo) {
        if (silent_from && calls + 1 >= silent_from) return 0;
        send_ring[3] = send_ring[2]; /* the host took the request */
        sent_length = message[2];
        sent_function = message[3];
        reply_sequence = message[6];
        reply_result = results[calls++];
        memcpy((UCHAR *)message + OSVGPU_RPC_HEADER_BYTES + 0x40, &reply_va,
               sizeof(reply_va));
    }
    const ULONG words[16] = {OSVGPU_RPC_VERSION_V03_00, OSVGPU_RPC_SIGNATURE,
        sent_length, sent_function, reply_result, 0, reply_sequence, 0,
        0xc1d00001u, 0xc0de0001u, reply_token, 11, 12, 13, 14, 15};
    memcpy(message, words, sizeof(words));
    return 1;
}
static const osvgpu_rpc_wait_ops osvgpu_wddm_rpc_consume_ops = {
    mock_elapsed, mock_consumed, mock_pause, mock_pause};
static const osvgpu_rpc_wait_ops osvgpu_wddm_rpc_reply_ops = {
    mock_elapsed, mock_replied, mock_pause, mock_pause};

static NTSTATUS osvgpu_wddm_ack_rpc_reply(osvgpu_wddm_adapter *adapter, ULONG put)
{
    (void)adapter; (void)put;
    return acks ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}
"""

adapter_type = r"""
static int rpc_thread;
#define PsGetCurrentThread() (&rpc_thread)
struct osvgpu_wddm_adapter {
    void *capture_rpc_thread;
    osvgpu_capture_probe_result *capture_result;
    int rpc_mutex, escape_mutex, other_mutex;
    osvgpu_wddm_rpc_failure rpc_failure;
    volatile BOOLEAN rpc_failure_waiting;
    BOOLEAN rpc_poisoned;
    void *message_page, *send_page, *recv_page, *bar0;
    SIZE_T bar0_length;
    ULONG rpc_latency_buckets[OSVGPU_RPC_LATENCY_BUCKETS];
    ULONG rpc_latency_max_us;
    ULONG ce_stage, ce_work_token;
    /* Guest info. */
    BOOLEAN message_published, guest_info_complete, rings_published;
    ULONG send_pfn, recv_pfn, pci_bar0[2];
    PHYSICAL_ADDRESS bar0_physical;
    /* The copy-engine transfer. */
    UCHAR *ce_userd_page, *ce_gpfifo_page, *ce_push_page, *system_memory_page,
        *destination_page;
    ULONGLONG system_gpu_va, destination_gpu_va;
    BOOLEAN copy_complete;
};
"""

# The record's type comes from the miniport, so the mock that keeps it follows it.
mocks = r"""
static unsigned records, refusals, tokens_traced;
static osvgpu_wddm_rpc_failure last;
static osvgpu_wddm_ce_token_refusal last_refusal;
static NTSTATUS ZwCreateKey(HANDLE *key, ULONG access, OBJECT_ATTRIBUTES *attributes,
    ULONG index, void *class, ULONG options, ULONG *disposition)
{
    (void)access; (void)attributes; (void)index; (void)class; (void)options;
    (void)disposition;
    assert(KeGetCurrentIrql() == PASSIVE_LEVEL);
    *key = &records;
    return STATUS_SUCCESS;
}
static void ZwClose(HANDLE key) { assert(key == &records); }
static NTSTATUS ZwSetValueKey(HANDLE key, UNICODE_STRING *value, ULONG title,
    ULONG type, void *data, ULONG bytes)
{
    const wchar_t *name = value->name;
    assert(key == &records && !title && type == REG_BINARY);
    /* Registry I/O is for PASSIVE_LEVEL only. */
    assert(KeGetCurrentIrql() == PASSIVE_LEVEL);
    if (!wcscmp(name, L"CeTokenRefusalTrace")) {
        assert(bytes == sizeof(last_refusal));
        memcpy(&last_refusal, data, sizeof(last_refusal));
        ++refusals;
        return STATUS_SUCCESS;
    }
    assert(!wcscmp(name, L"RpcFailureTrace") && bytes == sizeof(last));
    memcpy(&last, data, sizeof(last));
    ++records;
    return STATUS_SUCCESS;
}
static void osvgpu_wddm_record_qword(PWSTR name, ULONGLONG value)
{
    assert(!mutex_depth);
    (void)value;
    if (!wcscmp(name, L"CeWorkTokenTrace"))
        ++tokens_traced;
}
"""

site_mocks = r"""
static ULONG next_sequence;
static ULONG osvgpu_wddm_next_rpc_sequence(osvgpu_wddm_adapter *adapter)
{
    (void)adapter;
    return ++next_sequence;
}
/* Guest info's wait: the host answers during the first sleep. */
static int delay_status, guest_answers;
static ULONG guest_reply[8];
static int copy_completes;
static UCHAR *copy_semaphore, *copy_destination;
static const void *copy_expected;
static ULONG copy_bytes;
static NTSTATUS KeDelayExecutionThread(int mode, int alertable, LARGE_INTEGER *delay)
{
    (void)mode; (void)alertable; (void)delay;
    if (delay_status) return delay_status;
    if (guest_answers) memcpy(message, guest_reply, sizeof(guest_reply));
    if (copy_completes) {
        *(ULONG *)copy_semaphore = OSVGPU_CE_DMA_SEMA_C;
        memcpy(copy_destination, copy_expected, copy_bytes);
    }
    return STATUS_SUCCESS;
}
static void osvgpu_wddm_record_rpc_trace(ULONG result, ULONG put, ULONG get,
                                         const ULONG *response)
{
    assert(!mutex_depth);
    (void)result; (void)put; (void)get; (void)response;
}
static void osvgpu_wddm_record_copy_trace(const void *expected, const void *actual,
                                          ULONG semaphore, NTSTATUS status)
{
    (void)expected; (void)actual; (void)semaphore; (void)status;
}
/* Freeing the alias: the host refuses, succeeds, or the exchange itself fails
 * and poisons the channel with a record of its own. */
static int free_outcome, frees;
static NTSTATUS osvgpu_wddm_free_rm_object(osvgpu_wddm_adapter *adapter,
                                           ULONG parent, ULONG handle)
{
    (void)parent; (void)handle;
    ++frees;
    if (free_outcome == 2) {
        adapter->rpc_poisoned = TRUE;
        return STATUS_DEVICE_PROTOCOL_ERROR;
    }
    return free_outcome ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS;
}
"""

# StartDevice's token step, in a function of its own.
step = ("static NTSTATUS ce_token_step(osvgpu_wddm_adapter *adapter)\n{\n"
        "    osvgpu_work_token token = {0};\n    NTSTATUS status;\n\n" + token_step +
        "    return STATUS_SUCCESS;\n}\n")

driver = r"""
static osvgpu_wddm_adapter adapter;
static void reset(void)
{
    memset(&adapter, 0, sizeof(adapter));
    memset(message, 0, sizeof(message));
    memset(send_ring, 0, sizeof(send_ring));
    adapter.message_page = message;
    adapter.send_page = send_ring;
    adapter.recv_page = recv_ring;
    adapter.bar0 = bar;
    adapter.bar0_length = sizeof(bar);
    page_address.QuadPart = 0x12345000;
    consumes = replies = acks = 1;
    reply_result = 0;
    reply_token = 0;
    osvgpu_wddm_start_attempt_id = 3;
    system_time = 1000;
    refusals = tokens_traced = 0;
    memset(&last_refusal, 0, sizeof(last_refusal));
    reply_sequence = 21;
    sent_function = 76; sent_length = 48; sent_sequence = 21;
    clock_us = 0;
    records = 0;
    echo = calls = silent_from = 0;
    memset(&last, 0, sizeof(last));
}
static NTSTATUS exchange(void)
{
    const NTSTATUS status = osvgpu_wddm_rpc_exchange(&adapter, sent_function,
        sent_length, sent_sequence);
    assert(!mutex_depth);
    return status;
}
static void poisoned_once(ULONG step)
{
    assert(exchange() == STATUS_DEVICE_PROTOCOL_ERROR);
    assert(adapter.rpc_poisoned && records == 1 && !adapter.rpc_failure_waiting);
    assert(last.version == 2 && last.step == step && last.function == 76 &&
        last.length == 48 && last.sequence == 21);
    /* The record names the start that wrote it, and when. */
    assert(last.start_attempt == 3 && last.time_100ns == 1000 && !last.reserved);
    /* A poisoned channel refuses without another record. */
    assert(exchange() == STATUS_DEVICE_PROTOCOL_ERROR && records == 1);
}

/* One record from outside the exchange, naming what failed. */
static void recorded(ULONG step, ULONG function, ULONG length, ULONG sequence)
{
    assert(!mutex_depth && adapter.rpc_poisoned && records == 1 &&
        !adapter.rpc_failure_waiting);
    assert(last.version == 2 && last.step == step && last.function == function &&
        last.length == length && last.sequence == sequence && !last.waited_us);
    assert(last.start_attempt == 3 && last.time_100ns == 1000 && !last.reserved);
}

static UCHAR userd[4096], gpfifo[4096], push[4096], system_page[4096],
    destination[4096];
/* A BAR that reaches the usermode doorbell. */
static ULONG doorbell_bar[OSVGPU_USERMODE_DOORBELL / 4u + 1u];

static void reset_sites(void)
{
    reset();
    echo = 1; calls = 0; silent_from = 0;
    memset(results, 0, sizeof(results));
    reply_va = 0x123400000ull;
    next_sequence = 40;
    delay_status = guest_answers = copy_completes = free_outcome = frees = 0;
}

/* Guest info: the channel is latched as poisoned from the publication until a
 * valid reply is acknowledged. */
static NTSTATUS guest_info(void)
{
    adapter.send_pfn = 0x111; adapter.recv_pfn = 0x222;
    const NTSTATUS status = osvgpu_wddm_rpc_guest_info(&adapter);
    assert(!mutex_depth);
    return status;
}
static void answer_guest_info(ULONG sequence)
{
    const ULONG words[8] = {OSVGPU_RPC_VERSION_V03_00, OSVGPU_RPC_SIGNATURE,
        OSVGPU_GUEST_INFO_MESSAGE, OSVGPU_FN_SET_GUEST_SYSTEM_INFO, 0, 0, sequence, 0};
    memcpy(guest_reply, words, sizeof(words));
    guest_answers = 1;
}
static void bootstrap_failed(ULONG step, NTSTATUS want)
{
    assert(guest_info() == want);
    recorded(step, OSVGPU_FN_SET_GUEST_SYSTEM_INFO, OSVGPU_GUEST_INFO_MESSAGE, 1);
    assert(adapter.message_published && !adapter.guest_info_complete);
    /* The latch holds, and a later start adds no record. */
    assert(guest_info() == STATUS_IO_TIMEOUT && records == 1);
}
static void check_guest_info(void)
{
    reset_sites(); answer_guest_info(1);
    assert(guest_info() == STATUS_SUCCESS && !records && !adapter.rpc_poisoned);

    /* Before the message is published nothing is latched or recorded. */
    reset_sites(); adapter.bar0 = NULL;
    assert(guest_info() == STATUS_DEVICE_NOT_READY && !records && !adapter.rpc_poisoned);

    /* A doorbell store past the BAR, with the rings set up before. */
    reset_sites(); adapter.rings_published = TRUE; adapter.bar0_length = 4;
    bootstrap_failed(OSVGPU_RPC_POISONED_BOOTSTRAP_SEND, STATUS_DATA_ERROR);
    reset_sites(); delay_status = STATUS_UNSUCCESSFUL;
    bootstrap_failed(OSVGPU_RPC_POISONED_BOOTSTRAP_SEND, STATUS_UNSUCCESSFUL);
    reset_sites();
    bootstrap_failed(OSVGPU_RPC_POISONED_BOOTSTRAP_NO_REPLY, STATUS_IO_TIMEOUT);
    reset_sites(); answer_guest_info(2);
    bootstrap_failed(OSVGPU_RPC_POISONED_BOOTSTRAP_REPLY, STATUS_DEVICE_PROTOCOL_ERROR);
    assert(last.reply[6] == 2);
    reset_sites(); answer_guest_info(1); acks = 0;
    bootstrap_failed(OSVGPU_RPC_POISONED_BOOTSTRAP_ACK, STATUS_UNSUCCESSFUL);
}

static NTSTATUS dynamic_map(ULONG memory, ULONGLONG *va)
{
    const NTSTATUS status = osvgpu_wddm_map_dynamic_system_page(&adapter, memory,
        0xcafe0001u, va);
    assert(!mutex_depth);
    return status;
}
static void check_dynamic_map(void)
{
    ULONGLONG va = 0;

    reset_sites();
    assert(dynamic_map(0xbeef0001u, &va) == STATUS_SUCCESS && va == reply_va &&
        !records && !adapter.rpc_poisoned && calls == 2);

    /* A refused allocation poisons nothing. */
    reset_sites(); results[0] = 0x1a;
    assert(dynamic_map(0xbeef0001u, &va) == STATUS_UNSUCCESSFUL && !records &&
        !adapter.rpc_poisoned);

    reset_sites(); reply_va = 0x123400800ull;
    assert(dynamic_map(0xbeef0001u, &va) == STATUS_DEVICE_PROTOCOL_ERROR);
    recorded(OSVGPU_RPC_POISONED_MAP_ADDRESS, OSVGPU_FN_ALLOC_VIRTMEM,
        OSVGPU_VIRTMEM_MESSAGE, 41);

    reset_sites();
    assert(dynamic_map(0, &va) == STATUS_DATA_ERROR);
    recorded(OSVGPU_RPC_POISONED_MAP_ENCODE, OSVGPU_FN_MAP_MEMORY_DMA,
        OSVGPU_MAP_DMA_MESSAGE, 42);

    /* The host refuses the map: the record carries its reply. */
    reset_sites(); results[1] = 0x1f;
    assert(dynamic_map(0xbeef0001u, &va) == STATUS_UNSUCCESSFUL);
    recorded(OSVGPU_RPC_POISONED_MAP_FAILED, OSVGPU_FN_MAP_MEMORY_DMA,
        OSVGPU_MAP_DMA_MESSAGE, 42);
    assert(last.reply[3] == OSVGPU_FN_MAP_MEMORY_DMA && last.reply[4] == 0x1f &&
        last.reply[6] == 42);

    /* The map's exchange fails by itself: its record is the one kept. */
    reset_sites(); silent_from = 2;
    assert(dynamic_map(0xbeef0001u, &va) == STATUS_DEVICE_PROTOCOL_ERROR);
    assert(adapter.rpc_poisoned && records == 1 &&
        last.step == OSVGPU_RPC_FAILED_NO_REPLY && last.sequence == 42);
}

static NTSTATUS alias_map(ULONGLONG *va)
{
    const NTSTATUS status = osvgpu_wddm_map_compute_alias(&adapter,
        OSVGPU_COMPUTE_PROCESS_HANDLE_BASE | 1u, 0xbeef0002u,
        OSVGPU_COMPUTE_PROCESS_HANDLE_BASE | 2u, 4096, va);
    assert(!mutex_depth);
    return status;
}
static void check_alias_free(void)
{
    ULONGLONG va = 0;

    reset_sites();
    assert(alias_map(&va) == STATUS_SUCCESS && va == reply_va && !frees && !records);

    /* A refused map whose alias is freed again leaves the channel usable. */
    reset_sites(); results[1] = 0x1f;
    assert(alias_map(&va) == STATUS_UNSUCCESSFUL && frees == 1 && !records &&
        !adapter.rpc_poisoned);

    reset_sites(); results[1] = 0x1f; free_outcome = 1;
    assert(alias_map(&va) == STATUS_UNSUCCESSFUL && frees == 1);
    recorded(OSVGPU_RPC_POISONED_ALIAS_FREE, OSVGPU_FN_FREE, 0, 0);

    /* The free's exchange poisoned the channel: nothing replaces its record. */
    reset_sites(); results[1] = 0x1f; free_outcome = 2;
    assert(alias_map(&va) == STATUS_UNSUCCESSFUL && frees == 1 &&
        adapter.rpc_poisoned && !records);
}

static NTSTATUS copy(void)
{
    static const ULONG expected[4] = {1, 2, 3, 4};
    ULONG output[4];

    memset(userd, 0, sizeof(userd));
    memset(push, 0, sizeof(push));
    adapter.bar0 = doorbell_bar; adapter.bar0_length = sizeof(doorbell_bar);
    adapter.ce_stage = 10; adapter.ce_work_token = 24;
    adapter.ce_userd_page = userd; adapter.ce_gpfifo_page = gpfifo;
    adapter.ce_push_page = push; adapter.system_memory_page = system_page;
    adapter.destination_page = destination;
    adapter.system_gpu_va = 0x100000000ull;
    adapter.destination_gpu_va = 0x100001000ull;
    copy_semaphore = push + OSVGPU_CE_DMA_SEMA_CPU;
    copy_destination = destination;
    copy_expected = expected;
    copy_bytes = sizeof(expected);
    const NTSTATUS status = osvgpu_wddm_run_copy_locked(&adapter,
        adapter.system_gpu_va, expected, output, sizeof(expected));
    assert(!mutex_depth);
    return status;
}
static void check_copy(void)
{
    reset_sites(); copy_completes = 1;
    assert(copy() == STATUS_SUCCESS && adapter.copy_complete && !records &&
        !adapter.rpc_poisoned);

    reset_sites();
    assert(copy() == STATUS_IO_TIMEOUT && !adapter.copy_complete);
    recorded(OSVGPU_RPC_POISONED_COPY, 0, 0, 0);
}

/* As Render, Escape, context creation and engine reset call: under
 * escape_mutex, where the registry takes nothing. */
static void hold_escape(void) { ExAcquireFastMutex(&adapter.escape_mutex); }
static void drop_escape(void) { osvgpu_wddm_escape_unlock(&adapter); }
/* A later hold of the mutex has nothing left to write. */
static void nothing_more(unsigned written)
{
    hold_escape(); drop_escape();
    assert(records == written && !adapter.rpc_failure_waiting && !mutex_depth);
}
static NTSTATUS held_exchange(void)
{
    const NTSTATUS status = osvgpu_wddm_rpc_exchange(&adapter, sent_function,
        sent_length, sent_sequence);
    assert(adapter.escape_mutex && !adapter.rpc_mutex);
    return status;
}
static void recorded_after_unlock(ULONG step)
{
    assert(held_exchange() == STATUS_DEVICE_PROTOCOL_ERROR);
    assert(adapter.rpc_poisoned && !records && adapter.rpc_failure_waiting);
    /* A poisoned channel refuses, and the waiting record stays as it is. */
    assert(held_exchange() == STATUS_DEVICE_PROTOCOL_ERROR && !records);
    /* What is written is the channel as it was at the failure. */
    system_time = 5000; osvgpu_wddm_start_attempt_id = 9;
    memset(message, 0xa5, sizeof(message));
    send_ring[2] = send_ring[3] = 0x70;
    drop_escape();
    assert(records == 1 && last.version == 2 && last.step == step &&
        last.function == 76 && last.length == 48 && last.sequence == 21 &&
        last.start_attempt == 3 && last.time_100ns == 1000 &&
        last.reply[3] != 0xa5a5a5a5u && last.send_put != 0x70);
    nothing_more(1);
}
static void check_under_escape_mutex(void)
{
    ULONGLONG va = 0;

    /* Nothing failed: nothing is written. */
    reset(); hold_escape();
    assert(held_exchange() == STATUS_SUCCESS);
    drop_escape();
    assert(!records && !adapter.rpc_failure_waiting);

    /* Each step of the exchange. */
    reset(); page_address.QuadPart = -1; hold_escape();
    recorded_after_unlock(OSVGPU_RPC_FAILED_DESCRIPTOR);
    reset(); consumes = 0; hold_escape();
    recorded_after_unlock(OSVGPU_RPC_FAILED_NOT_CONSUMED);
    reset(); send_ring[2] = 8; hold_escape();
    recorded_after_unlock(OSVGPU_RPC_FAILED_SEND_RING);
    assert(last.send_put == 8 && !last.send_get);
    reset(); adapter.bar0_length = 4; hold_escape();
    recorded_after_unlock(OSVGPU_RPC_FAILED_STORES);
    reset(); replies = 0; hold_escape();
    recorded_after_unlock(OSVGPU_RPC_FAILED_NO_REPLY);
    assert(last.waited_us >= OSVGPU_RPC_TIMEOUT_US);
    reset(); reply_sequence = 20; hold_escape();
    recorded_after_unlock(OSVGPU_RPC_FAILED_REPLY_HEADER);
    assert(last.reply[6] == 20 && last.reply[15] == 15);
    reset(); acks = 0; hold_escape();
    recorded_after_unlock(OSVGPU_RPC_FAILED_ACK);
    assert(last.reply[6] == 21 && last.reply[11] == 11);

    /* The poisonings outside the exchange. */
    reset_sites(); reply_va = 0x123400800ull; hold_escape();
    assert(osvgpu_wddm_map_dynamic_system_page(&adapter, 0xbeef0001u,
        0xcafe0001u, &va) == STATUS_DEVICE_PROTOCOL_ERROR && !records);
    drop_escape();
    recorded(OSVGPU_RPC_POISONED_MAP_ADDRESS, OSVGPU_FN_ALLOC_VIRTMEM,
        OSVGPU_VIRTMEM_MESSAGE, 41);
    nothing_more(1);

    reset_sites(); results[1] = 0x1f; free_outcome = 1; hold_escape();
    assert(osvgpu_wddm_map_compute_alias(&adapter,
        OSVGPU_COMPUTE_PROCESS_HANDLE_BASE | 1u, 0xbeef0002u,
        OSVGPU_COMPUTE_PROCESS_HANDLE_BASE | 2u, 4096, &va) ==
        STATUS_UNSUCCESSFUL && frees == 1 && !records);
    drop_escape();
    recorded(OSVGPU_RPC_POISONED_ALIAS_FREE, OSVGPU_FN_FREE, 0, 0);
    nothing_more(1);

    /* An exchange's record is not replaced by a later poisoning. */
    reset_sites(); silent_from = 2; hold_escape();
    assert(osvgpu_wddm_map_dynamic_system_page(&adapter, 0xbeef0001u,
        0xcafe0001u, &va) == STATUS_DEVICE_PROTOCOL_ERROR);
    osvgpu_wddm_poison_rpc(&adapter, OSVGPU_RPC_POISONED_COPY, 0, 0, 0);
    assert(!records);
    drop_escape();
    assert(records == 1 && last.step == OSVGPU_RPC_FAILED_NO_REPLY &&
        last.sequence == 42);

    /* Released while another fast mutex keeps the IRQL up: the record stays
     * for the next release that reaches PASSIVE_LEVEL. */
    reset(); replies = 0;
    ExAcquireFastMutex(&adapter.other_mutex);
    hold_escape();
    assert(held_exchange() == STATUS_DEVICE_PROTOCOL_ERROR);
    drop_escape();
    assert(!records && adapter.rpc_failure_waiting);
    ExReleaseFastMutex(&adapter.other_mutex);
    hold_escape(); drop_escape();
    assert(records == 1 && last.step == OSVGPU_RPC_FAILED_NO_REPLY);
    nothing_more(1);
}

static void check_capture_reply(void)
{
    osvgpu_capture_probe_result result;
    for (unsigned scenario = 0; scenario < 5; ++scenario) {
        reset();
        memset(&result, 0, sizeof(result));
        adapter.capture_result = &result;
        adapter.capture_rpc_thread = scenario == 4 ? NULL : PsGetCurrentThread();
        reply_result = 0x1a;
        if (scenario == 1) replies = 0;
        if (scenario == 2) reply_sequence += 1;
        if (scenario == 3) acks = 0;
        assert(exchange() == (scenario >= 1 && scenario <= 3 ?
            STATUS_DEVICE_PROTOCOL_ERROR : STATUS_UNSUCCESSFUL));
        if (scenario == 4) {
            assert(!result.rpc_count);
            continue;
        }
        assert(result.rpc_count == 1 && result.rpc[0].function == sent_function &&
            result.rpc[0].sequence == sent_sequence);
        assert(result.rpc[0].failure_step == (scenario == 1 ? OSVGPU_RPC_FAILED_NO_REPLY :
            scenario == 2 ? OSVGPU_RPC_FAILED_REPLY_HEADER :
            scenario == 3 ? OSVGPU_RPC_FAILED_ACK : 0));
        assert(result.rpc[0].sampled == (scenario != 1));
        assert(result.rpc[0].header[4] == (scenario == 1 ? 0 : reply_result));
        if (result.rpc[0].sampled)
            assert(result.rpc[0].header[6] == reply_sequence);
    }
    puts("Capture RPC receipt: raw refusal, missing/malformed/unacknowledged reply and thread isolation passed");
}

int main(void)
{
    check_capture_reply();
    reset();
    assert(exchange() == STATUS_SUCCESS && !records && !adapter.rpc_poisoned);

    reset(); reply_result = 0x1a;
    assert(exchange() == STATUS_UNSUCCESSFUL && !records && !adapter.rpc_poisoned);

    /* After Stop the BAR is unmapped: nothing is written, and no failure. */
    reset(); adapter.bar0 = NULL; adapter.bar0_length = 0;
    assert(exchange() == STATUS_DEVICE_NOT_READY && !records && !adapter.rpc_poisoned);
    for (size_t i = 0; i < RTL_NUMBER_OF(send_ring); ++i)
        assert(!send_ring[i]);

    reset(); page_address.QuadPart = -1;
    poisoned_once(OSVGPU_RPC_FAILED_DESCRIPTOR);

    reset(); consumes = 0;
    poisoned_once(OSVGPU_RPC_FAILED_NOT_CONSUMED);

    reset(); send_ring[2] = 8; send_ring[3] = 0;
    poisoned_once(OSVGPU_RPC_FAILED_SEND_RING);
    assert(last.send_put == 8 && last.send_get == 0);

    reset(); adapter.bar0_length = 4;
    poisoned_once(OSVGPU_RPC_FAILED_STORES);

    reset(); replies = 0;
    poisoned_once(OSVGPU_RPC_FAILED_NO_REPLY);
    assert(last.waited_us >= OSVGPU_RPC_TIMEOUT_US);

    reset(); reply_sequence = 20;
    poisoned_once(OSVGPU_RPC_FAILED_REPLY_HEADER);
    assert(last.reply[3] == 76 && last.reply[6] == 20 && last.reply[9] == 0xc0de0001u &&
        last.reply[15] == 15);

    reset(); acks = 0;
    poisoned_once(OSVGPU_RPC_FAILED_ACK);
    assert(last.reply[6] == 21 && last.reply[11] == 11);

    /* Another start's failure carries its own attempt and time. */
    reset(); replies = 0; osvgpu_wddm_start_attempt_id = 4; system_time = 2000;
    assert(exchange() == STATUS_DEVICE_PROTOCOL_ERROR && records == 1);
    assert(last.start_attempt == 4 && last.time_100ns == 2000);

    /* The copy channel's token step: a token of 0 or above 255 is refused and
     * recorded; the exchange itself succeeded, so the channel is not poisoned. */
    static const ULONG refused[] = {0, 0x100};
    for (size_t i = 0; i < RTL_NUMBER_OF(refused); ++i) {
        reset(); adapter.ce_stage = 6; reply_token = refused[i];
        sent_function = OSVGPU_FN_CTRL_GET_WORK_SUBMIT_TOKEN;
        sent_length = OSVGPU_TOKEN_MESSAGE;
        osvgpu_wddm_start_attempt_id = 5 + (LONG)i; system_time = 3000 + (int64_t)i;
        assert(ce_token_step(&adapter) == STATUS_DEVICE_PROTOCOL_ERROR);
        assert(refusals == 1 && tokens_traced == 1 && !records && !adapter.rpc_poisoned &&
            adapter.ce_stage == 6 && !adapter.ce_work_token);
        assert(last_refusal.version == 2 && last_refusal.start_attempt == 5 + i &&
            last_refusal.time_100ns == 3000 + i);
        /* The reply's first 64 bytes, at the offsets the first version had. */
        assert(last_refusal.reply[3] == OSVGPU_FN_CTRL_GET_WORK_SUBMIT_TOKEN &&
            last_refusal.reply[6] == 21 && last_refusal.reply[10] == refused[i] &&
            last_refusal.reply[15] == 15);
    }
    /* A usable token writes no record and moves on. */
    reset(); adapter.ce_stage = 6; reply_token = 24;
    sent_function = OSVGPU_FN_CTRL_GET_WORK_SUBMIT_TOKEN;
    sent_length = OSVGPU_TOKEN_MESSAGE;
    assert(ce_token_step(&adapter) == STATUS_SUCCESS);
    assert(!refusals && !records && tokens_traced == 1 && adapter.ce_stage == 7 &&
        adapter.ce_work_token == 24);

    check_guest_info();
    check_dynamic_map();
    check_alias_free();
    check_copy();
    check_under_escape_mutex();

    puts("RPC failure record: all steps, no record on success or host refusal; "
         "token refusal record; both name their start; guest info, dynamic map, "
         "alias free and copy record their own steps, and keep an earlier record; "
         "under escape_mutex the record is written after the release");
    return 0;
}
"""

source = "\n".join([fixture, defines, types, adapter_type, mocks, writer, site_mocks,
                    stamp, refusal, helpers, function("osvgpu_wddm_capture_rpc_note"), body, after, sites, step, driver])
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory) / "rpc_failure.c"
    binary = Path(directory) / "rpc_failure"
    path.write_text(source)
    subprocess.run([*shlex.split(os.environ.get("CC", "cc")), "-std=gnu11", "-Wall", "-Werror",
                    "-Wno-unused-function", "-I", str(ROOT / "include"), str(path),
                    str(ROOT / "src/wire.c"), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
