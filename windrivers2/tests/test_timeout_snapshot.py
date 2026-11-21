#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise the actual timeout branch and workers with offline kernel stubs."""

import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile


SOURCE = Path(__file__).resolve().parents[1] / "src/kmd/wddm.c"


def fixture(source):
    snapshot = re.search(
        r"^typedef struct \{[^{}]*^\} osvgpu_wddm_timeout_snapshot;$",
        source, re.M,
    )
    assert snapshot is not None, "timeout snapshot declaration not found"
    layout = snapshot[0] + "\n"
    adapter = source.split("typedef struct osvgpu_wddm_adapter {", 1)[1].split(
        "} osvgpu_wddm_adapter;", 1
    )[0]
    scalars = re.findall(
        r"^    (?:volatile )?(?:LONG64|LONG|ULONG|BOOLEAN|PIO_WORKITEM|"
        r"osvgpu_wddm_timeout_snapshot|osvgpu_wddm_completion_state) (?:graphics_|preempt_|submit_)[^;]+;",
        adapter,
        re.M,
    )
    state = re.search(
        r"^typedef enum osvgpu_wddm_completion_state \{[^{}]*"
        r"^\} osvgpu_wddm_completion_state;$", source, re.M,
    )
    assert state is not None, "completion state declaration not found"
    binary_writer = source.index("static void osvgpu_wddm_record_binary")
    workers_start = source.index(
        "static VOID osvgpu_wddm_graphics_snapshot_worker(", binary_writer
    )
    workers_end = source.index("static void osvgpu_wddm_record_qai", workers_start)
    workers = source[workers_start:workers_end]
    markers = source.split("typedef struct osvgpu_wddm_completion_markers", 1)[1].split(
        "/* Caller holds graphics_submit_lock", 1
    )[0]
    terminal = source.split("    if (polls >= 5000) {", 1)[1].split(
        "\n    (void)ExSetTimer(timer, -10000, 0, NULL);", 1
    )[0]

    for name in ("stop_device", "remove_device"):
        path = source.split(f"static NTSTATUS NTAPI osvgpu_wddm_{name}(", 1)[1]
        path = path.split("\n}", 1)[0]
        assert (path.index("osvgpu_wddm_stop_graphics_completion(adapter)")
                < path.index("osvgpu_wddm_wait_graphics_snapshot_workers(adapter)")
                < path.index("osvgpu_wddm_unmap_bar(adapter)"))
        if name == "remove_device":
            assert (path.index("osvgpu_wddm_unmap_bar(adapter)")
                    < path.index("IoFreeWorkItem(adapter->graphics_timeout_work_item)")
                    < path.index("ExFreePoolWithTag(adapter"))

    return r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>

typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
typedef int32_t LONG;
typedef int64_t LONG64;
typedef int BOOLEAN;
typedef void VOID, *PVOID, *PDEVICE_OBJECT;
typedef struct { LONG64 QuadPart; } LARGE_INTEGER;
typedef struct {
    VOID (*callback)(PDEVICE_OBJECT, PVOID);
    PVOID context;
} WORK_ITEM, *PIO_WORKITEM;
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define InterlockedExchange(field, value) (*(field) = (value))
#define InterlockedIncrement(field) (++*(field))
#define InterlockedCompareExchange(field, value, expected) (*(field))
#define InterlockedCompareExchange64 InterlockedCompareExchange
#define KeQueryInterruptTimePrecise(qpc) (*(qpc) = 0, UINT64_C(987654321))
#define DelayedWorkQueue 1
#define KernelMode 0
#define FALSE 0
""" + layout + state[0] + "\n" + "typedef struct osvgpu_wddm_completion_markers" + markers + "typedef struct {\n" + "\n".join(scalars) + r"""
} osvgpu_wddm_adapter;

static osvgpu_wddm_adapter adapter;
static unsigned samples, sleeps, writes, drains;
static int locked, timing;
static osvgpu_wddm_timeout_snapshot written;

static void terminal_poll(osvgpu_wddm_adapter *adapter);

static void IoQueueWorkItem(PIO_WORKITEM item,
    VOID (*callback)(PDEVICE_OBJECT, PVOID), int queue, PVOID context)
{
    assert(queue == DelayedWorkQueue && item->callback == NULL);
    item->callback = callback;
    item->context = context;
}

static void run_work(PIO_WORKITEM item)
{
    VOID (*callback)(PDEVICE_OBJECT, PVOID) = item->callback;
    assert(callback != NULL);
    item->callback = NULL;
    callback(NULL, item->context);
}

static void KeDelayExecutionThread(int mode, int alertable, LARGE_INTEGER *delay)
{
    assert(mode == KernelMode && !alertable);
    if (delay->QuadPart == -10000) {
        assert(adapter.graphics_timeout_work_pending && !locked);
        ++drains;
        run_work(adapter.graphics_timeout_work_item);
    } else {
        assert(delay->QuadPart == -1000000);
        ++sleeps;
    }
}

static void KeReleaseSpinLock(int *lock, int old_irql)
{
    assert(*lock == 1 && old_irql == 0);
    *lock = 0;
}

static void osvgpu_wddm_record_qword(const wchar_t *name, ULONGLONG value)
{
    if (!wcscmp(name, L"WddmAsyncSnapshotCompletionSuccessCountTrace") &&
        samples == 49 && timing == 0)
        terminal_poll(&adapter);
    if (!wcscmp(name, L"WddmAsyncSnapshotCompletionTimeoutCountTrace")) {
        ++samples;
        assert(value == (samples == 50 && timing == 0 ? 1u : 0u));
        if (samples == 50 && timing == 1)
            terminal_poll(&adapter);
    }
}

static void osvgpu_wddm_record_binary(const wchar_t *name, const void *data,
                                      ULONG size)
{
    assert(!locked && adapter.graphics_timeout_work_pending);
    assert(!wcscmp(name, L"WddmAsyncTerminalTimeoutTrace") && size == 64);
    written = *(const osvgpu_wddm_timeout_snapshot *)data;
    ++writes;
}
""" + workers + r"""
static void terminal_poll(osvgpu_wddm_adapter *adapter)
{
    int old_irql = 0;
    ULONG polls = 5000;
    BOOLEAN markers_matched = FALSE;
    /* A hardware timeout must leave the timer disarmed. */
    #define ExSetTimer(timer, due, period, params) (assert(0))

    osvgpu_wddm_completion_markers markers = {
        .semaphore = 0xfeed, .gp_get = 10, .expected_gpget = 12,
    };
    locked = 1;
    if (polls >= 5000) {
""" + terminal.replace("&adapter->graphics_submit_lock", "&locked") + r"""
    assert(0);
}

int main(void)
{
    for (timing = 0; timing != 3; ++timing) {
        WORK_ITEM observer_item = {0}, timeout_item = {0};
        adapter = (osvgpu_wddm_adapter){0};
        adapter.graphics_snapshot_work_item = &observer_item;
        adapter.graphics_timeout_work_item = &timeout_item;
        samples = sleeps = writes = drains = 0;
        adapter.graphics_submit_active = 1;
        adapter.graphics_queue_count = 3;
        adapter.graphics_queue_high_water = 7;
        adapter.graphics_pending_fence_id = UINT64_C(0x100000007);
        adapter.graphics_completed_fence_id = UINT64_C(0x100000006);
        adapter.graphics_last_submit_status = 42;

        osvgpu_wddm_queue_graphics_snapshot(&adapter);
        run_work(adapter.graphics_snapshot_work_item);
        if (timing == 2)
            terminal_poll(&adapter);
        assert(!locked && samples == 50 && sleeps == 50);
        assert(!adapter.graphics_snapshot_work_queued);
        assert(adapter.graphics_snapshot_work_item->callback == NULL);
        assert(adapter.graphics_timeout_work_pending && writes == 0);
        assert(adapter.graphics_submit_active == 1);
        assert(adapter.graphics_queue_count == 3);
        assert(adapter.graphics_completion_timeout_count == 1);
        assert(adapter.graphics_completion_state == OSVGPU_COMPLETION_HARDWARE_TIMEOUT);

        /* Simulate stop changing live state before draining the queued write. */
        adapter.graphics_submit_active = 0;
        adapter.graphics_queue_count = 0;
        adapter.graphics_pending_fence_id = 0;
        osvgpu_wddm_wait_graphics_snapshot_workers(&adapter);
        assert(!adapter.graphics_timeout_work_pending && writes == 1);
        assert(adapter.graphics_timeout_work_item->callback == NULL);
        assert(sleeps == 50 && drains == 1);
        assert(written.version == 1 && written.timeout_count == 1);
        assert(written.interrupt_time_100ns == UINT64_C(987654321));
        assert(written.pending_fence == UINT64_C(0x100000007));
        assert(written.completed_fence == UINT64_C(0x100000006));
        assert(written.poll_count == 5000 && written.semaphore == 0xfeed);
        assert(written.gpget == 10 && written.expected_gpget == 12);
        assert(written.queue_depth == 3 && written.queue_high_water == 7);
        assert(written.submit_active == 1 && written.last_submit_status == 42);
        puts((const char *[]){"before final read", "after final read",
                               "after observer drains"}[timing]);
    }
}
"""


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "timeout.c"
        path.write_text(fixture(SOURCE.read_text()))
        binary = path.with_suffix("")
        compiler = shlex.split(os.environ.get("CC", "cc"))
        subprocess.run(compiler + ["-std=c11", "-Wall", "-Wextra", "-Werror",
                                   str(path), "-o", str(binary)], check=True)
        subprocess.run([binary], check=True)
