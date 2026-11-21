#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Replay hardware fence queries, timer races and publication failures offline."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile


SOURCE = Path(__file__).resolve().parents[1] / "src/kmd/wddm.c"

STUBS = r"""
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

typedef unsigned UINT, ULONG;
typedef uint64_t ULONGLONG;
typedef int64_t LONG64;
typedef int BOOLEAN, NTSTATUS, LONG, KIRQL;
typedef unsigned char *PUCHAR;
typedef void VOID, *PEX_TIMER;
typedef struct { UINT fence_id; } osvgpu_wddm_submit_packet;
typedef void *PVOID, *HANDLE;
typedef struct { UINT NodeOrdinal, EngineOrdinal, CurrentFence; }
    QUERY_FENCE, *INOUT_PDXGKARG_QUERYCURRENTFENCE;
typedef struct {
    UINT InterruptType;
    struct { UINT SubmissionFenceId, NodeOrdinal, EngineOrdinal; } DmaCompleted;
    struct { UINT PreemptionFenceId, LastCompletedFenceId, NodeOrdinal, EngineOrdinal; } DmaPreempted;
    struct { UINT FaultedFenceId, NodeOrdinal, EngineOrdinal; NTSTATUS Status; } DmaFaulted;
} DXGKARGCB_NOTIFY_INTERRUPT_DATA;

typedef struct {
    struct {
        PVOID DeviceHandle;
        void (*DxgkCbNotifyInterrupt)(PVOID, DXGKARGCB_NOTIFY_INTERRUPT_DATA *);
        BOOLEAN (*DxgkCbQueueDpc)(PVOID);
        void (*DxgkCbNotifyDpc)(PVOID);
        NTSTATUS (*DxgkCbSynchronizeExecution)(PVOID, BOOLEAN (*)(PVOID),
                                              PVOID, UINT, BOOLEAN *);
    } dxgk;
    LONG64 graphics_completed_fence_id, graphics_last_reported_fence_id;
    LONG64 graphics_pending_fence_id, graphics_last_submit_gpu_va;
    LONG64 graphics_last_published_packet, graphics_last_completed_packet;
    int graphics_dpc_queue_status, graphics_fence_notify_status;
    int graphics_fence_notify_result, graphics_fence_query_count;
    int graphics_submit_count, graphics_last_submit_dwords;
    int graphics_last_submit_status, graphics_submit_poll_count;
    int graphics_completion_success_count, graphics_completion_timeout_count;
    int graphics_completion_last_semaphore, graphics_completion_last_gpget;
    int graphics_submit_expected_gpget, graphics_dpc_notify_count;
    int graphics_submit_active, graphics_queued_fault_fence;
    int preempt_pending, preempt_report_inflight, preempt_reports, preempt_notify_status;
    UINT preempt_fence_id;
    int graphics_queued_fault_status, graphics_queued_fault_notify;
    PEX_TIMER graphics_completion_timer;
    osvgpu_wddm_completion_state graphics_completion_state;
    uint64_t graphics_completion_generation;
    int graphics_restart_blocked;
    PVOID graphics_push_page, graphics_userd_page;
    pthread_mutex_t graphics_submit_lock;
    UINT graphics_queue_head, graphics_queue_count;
    osvgpu_wddm_submit_packet graphics_queue[2];
} osvgpu_wddm_adapter;

#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0
#define STATUS_UNSUCCESSFUL (-1)
#define STATUS_NOT_SUPPORTED (-2)
#define STATUS_INVALID_PARAMETER (-3)
#define DXGK_INTERRUPT_DMA_COMPLETED 1
#define DXGK_INTERRUPT_DMA_FAULTED 2
#define DXGK_INTERRUPT_DMA_PREEMPTED 3
#define STATUS_DEVICE_NOT_READY (-4)
#define OSVGPU_GRAPHICS_SEMA_CPU_OFF 0
#define OSVGPU_USERD_GPGET_OFF 0
#define OSVGPU_HOST_SEMA_C 0xfaceu
#define OSVGPU_WDDM_SUBMIT_QUEUE_SIZE 2
#define APIENTRY
#define NT_SUCCESS(status) ((status) >= 0)
#define InterlockedExchange(field, value) __atomic_exchange_n(field, value, __ATOMIC_SEQ_CST)
#define InterlockedExchange64 InterlockedExchange
#define InterlockedCompareExchange(field, value, expected) __atomic_load_n(field, __ATOMIC_SEQ_CST)
#define InterlockedCompareExchange64 InterlockedCompareExchange
#define InterlockedIncrement(field) __atomic_add_fetch(field, 1, __ATOMIC_SEQ_CST)
#define RtlZeroMemory(address, size) memset(address, 0, size)
#define osvgpu_wddm_record_qword(name, value) ((void)(value))

static pthread_mutex_t irq_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_barrier_t timer_waiting, resume_timer;
static _Thread_local int irql;
static int interrupts, requests, queued, drained, drain_count;
static int fail_sync, skip_sync, pause_timer, pause_query, fail_fault_sync;
static int timer_deleted;
static int next_start_calls, timer_rearms, snapshots, timeout_snapshots;
static UINT notified_fence, faulted_fence;
static int completion_before_fault;
static UINT preempted_fence, preempt_completed_fence;
static void (*before_sync)(void);
static osvgpu_wddm_adapter *preempt_race_adapter;

static void notify(PVOID device, DXGKARGCB_NOTIFY_INTERRUPT_DATA *data)
{
    assert(device == NULL && irql == 3);
    if (data->InterruptType == DXGK_INTERRUPT_DMA_FAULTED) {
        assert(data->DmaFaulted.NodeOrdinal == 0 && data->DmaFaulted.EngineOrdinal == 0);
        assert(data->DmaFaulted.Status == STATUS_UNSUCCESSFUL);
        faulted_fence = data->DmaFaulted.FaultedFenceId;
        completion_before_fault = notified_fence == 8;
    } else if (data->InterruptType == DXGK_INTERRUPT_DMA_PREEMPTED) {
        assert(data->DmaPreempted.NodeOrdinal == 0 && data->DmaPreempted.EngineOrdinal == 0);
        preempted_fence = data->DmaPreempted.PreemptionFenceId;
        preempt_completed_fence = data->DmaPreempted.LastCompletedFenceId;
    } else {
        assert(data->InterruptType == DXGK_INTERRUPT_DMA_COMPLETED);
        assert(data->DmaCompleted.NodeOrdinal == 0 && data->DmaCompleted.EngineOrdinal == 0);
        notified_fence = data->DmaCompleted.SubmissionFenceId;
    }
    ++interrupts;
}

static BOOLEAN queue_dpc(PVOID device)
{
    assert(device == NULL && (irql == 3 || (irql <= 2 && preempted_fence)) &&
           interrupts == requests + 1);
    ++requests;
    if (queued)
        return FALSE;
    queued = 1;
    return TRUE;
}

static void notify_dpc(PVOID device)
{
    assert(device == NULL && irql == 2 && queued);
    queued = 0;
    drained = interrupts;
    ++drain_count;
}

static NTSTATUS synchronize(PVOID device, BOOLEAN (*callback)(PVOID),
                            PVOID context, UINT message, BOOLEAN *result)
{
    int previous_irql = irql;
    assert(device == NULL && (irql == 0 || irql == 2) && message == 0);
    if ((irql == 2 && pause_timer) || (irql == 0 && pause_query)) {
        pthread_barrier_wait(&timer_waiting);
        pthread_barrier_wait(&resume_timer);
    }
    if (before_sync) {
        void (*hook)(void) = before_sync;
        before_sync = NULL;
        hook();
    }
    if (fail_sync || (fail_fault_sync && requests == 2))
        return STATUS_UNSUCCESSFUL;
    if (skip_sync) {
        *result = FALSE;
        return STATUS_SUCCESS;
    }
    assert(!pthread_mutex_lock(&irq_lock));
    irql = 3;
    *result = callback(context);
    irql = previous_irql;
    assert(!pthread_mutex_unlock(&irq_lock));
    return STATUS_SUCCESS;
}

static void KeAcquireSpinLock(pthread_mutex_t *lock, KIRQL *previous)
{
    assert(irql <= 2 && !pthread_mutex_lock(lock));
    *previous = irql;
    irql = 2;
}

static void KeReleaseSpinLock(pthread_mutex_t *lock, KIRQL previous)
{
    assert(irql == 2 && !pthread_mutex_unlock(lock));
    irql = previous;
}

#define KeMemoryBarrier() __atomic_thread_fence(__ATOMIC_SEQ_CST)

static void ExSetTimer(PEX_TIMER timer, int due, int period, PVOID params)
{
    assert(irql == 2 && timer && due == -10000 && period == 0 && params == NULL);
    ++timer_rearms;
}

static void ExDeleteTimer(PEX_TIMER timer, int cancel, int wait, PVOID reserved)
{
    assert(irql == 0 && timer && cancel && wait && !reserved);
    ++timer_deleted;
}

static NTSTATUS osvgpu_wddm_start_graphics_packet(
    osvgpu_wddm_adapter *adapter, const osvgpu_wddm_submit_packet *next)
{
    assert(irql == 2 && !adapter->graphics_submit_active && next->fence_id == 9);
    ++next_start_calls;
    return STATUS_UNSUCCESSFUL;
}

static NTSTATUS osvgpu_wddm_finish_preemption(osvgpu_wddm_adapter *adapter);

static void osvgpu_wddm_queue_graphics_snapshot(osvgpu_wddm_adapter *adapter)
{
    assert(irql == 2 && adapter->graphics_queue_count == 1);
    ++snapshots;
}

static void osvgpu_wddm_queue_graphics_timeout_snapshot(
    osvgpu_wddm_adapter *adapter, ULONG polls, ULONG semaphore, ULONG gp_get,
    ULONG expected, ULONG count)
{
    assert(irql == 2 && adapter->graphics_submit_active && polls == 5000);
    assert((semaphore == 0 || semaphore == OSVGPU_HOST_SEMA_C) &&
           (gp_get == 0 || gp_get == expected) && count == 1);
    ++timeout_snapshots;
}

static NTSTATUS osvgpu_wddm_notify_completed_fence(osvgpu_wddm_adapter *, UINT *);
"""

REPLAY = r"""
static void *tick(void *context)
{
    osvgpu_wddm_adapter *adapter = context;
    irql = 2;
    osvgpu_wddm_graphics_completion_timer(adapter->graphics_completion_timer, adapter);
    irql = 0;
    return NULL;
}

static void drain(osvgpu_wddm_adapter *adapter)
{
    irql = 2;
    osvgpu_wddm_dpc(adapter);
    irql = 0;
    assert(drained == interrupts);
}

static void *query_thread(void *context)
{
    QUERY_FENCE query = {0};
    assert(osvgpu_wddm_query_fence(context, &query) == STATUS_SUCCESS);
    assert(query.CurrentFence == 8);
    return NULL;
}

static void query_between_polls(osvgpu_wddm_adapter *adapter, ULONG *push, ULONG *get,
                                int timer_wins)
{
    QUERY_FENCE query = {0};
    pthread_t thread;

    const LONG64 published = (2LL << 48) | (196LL << 32) | 7;
    adapter->graphics_last_published_packet = published;
    /* Each marker alone is insufficient. The timer must still own the head. */
    push[8] = 0;
    assert(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
    assert(query.CurrentFence == 0 && !interrupts && !adapter->graphics_last_completed_packet);
    push[8] = OSVGPU_HOST_SEMA_C;
    *get = 2;
    assert(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
    assert(query.CurrentFence == 0 && !interrupts && !adapter->graphics_last_completed_packet);
    *get = 3;

    if (timer_wins) {
        /* Pause after the query has sampled 7. Let the timer publish 7 and
         * then 8. The delayed query must re-sample under synchronization. */
        assert(!pthread_barrier_init(&timer_waiting, NULL, 2));
        assert(!pthread_barrier_init(&resume_timer, NULL, 2));
        pause_query = 1;
        assert(!pthread_create(&thread, NULL, query_thread, adapter));
        pthread_barrier_wait(&timer_waiting);
        assert(!interrupts && adapter->graphics_queue_count == 1);
        tick(adapter);
        assert(interrupts == 1 && notified_fence == 7);
        adapter->graphics_pending_fence_id = 8;
        adapter->graphics_submit_active = 1;
        adapter->graphics_queue_count = 1;
        tick(adapter);
        assert(interrupts == 2 && requests == 2 && notified_fence == 8);
        pthread_barrier_wait(&resume_timer);
        assert(!pthread_join(thread, NULL));
        assert(interrupts == 2 && requests == 2);
        drain(adapter);
        return;
    }

    fail_sync = 1;
    assert(osvgpu_wddm_query_fence(adapter, &query) == STATUS_UNSUCCESSFUL);
    assert(query.CurrentFence == 0 && !interrupts && adapter->graphics_queue_count == 1);
    fail_sync = 0;
    assert(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
    printf("hardware markers complete for fence 7, query returned %u, interrupts %d\n",
           query.CurrentFence, interrupts);
    fflush(stdout);
    assert(query.CurrentFence == 7 && notified_fence == 7);
    assert(adapter->graphics_last_completed_packet == published);
    assert(interrupts == 1 && requests == 1);
    assert(adapter->graphics_queue_count == 1 && adapter->graphics_submit_active);
    assert(adapter->graphics_queue_head == 0 && next_start_calls == 0 && timer_rearms == 0);
    assert(adapter->graphics_completion_success_count == 0 && !adapter->graphics_submit_poll_count);
    assert(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
    assert(query.CurrentFence == 7 && interrupts == 1 && requests == 1);
    fail_sync = 1;
    tick(adapter);
    assert(adapter->graphics_queue_count == 1 && adapter->graphics_submit_active);
    assert(timer_rearms == 1 && interrupts == 1);
    fail_sync = 0;
    tick(adapter);
    assert(!adapter->graphics_queue_count && !adapter->graphics_submit_active);
    assert(interrupts == 1 && requests == 1 && adapter->graphics_completion_success_count == 1);
    drain(adapter);

    /* Idle and detached queries can only use the latched completion. */
    adapter->graphics_push_page = NULL;
    adapter->graphics_userd_page = NULL;
    assert(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
    assert(query.CurrentFence == 7 && interrupts == 1);
    adapter->graphics_completion_timer = NULL;
    adapter->graphics_submit_active = 1;
    assert(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
    assert(query.CurrentFence == 7 && interrupts == 1);
}

static void query_new_completion(void)
{
    QUERY_FENCE query = {0};

    /* Inject the next packet's real marker reads before preemption sync. */
    preempt_race_adapter->graphics_pending_fence_id = 8;
    preempt_race_adapter->graphics_submit_active = 1;
    assert(osvgpu_wddm_query_fence(preempt_race_adapter, &query) == STATUS_SUCCESS);
    assert(query.CurrentFence == 8 && notified_fence == 8 && requests == 2);
}

static void preempt_query_race(osvgpu_wddm_adapter *adapter)
{
    QUERY_FENCE query = {0};
    assert(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
    assert(query.CurrentFence == 7 && notified_fence == 7 && requests == 1);
    adapter->graphics_queue_count = 0;
    adapter->graphics_submit_active = 0;
    adapter->preempt_pending = TRUE;
    adapter->preempt_fence_id = 20;
    preempt_race_adapter = adapter;
    before_sync = query_new_completion;
    assert(osvgpu_wddm_finish_preemption(adapter) == STATUS_SUCCESS);
    assert(preempted_fence == 20 && preempt_completed_fence == 8);
    assert(!adapter->preempt_pending && requests == 3 && interrupts == 3);
    puts("Query reported DMA fence 8 before preemption 20 reported LastCompletedFenceId 8");
}

static osvgpu_wddm_adapter *late_adapter;
static ULONG *late_semaphore;
static pthread_t late_timer;

static void sample_between_query_and_report(void)
{
    *late_semaphore = OSVGPU_HOST_SEMA_C;
    if (pause_timer) {
        assert(!pthread_create(&late_timer, NULL, tick, late_adapter));
        pthread_barrier_wait(&timer_waiting);
    } else {
        fail_sync = 1;
        tick(late_adapter);
        fail_sync = 0;
    }
}

static void inject_replacement_generation(void)
{
    /* Model head replacement between query sampling and synchronization.
     * Keep the ID and timer pointer identical to isolate the generation guard. */
    ++late_adapter->graphics_completion_generation;
    late_adapter->graphics_completion_state = OSVGPU_COMPLETION_WAITING_FOR_REPORT;
}

static void stale_generation(osvgpu_wddm_adapter *adapter)
{
    QUERY_FENCE query = {0};
    late_adapter = adapter;
    before_sync = inject_replacement_generation;
    assert(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
    assert(query.CurrentFence == 7);
    assert(!timer_rearms && !next_start_calls);
    assert(adapter->graphics_completion_state == OSVGPU_COMPLETION_WAITING_FOR_REPORT);
    puts("stale generation cannot arm a replacement with the same fence ID");
}

static void query_before_markers(osvgpu_wddm_adapter *adapter, ULONG *push, int query_first)
{
    QUERY_FENCE query = {0};
    adapter->graphics_submit_poll_count = 4999;
    adapter->graphics_queue_count = 2;
    adapter->graphics_queue[1].fence_id = 9;
    late_adapter = adapter;
    late_semaphore = &push[8];
    *late_semaphore = 0;
    if (query_first) {
        assert(!pthread_barrier_init(&timer_waiting, NULL, 2));
        assert(!pthread_barrier_init(&resume_timer, NULL, 2));
        pause_timer = 1;
    }
    before_sync = sample_between_query_and_report;
    assert(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
    assert(query.CurrentFence == 7 && notified_fence == 7 && requests == 1 && interrupts == 1);
    if (query_first) {
        assert(!timeout_snapshots && !timer_rearms);
        fail_sync = 1;
        pthread_barrier_wait(&resume_timer);
        assert(!pthread_join(late_timer, NULL));
        fail_sync = pause_timer = 0;
    }
    assert(timeout_snapshots == 1 && timer_rearms == 1 && !next_start_calls);
    assert(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
    assert(timer_rearms == 1 && query.CurrentFence == 7 && requests == 1);
    tick(adapter);
    assert(next_start_calls == 1 && adapter->graphics_queue_count == 1);
    assert(faulted_fence == 9 && requests == 2 && interrupts == 2);
    puts(query_first ? "query-before-final-return" : "query-after-final-return");
}

static void late_report(osvgpu_wddm_adapter *adapter, ULONG *push, ULONG *get,
                        const char *mode)
{
    QUERY_FENCE query = {0};
    PEX_TIMER timer = adapter->graphics_completion_timer;
    pthread_t thread;
    const int penultimate = !strcmp(mode, "late-penultimate");
    const int missing = !strcmp(mode, "late-no-semaphore") || !strcmp(mode, "late-no-gpget");
    const int overlap = !strcmp(mode, "late-overlap");
    const int stop_before = !strcmp(mode, "late-stop-before");
    const int stop_after = !strcmp(mode, "late-stop-after");

    adapter->graphics_submit_poll_count = penultimate ? 4998 : 4999;
    adapter->graphics_queue_count = 2;
    adapter->graphics_queue[1].fence_id = 9;
    if (!strcmp(mode, "late-no-semaphore"))
        push[8] = 0;
    if (!strcmp(mode, "late-no-gpget"))
        *get = 0;
    if (overlap) {
        assert(!pthread_barrier_init(&timer_waiting, NULL, 2));
        assert(!pthread_barrier_init(&resume_timer, NULL, 2));
        pause_timer = 1;
        assert(!pthread_create(&thread, NULL, tick, adapter));
        pthread_barrier_wait(&timer_waiting);
        assert(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
        assert(query.CurrentFence == 7 && !timer_rearms && requests == 1);
        fail_sync = 1;
        pthread_barrier_wait(&resume_timer);
        assert(!pthread_join(thread, NULL));
        pause_timer = 0;
    } else {
        fail_sync = !strcmp(mode, "late-sync-error") || penultimate;
        skip_sync = !fail_sync;
        tick(adapter);
    }
    assert(timeout_snapshots == !penultimate);
    assert(timer_rearms == (penultimate || overlap));
    assert(adapter->graphics_queue_count == 2 && !next_start_calls);
    if (stop_before)
        osvgpu_wddm_stop_graphics_completion(adapter);
    assert(osvgpu_wddm_query_fence(adapter, &query) == STATUS_UNSUCCESSFUL);
    assert(timer_rearms == (penultimate || overlap));
    fail_sync = skip_sync = 0;
    if (missing) {
        assert(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
        assert(query.CurrentFence == 0 && !requests && !timer_rearms);
    }
    push[8] = OSVGPU_HOST_SEMA_C;
    *get = 3;
    for (int i = 0; i < 3; ++i) {
        assert(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
        assert(query.CurrentFence == 7);
        assert(interrupts == 1 && requests == 1 && !next_start_calls);
        assert(timer_rearms == !(missing || stop_before));
    }
    if (stop_after)
        osvgpu_wddm_stop_graphics_completion(adapter);
    if (stop_before || stop_after) {
        irql = 2;
        osvgpu_wddm_graphics_completion_timer(timer, adapter);
        irql = 0;
        assert(timer_deleted == 1 && adapter->graphics_restart_blocked && !next_start_calls);
    } else if (!missing) {
        tick(adapter);
        assert(next_start_calls == 1 && adapter->graphics_queue_count == 1);
        assert(interrupts == 2 && requests == 2 && notified_fence == 7 && faulted_fence == 9);
    } else {
        assert(!next_start_calls && adapter->graphics_queue_count == 2);
    }
    assert(timeout_snapshots == !penultimate);
    puts(mode);
}

int main(int argc, char **argv)
{
    ULONG push[9] = {[8] = OSVGPU_HOST_SEMA_C};
    ULONG get = 3;
    osvgpu_wddm_adapter adapter = {
        .dxgk = {.DxgkCbNotifyInterrupt = notify, .DxgkCbQueueDpc = queue_dpc,
                 .DxgkCbNotifyDpc = notify_dpc, .DxgkCbSynchronizeExecution = synchronize},
        .graphics_pending_fence_id = 7,
        .graphics_submit_active = 1, .graphics_completion_timer = &get,
        .graphics_push_page = push, .graphics_userd_page = &get,
        .graphics_submit_expected_gpget = 3, .graphics_queue_count = 1,
        .graphics_submit_lock = PTHREAD_MUTEX_INITIALIZER,
    };
    QUERY_FENCE query = {0};
    pthread_t timer;
    if (argc > 1 && !strcmp(argv[1], "between-polls")) {
        query_between_polls(&adapter, push, &get, 0);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "timer-wins")) {
        query_between_polls(&adapter, push, &get, 1);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "preempt-query-race")) {
        preempt_query_race(&adapter);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "stale-generation")) {
        stale_generation(&adapter);
        return 0;
    }
    if (argc > 1 && (!strcmp(argv[1], "query-before-final-return") ||
                     !strcmp(argv[1], "query-after-final-return"))) {
        query_before_markers(&adapter, push, !strcmp(argv[1], "query-before-final-return"));
        return 0;
    }
    if (argc > 1 && !strncmp(argv[1], "late-", 5)) {
        late_report(&adapter, push, &get, argv[1]);
        return 0;
    }
    fail_fault_sync = argc > 1;
    push[8] = 0;

    assert(osvgpu_wddm_query_fence(&adapter, &query) == STATUS_SUCCESS);
    assert(query.CurrentFence == 0 && interrupts == 0 && requests == 0);
    push[8] = OSVGPU_HOST_SEMA_C;
    fail_sync = 1;
    tick(&adapter);
    assert(adapter.graphics_queue_count == 1 && adapter.graphics_submit_active);
    assert(timer_rearms == 1 && interrupts == 0 && requests == 0);
    assert(osvgpu_wddm_query_fence(&adapter, &query) == STATUS_UNSUCCESSFUL);
    assert(query.CurrentFence == 0);
    fail_sync = 0;
    skip_sync = 1;
    tick(&adapter);
    assert(timer_rearms == 2 && adapter.graphics_queue_count == 1);
    skip_sync = 0;

    assert(!pthread_barrier_init(&timer_waiting, NULL, 2));
    assert(!pthread_barrier_init(&resume_timer, NULL, 2));
    pause_timer = 1;
    assert(!pthread_create(&timer, NULL, tick, &adapter));
    pthread_barrier_wait(&timer_waiting);
    adapter.dxgk.DxgkCbQueueDpc = NULL;
    assert(osvgpu_wddm_query_fence(&adapter, &query) == STATUS_NOT_SUPPORTED);
    adapter.dxgk.DxgkCbQueueDpc = queue_dpc;
    assert(osvgpu_wddm_query_fence(&adapter, &query) == STATUS_SUCCESS);
    assert(query.CurrentFence == 7 && notified_fence == 7);
    assert(interrupts == 1 && requests == 1 && queued);
    drain(&adapter);
    pthread_barrier_wait(&resume_timer);
    assert(!pthread_join(timer, NULL));
    pause_timer = 0;
    assert(osvgpu_wddm_query_fence(&adapter, &query) == STATUS_SUCCESS);
    assert(interrupts == 1 && requests == 1 && drain_count == 1 && !queued);
    assert(adapter.graphics_completion_success_count == 1);

    adapter.graphics_pending_fence_id = 8;
    adapter.graphics_submit_active = 1;
    adapter.graphics_queue_count = 2;
    adapter.graphics_queue[0].fence_id = 9;
    tick(&adapter);
    assert(next_start_calls == 1 && snapshots == 1 && notified_fence == 8);
    assert(adapter.graphics_queued_fault_fence == 9 && adapter.graphics_queue_count == 1);
    if (fail_fault_sync) {
        assert(interrupts == 2 && requests == 2 && faulted_fence == 0);
        assert(adapter.graphics_queued_fault_notify == STATUS_UNSUCCESSFUL);
    } else {
        assert(interrupts == 3 && requests == 3 && faulted_fence == 9);
        assert(completion_before_fault && adapter.graphics_dpc_queue_status == FALSE);
    }
    assert(queued);
    drain(&adapter);
    fail_fault_sync = 0;
    assert(osvgpu_wddm_query_fence(&adapter, &query) == STATUS_SUCCESS);
    assert(query.CurrentFence == 8 && drain_count == 2 && !queued);

    fail_sync = 1;
    adapter.graphics_pending_fence_id = 10;
    adapter.graphics_submit_active = 1;
    adapter.graphics_submit_poll_count = 4999;
    tick(&adapter);
    assert(timeout_snapshots == 1 && timer_rearms == 2);
    assert(adapter.graphics_queue_count == 1 && adapter.graphics_submit_active);
    assert(!queued && notified_fence == 8);
}
"""


def fixture(source):
    state = source.split("typedef enum osvgpu_wddm_completion_state", 1)[1]
    state = "typedef enum osvgpu_wddm_completion_state" + state.split("} osvgpu_wddm_completion_state;", 1)[0] + "} osvgpu_wddm_completion_state;\n"
    stop = source.split("static VOID osvgpu_wddm_stop_graphics_completion(", 1)[1]
    stop = "static VOID osvgpu_wddm_stop_graphics_completion(" + stop.split("/* Registry traces", 1)[0]
    report = source.split("typedef struct osvgpu_wddm_fence_report_context", 1)[1]
    report = report.split("static NTSTATUS osvgpu_wddm_notify_completed_fence(", 1)[0]
    notify = source.rsplit("static NTSTATUS osvgpu_wddm_notify_completed_fence(", 1)[1]
    notify = notify.split("static NTSTATUS APIENTRY osvgpu_wddm_reset_timeout_unavailable", 1)[0]
    timer = source.split("typedef struct osvgpu_wddm_fault_report", 1)[1]
    timer = timer.split("static NTSTATUS APIENTRY osvgpu_wddm_submit_virtual_unavailable", 1)[0]
    dpc = source.rsplit("static VOID APIENTRY osvgpu_wddm_dpc(", 1)[1]
    dpc = dpc.split("static NTSTATUS APIENTRY osvgpu_wddm_query_child_relations", 1)[0]
    return (
        "#include <stdint.h>\n" + state + STUBS + stop + "#define IN_CONST_PVOID const void *\n"
        + "static VOID APIENTRY osvgpu_wddm_dpc(" + dpc
        + "typedef struct osvgpu_wddm_fault_report" + timer + "typedef struct osvgpu_wddm_fence_report_context" + report
        + "static NTSTATUS osvgpu_wddm_notify_completed_fence(" + notify + REPLAY
    )


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "fence.c"
        path.write_text(fixture(SOURCE.read_text()))
        binary = path.with_suffix("")
        compiler = shlex.split(os.environ.get("CC", "cc"))
        subprocess.run(compiler + ["-std=c11", "-D_XOPEN_SOURCE=700", "-pthread", "-Wall", "-Wextra", "-Werror",
                                   str(path), "-o", str(binary)], check=True)
        subprocess.run([binary], check=True)
        subprocess.run([binary, "fail-fault-sync"], check=True)
        subprocess.run([binary, "between-polls"], check=True)
        subprocess.run([binary, "timer-wins"], check=True)
        subprocess.run([binary, "preempt-query-race"], check=True)

        for mode in ("sync-error", "false-callback", "penultimate", "overlap",
                     "no-semaphore", "no-gpget", "stop-before", "stop-after"):
            subprocess.run([binary, "late-" + mode], check=True)
        for mode in ("query-before-final-return", "query-after-final-return"):
            subprocess.run([binary, mode], check=True)
        subprocess.run([binary, "stale-generation"], check=True)
