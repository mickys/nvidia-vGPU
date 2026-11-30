#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the miniport's RPC exchange against a mock host and check the failure
record (card #159): one record for the exchange that poisons the channel, with
the step it failed at, written only once rpc_mutex is released; none for a reply
that succeeds or that the host refuses. With the BAR unmapped it writes
nothing (card #174). The copy channel's token step of StartDevice runs on the
same exchange, for the record of a refused token. Both records name the start
that wrote them (card #203)."""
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


types = (block("typedef struct osvgpu_wddm_rpc_waiter {", "} osvgpu_wddm_rpc_waiter;") + "\n" +
         block("enum {\n    OSVGPU_RPC_FAILED_DESCRIPTOR", "} osvgpu_wddm_rpc_failure;") + "\n" +
         block("typedef struct osvgpu_wddm_ce_token_refusal {", "} osvgpu_wddm_ce_token_refusal;"))
# The stamp and the refusal record, and StartDevice's token step as it stands.
stamp = re.search(r"^static void osvgpu_wddm_failure_stamp\([^;{]*\{.*?^\}", kmd, re.M | re.S)[0]
refusal = re.search(r"^static void osvgpu_wddm_record_ce_token_refusal\([^;{]*\{.*?^\}",
                    kmd, re.M | re.S)[0]
token_step = block("    if (adapter->ce_stage == 6) {\n", "        adapter->ce_stage = 7;\n    }\n")
body = re.search(r"^static NTSTATUS osvgpu_wddm_rpc_exchange\([^;{]*\{.*?^\}",
                 kmd, re.M | re.S)[0]
local = sorted(name for name in set(re.findall(r"\b(OSVGPU_[A-Z0-9_]+)\b", body + token_step))
               if re.search(rf"^#define {name}\b", kmd, re.M))
defines = "\n".join(re.search(rf"^#define {name}\b(?:[^\n]*\\\n)*[^\n]*$", kmd, re.M)[0]
                    for name in local)

fixture = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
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
#define PAGE_SIZE 4096u
#define RTL_NUMBER_OF(a) (sizeof(a) / sizeof((a)[0]))

typedef struct osvgpu_wddm_adapter {
    int rpc_mutex;
    BOOLEAN rpc_poisoned;
    void *message_page, *send_page, *recv_page, *bar0;
    SIZE_T bar0_length;
    ULONG rpc_latency_buckets[OSVGPU_RPC_LATENCY_BUCKETS];
    ULONG rpc_latency_max_us;
    ULONG ce_stage, ce_work_token;
} osvgpu_wddm_adapter;

static ULONG message[1024], send_ring[1024], recv_ring[1024];
static ULONG bar[(OSVGPU_BAR0_RPC + 0x1000u) / 4u];
static int mutex_depth;
#define ExAcquireFastMutex(m) ((void)(m), assert(++mutex_depth == 1))
#define ExReleaseFastMutex(m) ((void)(m), assert(--mutex_depth == 0))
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
static uint64_t mock_elapsed(void *c) { (void)c; return clock_us; }
static void mock_pause(void *c, uint32_t us) { (void)c; clock_us += us; }
static int mock_consumed(void *c) { (void)c; return consumes; }
static int mock_replied(void *c)
{
    (void)c;
    if (!replies) return 0;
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

# The record's type comes from the miniport, so the mock that keeps it follows it.
mocks = r"""
static unsigned records, refusals, tokens_traced;
static osvgpu_wddm_rpc_failure last;
static osvgpu_wddm_ce_token_refusal last_refusal;
static void osvgpu_wddm_record_binary(PWSTR name, const void *data, SIZE_T bytes)
{
    /* The registry writer drops anything above PASSIVE_LEVEL. */
    assert(!mutex_depth);
    if (!wcscmp(name, L"CeTokenRefusalTrace")) {
        assert(bytes == sizeof(last_refusal));
        memcpy(&last_refusal, data, sizeof(last_refusal));
        ++refusals;
        return;
    }
    assert(!wcscmp(name, L"RpcFailureTrace") && bytes == sizeof(last));
    memcpy(&last, data, sizeof(last));
    ++records;
}
static void osvgpu_wddm_record_qword(PWSTR name, ULONGLONG value)
{
    assert(!mutex_depth && !wcscmp(name, L"CeWorkTokenTrace"));
    (void)value;
    ++tokens_traced;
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
    assert(adapter.rpc_poisoned && records == 1);
    assert(last.version == 2 && last.step == step && last.function == 76 &&
        last.length == 48 && last.sequence == 21);
    /* The record names the start that wrote it, and when. */
    assert(last.start_attempt == 3 && last.time_100ns == 1000 && !last.reserved);
    /* A poisoned channel refuses without another record. */
    assert(exchange() == STATUS_DEVICE_PROTOCOL_ERROR && records == 1);
}

int main(void)
{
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

    puts("RPC failure record: all steps, no record on success or host refusal; "
         "token refusal record; both name their start");
    return 0;
}
"""

source = "\n".join([fixture, defines, types, mocks, stamp, refusal, body, step, driver])
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory) / "rpc_failure.c"
    binary = Path(directory) / "rpc_failure"
    path.write_text(source)
    subprocess.run([*shlex.split(os.environ.get("CC", "cc")), "-std=gnu11", "-Wall", "-Werror",
                    "-Wno-unused-function", "-I", str(ROOT / "include"), str(path),
                    str(ROOT / "src/wire.c"), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
