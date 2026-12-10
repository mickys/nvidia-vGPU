/* SPDX-License-Identifier: MIT */
/* Replay the legacy fence scenarios with the full miniport and modeled interrupts,
 * including real host threads at the legacy synchronization barriers. */
#include <pthread.h>
#include <dispmprt.h>

#include "ctest.h"

static _Thread_local int irql;
static ULONGLONG clock_100ns = 1;
static pthread_mutex_t submit_lock = PTHREAD_MUTEX_INITIALIZER;

static KIRQL fence_irql(void) { return irql; }
static ULONGLONG fence_interrupt_time(PULONGLONG qpc) { return *qpc = clock_100ns; }
static void fence_system_time(PLARGE_INTEGER time) { time->QuadPart = 1; }
static void fence_acquire_spin_lock(PKSPIN_LOCK lock, KIRQL *previous);
static void fence_release_spin_lock(PKSPIN_LOCK lock, KIRQL previous);
static BOOLEAN fence_set_timer(PEX_TIMER, LONGLONG, LONGLONG, PEXT_SET_PARAMETERS);
static BOOLEAN fence_delete_timer(PEX_TIMER, BOOLEAN, BOOLEAN, PEXT_DELETE_PARAMETERS);

#define KeGetCurrentIrql fence_irql
#define KeQueryInterruptTimePrecise fence_interrupt_time
#define KeQuerySystemTimePrecise fence_system_time
#define KeAcquireSpinLock fence_acquire_spin_lock
#define KeReleaseSpinLock fence_release_spin_lock
#define ExSetTimer fence_set_timer
#define ExDeleteTimer fence_delete_timer
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "fence-miniport.inc"
#pragma GCC diagnostic pop
#undef KeGetCurrentIrql
#undef KeQueryInterruptTimePrecise
#undef KeQuerySystemTimePrecise
#undef KeAcquireSpinLock
#undef KeReleaseSpinLock
#undef ExSetTimer
#undef ExDeleteTimer

typedef DXGKARG_PREEMPTCOMMAND PREEMPT;
typedef DXGKARG_QUERYCURRENTFENCE QUERY_FENCE;
enum {
    SEMAPHORE = (OSVGPU_GRAPHICS_SEMA_CPU_OFF + 0x20u) / sizeof(ULONG),
    GPGET = OSVGPU_USERD_GPGET_OFF / sizeof(ULONG),
};

static pthread_mutex_t irq_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_barrier_t timer_waiting, resume_timer;
static int interrupts, requests, queued, drained, drain_count;
static int fail_sync, skip_sync, pause_timer, pause_query, fail_fault_sync;
static int timer_deleted, preempt_sync_failures, preempt_rearms, allow_successor;
static ULONG *successor_semaphore, *successor_gpget;
static int next_start_calls, timer_rearms, snapshots, timeout_snapshots;
static UINT notified_fence, faulted_fence;
static int completion_before_fault;
static UINT preempted_fence, preempt_completed_fence;
static void (*before_sync)(void);
static osvgpu_wddm_adapter *preempt_race_adapter;
static osvgpu_wddm_adapter *stop_race_adapter;

static void notify(PVOID device, const DXGKARGCB_NOTIFY_INTERRUPT_DATA *data)
{
    CHECK(device == NULL && irql == 3);
    if (data->InterruptType == DXGK_INTERRUPT_DMA_FAULTED) {
        CHECK(data->DmaFaulted.NodeOrdinal == 0 && data->DmaFaulted.EngineOrdinal == 0);
        CHECK(data->DmaFaulted.Status == STATUS_UNSUCCESSFUL);
        faulted_fence = data->DmaFaulted.FaultedFenceId;
        completion_before_fault = notified_fence == 8;
    } else if (data->InterruptType == DXGK_INTERRUPT_DMA_PREEMPTED) {
        CHECK(data->DmaPreempted.NodeOrdinal == 0 && data->DmaPreempted.EngineOrdinal == 0);
        preempted_fence = data->DmaPreempted.PreemptionFenceId;
        preempt_completed_fence = data->DmaPreempted.LastCompletedFenceId;
    } else {
        CHECK(data->InterruptType == DXGK_INTERRUPT_DMA_COMPLETED);
        CHECK(data->DmaCompleted.NodeOrdinal == 0 && data->DmaCompleted.EngineOrdinal == 0);
        notified_fence = data->DmaCompleted.SubmissionFenceId;
    }
    ++interrupts;
}

static BOOLEAN queue_dpc(PVOID device)
{
    CHECK(device == NULL && (irql == 3 || (irql <= 2 && preempted_fence)) &&
           interrupts == requests + 1);
    ++requests;
    if (queued)
        return FALSE;
    queued = 1;
    return TRUE;
}

static void notify_dpc(PVOID device)
{
    CHECK(device == NULL && irql == 2 && queued);
    queued = 0;
    drained = interrupts;
    ++drain_count;
}

static NTSTATUS synchronize(PVOID device, BOOLEAN (*callback)(PVOID),
                            PVOID context, UINT message, BOOLEAN *result)
{
    int previous_irql = irql;
    CHECK(device == NULL && (irql == 0 || irql == 2) && message == 0);
    if ((irql == 2 && pause_timer) || (irql == 0 && pause_query)) {
        pthread_barrier_wait(&timer_waiting);
        pthread_barrier_wait(&resume_timer);
    }
    if (before_sync) {
        void (*hook)(void) = before_sync;
        before_sync = NULL;
        hook();
    }
    if (preempt_sync_failures && requests == 1 && irql == 2) {
        --preempt_sync_failures;
        return STATUS_UNSUCCESSFUL;
    }
    if (fail_sync || (fail_fault_sync && requests == 2))
        return STATUS_UNSUCCESSFUL;
    if (skip_sync) {
        *result = FALSE;
        return STATUS_SUCCESS;
    }
    CHECK(!pthread_mutex_lock(&irq_lock));
    irql = 3;
    *result = callback(context);
    irql = previous_irql;
    CHECK(!pthread_mutex_unlock(&irq_lock));
    return STATUS_SUCCESS;
}

static void fence_acquire_spin_lock(PKSPIN_LOCK lock, KIRQL *previous)
{
    CHECK(lock && irql <= DISPATCH_LEVEL && !pthread_mutex_lock(&submit_lock));
    *previous = irql;
    irql = 2;
}

static void fence_release_spin_lock(PKSPIN_LOCK lock, KIRQL previous)
{
    CHECK(lock && irql == 2 && !pthread_mutex_unlock(&submit_lock));
    irql = previous;
}

static BOOLEAN fence_set_timer(PEX_TIMER timer, LONGLONG due, LONGLONG period, PEXT_SET_PARAMETERS params)
{
    CHECK(irql == 2 && timer && (due == -10000 || due == -100000 || due == -1000000) && period == 0 && params == NULL);
    if (due == -100000)
        ++preempt_rearms;
    else
        ++timer_rearms;
    return TRUE;
}

static BOOLEAN fence_delete_timer(PEX_TIMER timer, BOOLEAN cancel, BOOLEAN wait, PEXT_DELETE_PARAMETERS reserved)
{
    CHECK(irql == 0 && timer && cancel && wait && !reserved);
    ++timer_deleted;
    return TRUE;
}

static NTSTATUS fence_start_graphics_packet(
    osvgpu_wddm_adapter *adapter, const osvgpu_wddm_submit_packet *next)
{
    if (allow_successor) {
        ++next_start_calls;
        if (successor_semaphore != NULL) {
            *successor_semaphore = 0;
            *successor_gpget = 0;
        }
        adapter->graphics_pending_fence_id = next->fence_id;
        adapter->graphics_submit_active = 1;
        ++adapter->graphics_completion_generation;
        adapter->graphics_completion_state = OSVGPU_COMPLETION_POLLING;
        adapter->graphics_submit_poll_count = 0;
        return STATUS_SUCCESS;
    }
    CHECK(irql == 2 && !adapter->graphics_submit_active && next->fence_id == 9);
    ++next_start_calls;
    return STATUS_UNSUCCESSFUL;
}

static void fence_queue_graphics_snapshot(osvgpu_wddm_adapter *adapter)
{
    (void)adapter;
    CHECK(irql == 2);
    ++snapshots;
}

static void fence_queue_graphics_timeout_snapshot(
    osvgpu_wddm_adapter *adapter, ULONG polls, ULONG semaphore, ULONG gp_get,
    ULONG expected, ULONG count)
{
    CHECK(irql == 2 && adapter->graphics_queue_count && polls);
    CHECK((semaphore == 0 || semaphore == OSVGPU_HOST_SEMA_C) &&
           (gp_get == 0 || gp_get == expected) && count == 1);
    ++timeout_snapshots;
}


static void *stop_on_passive_thread(void *unused)
{
    (void)unused;
    osvgpu_wddm_stop_graphics_completion(stop_race_adapter);
    return NULL;
}

static void stop_during_head_report(void)
{
    pthread_t stop_thread;
    CHECK(!pthread_create(&stop_thread, NULL, stop_on_passive_thread, NULL));
    CHECK(!pthread_join(stop_thread, NULL));
}

static void stop_head_successor_race(osvgpu_wddm_adapter *adapter)
{
    const LONG64 identity = (2LL << 48) | (196LL << 32) | 7;
    PEX_TIMER timer = adapter->graphics_completion_timer;
    adapter->graphics_last_published_packet = identity;
    adapter->graphics_publication = (osvgpu_wddm_publication){
        .attempt = 17, .state = OSVGPU_PUBLICATION_POSTED,
        .fence = 7, .expected_gpget = 3,
    };
    adapter->graphics_queue_count = 2;
    adapter->graphics_queue[0].fence_id = 7;
    adapter->graphics_queue[1].fence_id = 9;
    stop_race_adapter = adapter;
    before_sync = stop_during_head_report;
    irql = 2;
    osvgpu_wddm_graphics_completion_timer(timer, adapter);
    irql = 0;
    CHECK(!before_sync && timer_deleted == 1);
    CHECK(!adapter->graphics_accepting_submissions && !adapter->graphics_completion_timer);
    CHECK(adapter->graphics_stop_publication_valid &&
           adapter->graphics_stop_publication.attempt == 17 &&
           adapter->graphics_stop_publication.matched);
    CHECK(adapter->graphics_stop_queue_count == 2 &&
           adapter->graphics_stop_queue_fences[0] == 7 &&
           adapter->graphics_stop_queue_fences[1] == 9);
    CHECK(!adapter->graphics_queue_count && !next_start_calls &&
           adapter->graphics_last_published_packet == identity &&
           adapter->graphics_last_reported_fence_id <= 7);
    adapter->graphics_publication.attempt = 18;
    osvgpu_wddm_stop_graphics_completion(adapter);
    CHECK(adapter->graphics_stop_publication.attempt == 17 &&
           adapter->graphics_stop_queue_count == 2 && timer_deleted == 1);
    puts("Stop during accepted head report preserves first publication and blocks successor");
}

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
    CHECK(drained == interrupts);
}

static void *query_thread(void *context)
{
    QUERY_FENCE query = {0};
    CHECK(osvgpu_wddm_query_fence(context, &query) == STATUS_SUCCESS);
    CHECK(query.CurrentFence == 8);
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
    push[SEMAPHORE] = 0;
    CHECK(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
    CHECK(query.CurrentFence == 0 && !interrupts && !adapter->graphics_last_completed_packet);
    push[SEMAPHORE] = OSVGPU_HOST_SEMA_C;
    *get = 2;
    CHECK(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
    CHECK(query.CurrentFence == 0 && !interrupts && !adapter->graphics_last_completed_packet);
    *get = 3;

    if (timer_wins) {
        /* Pause after the query has sampled 7. Let the timer publish 7 and
         * then 8. The delayed query must re-sample under synchronization. */
        CHECK(!pthread_barrier_init(&timer_waiting, NULL, 2));
        CHECK(!pthread_barrier_init(&resume_timer, NULL, 2));
        pause_query = 1;
        CHECK(!pthread_create(&thread, NULL, query_thread, adapter));
        pthread_barrier_wait(&timer_waiting);
        CHECK(!interrupts && adapter->graphics_queue_count == 1);
        tick(adapter);
        CHECK(interrupts == 1 && notified_fence == 7);
        adapter->graphics_pending_fence_id = 8;
        adapter->graphics_submit_active = 1;
        adapter->graphics_queue_count = 1;
        tick(adapter);
        CHECK(interrupts == 2 && requests == 2 && notified_fence == 8);
        pthread_barrier_wait(&resume_timer);
        CHECK(!pthread_join(thread, NULL));
        CHECK(interrupts == 2 && requests == 2);
        drain(adapter);
        return;
    }

    fail_sync = 1;
    CHECK(osvgpu_wddm_query_fence(adapter, &query) == STATUS_UNSUCCESSFUL);
    CHECK(query.CurrentFence == 0 && !interrupts && adapter->graphics_queue_count == 1);
    fail_sync = 0;
    CHECK(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
    printf("hardware markers complete for fence 7, query returned %u, interrupts %d\n",
           query.CurrentFence, interrupts);
    fflush(stdout);
    CHECK(query.CurrentFence == 7 && notified_fence == 7);
    CHECK(adapter->graphics_last_completed_packet == published);
    CHECK(interrupts == 1 && requests == 1);
    CHECK(adapter->graphics_queue_count == 1 && adapter->graphics_submit_active);
    CHECK(adapter->graphics_queue_head == 0 && next_start_calls == 0 && timer_rearms == 0);
    CHECK(adapter->graphics_completion_success_count == 0 && !adapter->graphics_submit_poll_count);
    CHECK(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
    CHECK(query.CurrentFence == 7 && interrupts == 1 && requests == 1);
    fail_sync = 1;
    tick(adapter);
    CHECK(!adapter->graphics_queue_count && !adapter->graphics_submit_active);
    CHECK(timer_rearms == 0 && interrupts == 1);
    fail_sync = 0;
    tick(adapter);
    CHECK(!adapter->graphics_queue_count && !adapter->graphics_submit_active);
    CHECK(interrupts == 1 && requests == 1 && adapter->graphics_completion_success_count == 1);
    drain(adapter);

    /* Idle and detached queries can only use the latched completion. */
    adapter->graphics_push_page = NULL;
    adapter->graphics_userd_page = NULL;
    CHECK(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
    CHECK(query.CurrentFence == 7 && interrupts == 1);
    adapter->graphics_completion_timer = NULL;
    adapter->graphics_submit_active = 1;
    CHECK(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
    CHECK(query.CurrentFence == 7 && interrupts == 1);
}

static void query_new_completion(void)
{
    QUERY_FENCE query = {0};

    /* Inject the next packet's real marker reads before preemption sync. */
    preempt_race_adapter->graphics_pending_fence_id = 8;
    preempt_race_adapter->graphics_submit_active = 1;
    CHECK(osvgpu_wddm_query_fence(preempt_race_adapter, &query) == STATUS_SUCCESS);
    CHECK(query.CurrentFence == 8 && notified_fence == 8 && requests == 2);
}

static void preempt_query_race(osvgpu_wddm_adapter *adapter)
{
    QUERY_FENCE query = {0};
    CHECK(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
    CHECK(query.CurrentFence == 7 && notified_fence == 7 && requests == 1);
    adapter->graphics_queue_count = 0;
    adapter->graphics_submit_active = 0;
    adapter->preempt_pending = TRUE;
    adapter->preempt_fence_id = 20;
    preempt_race_adapter = adapter;
    before_sync = query_new_completion;
    CHECK(osvgpu_wddm_finish_preemption(adapter) == STATUS_SUCCESS);
    CHECK(preempted_fence == 20 && preempt_completed_fence == 8);
    CHECK(!adapter->preempt_pending && requests == 3 && interrupts == 3);
    puts("Query reported DMA fence 8 before preemption 20 reported LastCompletedFenceId 8");
}

static osvgpu_wddm_adapter *late_adapter;
static ULONG *late_semaphore;
static pthread_t late_timer;

static void sample_between_query_and_report(void)
{
    *late_semaphore = OSVGPU_HOST_SEMA_C;
    if (pause_timer) {
        CHECK(!pthread_create(&late_timer, NULL, tick, late_adapter));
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
    CHECK(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
    CHECK(query.CurrentFence == 7);
    CHECK(!timer_rearms && !next_start_calls);
    CHECK(adapter->graphics_completion_state == OSVGPU_COMPLETION_WAITING_FOR_REPORT);
    puts("stale generation cannot arm a replacement with the same fence ID");
}

static void query_before_markers(osvgpu_wddm_adapter *adapter, ULONG *push, int query_first)
{
    QUERY_FENCE query = {0};
    adapter->graphics_submit_poll_count = 4999;
    adapter->graphics_queue_count = 2;
    adapter->graphics_queue[1].fence_id = 9;
    late_adapter = adapter;
    late_semaphore = &push[SEMAPHORE];
    *late_semaphore = 0;
    if (query_first) {
        CHECK(!pthread_barrier_init(&timer_waiting, NULL, 2));
        CHECK(!pthread_barrier_init(&resume_timer, NULL, 2));
        pause_timer = 1;
    }
    before_sync = sample_between_query_and_report;
    CHECK(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
    CHECK(query.CurrentFence == 7 && notified_fence == 7 && requests == 1 && interrupts == 1);
    if (query_first) {
        CHECK(!timeout_snapshots && !timer_rearms);
        fail_sync = 1;
        pthread_barrier_wait(&resume_timer);
        CHECK(!pthread_join(late_timer, NULL));
        fail_sync = pause_timer = 0;
    } else {
        tick(adapter);
    }
    CHECK(!timeout_snapshots && timer_rearms == 1 + !query_first && next_start_calls == 1);
    CHECK(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
    CHECK(query.CurrentFence == 7 && requests == 1);
    clock_100ns = adapter->graphics_queue[adapter->graphics_queue_head].deadline;
    tick(adapter);
    CHECK(next_start_calls == 1 && adapter->graphics_queue_count == 1);
    CHECK(faulted_fence == 9 && requests == 2 && interrupts == 2);
    puts(query_first ? "query-before-final-return" : "query-after-final-return");
}

static void deferred_preemption(osvgpu_wddm_adapter *adapter, int stop)
{
    PREEMPT request = {.PreemptionFenceId = 20};
    QUERY_FENCE query = {0};
    irql = 2;
    CHECK(osvgpu_wddm_preempt_command(adapter, &request) == STATUS_SUCCESS);
    irql = 0;
    CHECK(adapter->preempt_pending && !interrupts && !preempt_rearms);
    preempt_sync_failures = 41;
    tick(adapter);
    CHECK(notified_fence == 7 && interrupts == 1 && !preempted_fence &&
           adapter->preempt_pending && !adapter->graphics_submit_active);
    if (!preempt_rearms)
        fprintf(stderr, "accepted preempt is idle with no retry armed\n");
    CHECK(preempt_rearms == 1);
    drain(adapter);
    if (stop) {
        PEX_TIMER timer = adapter->graphics_completion_timer;
        osvgpu_wddm_stop_graphics_completion(adapter);
        CHECK(timer_deleted == 1 && !adapter->preempt_pending);
        irql = 2;
        osvgpu_wddm_graphics_completion_timer(timer, adapter);
        irql = 0;
        CHECK(interrupts == 1 && preempt_rearms == 1);
        puts("Stop detached an armed idle retry without notification");
        return;
    }
    for (int i = 0; i < 40; ++i) {
        tick(adapter);
        CHECK(interrupts == 1 && adapter->preempt_pending && preempt_rearms == i + 2);
    }
    skip_sync = 1;
    tick(adapter);
    CHECK(interrupts == 1 && adapter->preempt_pending && preempt_rearms == 42);
    skip_sync = 0;
    tick(adapter);
    CHECK(interrupts == 2 && requests == 2 && preempted_fence == 20 &&
           preempt_completed_fence == 7 && !adapter->preempt_pending);
    tick(adapter);
    CHECK(interrupts == 2 && preempt_rearms == 42);
    CHECK(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
    CHECK(query.CurrentFence == 7 && interrupts == 2);
    drain(adapter);
    puts("DMA 7 then preempt 20/7, after 41 sync errors and one false routine result");
}

static void idle_preemption(osvgpu_wddm_adapter *adapter)
{
    PREEMPT request = {.PreemptionFenceId = 20};
    adapter->graphics_submit_active = 0;
    adapter->graphics_queue_count = 0;
    fail_sync = 1;
    irql = 2;
    CHECK(osvgpu_wddm_preempt_command(adapter, &request) == STATUS_SUCCESS);
    irql = 0;
    CHECK(adapter->preempt_pending && preempt_rearms == 1 && !interrupts);
    fail_sync = 0;
    tick(adapter);
    CHECK(preempted_fence == 20 && !preempt_completed_fence && interrupts == 1);
    CHECK(!adapter->preempt_pending);
    drain(adapter);
    puts("idle preempt accepted and retried without fabricated DMA fence");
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

    if (!penultimate)
        clock_100ns = adapter->graphics_queue[adapter->graphics_queue_head].deadline;
    adapter->graphics_queue_count = 2;
    adapter->graphics_queue[1].fence_id = 9;
    if (!strcmp(mode, "late-no-semaphore"))
        push[SEMAPHORE] = 0;
    if (!strcmp(mode, "late-no-gpget"))
        *get = 0;
    if (overlap) {
        CHECK(!pthread_barrier_init(&timer_waiting, NULL, 2));
        CHECK(!pthread_barrier_init(&resume_timer, NULL, 2));
        pause_timer = 1;
        CHECK(!pthread_create(&thread, NULL, tick, adapter));
        pthread_barrier_wait(&timer_waiting);
        CHECK(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
        CHECK(query.CurrentFence == 7 && !timer_rearms && requests == 1);
        fail_sync = 1;
        pthread_barrier_wait(&resume_timer);
        CHECK(!pthread_join(thread, NULL));
        pause_timer = 0;
    } else {
        fail_sync = !strcmp(mode, "late-sync-error") || penultimate;
        skip_sync = !fail_sync;
        tick(adapter);
    }
    CHECK(timer_rearms == 1);
    CHECK(timeout_snapshots == (!penultimate && !overlap));
    CHECK(next_start_calls == (!penultimate && !missing));
    if (stop_before)
        osvgpu_wddm_stop_graphics_completion(adapter);
    CHECK(osvgpu_wddm_query_fence(adapter, &query) == STATUS_UNSUCCESSFUL);
    fail_sync = skip_sync = 0;
    if (missing) {
        CHECK(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
        CHECK(query.CurrentFence == 0 && !requests);
    }
    push[SEMAPHORE] = OSVGPU_HOST_SEMA_C;
    *get = 3;
    for (int i = 0; i < 3; ++i) {
        CHECK(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
        CHECK(query.CurrentFence == 7 && interrupts == 1 && requests == 1);
    }
    if (stop_after)
        osvgpu_wddm_stop_graphics_completion(adapter);
    if (stop_before || stop_after) {
        const int starts = next_start_calls;
        irql = 2;
        osvgpu_wddm_graphics_completion_timer(timer, adapter);
        irql = 0;
        CHECK(timer_deleted == 1 && adapter->graphics_restart_blocked);
        CHECK(next_start_calls == starts);
    } else {
        tick(adapter);
        CHECK(next_start_calls == 1 && adapter->graphics_queue_count == 1);
    }
    puts(mode);
}

static void combined(osvgpu_wddm_adapter *adapter, ULONG *push, ULONG *get,
                     const char *mode)
{
    PREEMPT request = {.PreemptionFenceId = 20};
    QUERY_FENCE query = {0};
    PEX_TIMER timer = adapter->graphics_completion_timer;
    pthread_t thread;
    const int overlap = !strcmp(mode, "combined-overlap");
    const int early_query_first = !strcmp(mode, "combined-early-query-first");
    const int early_timer_first = !strcmp(mode, "combined-early-timer-first");
    const int stop_dma = !strcmp(mode, "combined-stop-dma");
    const int stop_preempt = !strcmp(mode, "combined-stop-preempt");

    adapter->graphics_queue_count = 2;
    adapter->graphics_queue[1].fence_id = 9;
    adapter->graphics_submit_poll_count = 4999;
    allow_successor = 1;
    successor_semaphore = &push[SEMAPHORE];
    successor_gpget = get;
    irql = 2;
    CHECK(osvgpu_wddm_preempt_command(adapter, &request) == STATUS_SUCCESS);
    irql = 0;
    CHECK(adapter->preempt_pending && !preempt_rearms && !requests);
    if (early_query_first || early_timer_first) {
        late_adapter = adapter;
        late_semaphore = &push[SEMAPHORE];
        *late_semaphore = 0;
        if (early_query_first) {
            CHECK(!pthread_barrier_init(&timer_waiting, NULL, 2));
            CHECK(!pthread_barrier_init(&resume_timer, NULL, 2));
            pause_timer = 1;
        }
        before_sync = sample_between_query_and_report;
        CHECK(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
        CHECK(query.CurrentFence == 7 && requests == 1 && !preempt_rearms);
        if (early_query_first) {
            CHECK(!timeout_snapshots && !timer_rearms);
            fail_sync = 1;
            pthread_barrier_wait(&resume_timer);
            CHECK(!pthread_join(late_timer, NULL));
            pause_timer = 0;
        }
    } else if (overlap) {
        CHECK(!pthread_barrier_init(&timer_waiting, NULL, 2));
        CHECK(!pthread_barrier_init(&resume_timer, NULL, 2));
        pause_timer = 1;
        CHECK(!pthread_create(&thread, NULL, tick, adapter));
        pthread_barrier_wait(&timer_waiting);
        CHECK(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
        CHECK(query.CurrentFence == 7 && !timer_rearms && !preempt_rearms);
        fail_sync = 1;
        pthread_barrier_wait(&resume_timer);
        CHECK(!pthread_join(thread, NULL));
        pause_timer = 0;
    } else {
        fail_sync = 1;
        tick(adapter);
        CHECK(timer_rearms == 1 && !preempt_rearms && !requests);
    }
    fail_sync = 0;
    for (int i = 0; i < 2; ++i) {
        CHECK(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
        CHECK(query.CurrentFence == 7 && requests == 1);
    }
    CHECK(timer_rearms == 1 && !preempt_rearms && !timeout_snapshots);
    const int started = overlap || early_query_first;
    CHECK(next_start_calls == started && !preempted_fence);
    if (!stop_dma) {
        if (!started) tick(adapter);
        CHECK(timer_rearms == 2 - started && next_start_calls == 1 && requests == 1);
        CHECK(!preempt_rearms && !preempted_fence && adapter->graphics_queue_count == 1);
        CHECK(osvgpu_wddm_query_fence(adapter, &query) == STATUS_SUCCESS);
        CHECK(query.CurrentFence == 7 && requests == 1);
        *successor_semaphore = OSVGPU_HOST_SEMA_C;
        *successor_gpget = 3;
        fail_fault_sync = stop_preempt;
        tick(adapter);
        fail_fault_sync = 0;
        CHECK(notified_fence == 9);
        if (!stop_preempt) {
            CHECK(requests == 3 && preempted_fence == 20);
            CHECK(preempt_completed_fence == 9 && !adapter->preempt_pending);
            drain(adapter);
            puts(mode);
            return;
        }
        CHECK(requests == 2 && !preempted_fence);
        CHECK(preempt_rearms == 1 && adapter->preempt_pending);
    }
    osvgpu_wddm_stop_graphics_completion(adapter);
    irql = 2;
    osvgpu_wddm_graphics_completion_timer(timer, adapter);
    irql = 0;
    CHECK(timer_deleted == 1 && !adapter->preempt_pending);
    CHECK(adapter->graphics_restart_blocked == stop_dma);
    CHECK(timer_rearms == (stop_dma ? 1 : 2));
    CHECK(preempt_rearms == (stop_dma ? 0 : 1));
    CHECK(requests == (stop_dma ? 1 : 2));
    puts(mode);
}

static void residual(osvgpu_wddm_adapter *adapter, int overlap)
{
    PREEMPT request = {.PreemptionFenceId = 20};
    irql = 2;
    CHECK(osvgpu_wddm_preempt_command(adapter, &request) == STATUS_SUCCESS);
    if (overlap) {
        request.PreemptionFenceId = 21;
        CHECK(osvgpu_wddm_preempt_command(adapter, &request) == STATUS_SUCCESS);
    }
    irql = 0;
    if (!overlap) {
        allow_successor = 1;
        for (UINT n = 0; n < 64; ++n) {
            const UINT next = (adapter->graphics_queue_head + 1) %
                OSVGPU_WDDM_SUBMIT_QUEUE_SIZE;
            adapter->graphics_queue[next].fence_id = 8 + n;
            adapter->graphics_queue[next].deadline = clock_100ns + OSVGPU_HEAD_TIMEOUT_100NS;
            ++adapter->graphics_queue_count;
            tick(adapter);
            CHECK(!preempted_fence && !preempt_rearms && adapter->preempt_pending);
        }
    }
    tick(adapter);
    CHECK(preempted_fence == (overlap ? 21 : 20));
    CHECK(preempt_completed_fence == (overlap ? 7 : 71));
    puts(overlap ? "residual: overlapping IDs overwrite" : "residual: 64 arrivals postpone preempt");
}

static void run_scenario(const char *scenario)
{
    ULONG push[PAGE_SIZE / sizeof(ULONG)] = {[SEMAPHORE] = OSVGPU_HOST_SEMA_C};
    ULONG userd[PAGE_SIZE / sizeof(ULONG)] = {[GPGET] = 3};
    ULONG *get = &userd[GPGET];
    /* The streaming adapter can exceed the host thread's default stack. */
    static osvgpu_wddm_adapter adapter;
    memset(&adapter, 0, sizeof(adapter));
    adapter.dxgk.DxgkCbNotifyInterrupt = notify;
    adapter.dxgk.DxgkCbQueueDpc = queue_dpc;
    adapter.dxgk.DxgkCbNotifyDpc = notify_dpc;
    adapter.dxgk.DxgkCbSynchronizeExecution = synchronize;
    adapter.graphics_pending_fence_id = 7;
    adapter.graphics_submit_active = 1;
    adapter.graphics_completion_timer = (PEX_TIMER)userd;
    adapter.graphics_push_page = push;
    adapter.graphics_userd_page = userd;
    adapter.graphics_submit_expected_gpget = 3;
    adapter.graphics_queue_count = 1;
    adapter.graphics_accepting_submissions = TRUE;
    adapter.graphics_queue[0].deadline = OSVGPU_HEAD_TIMEOUT_100NS + 1;
    adapter.graphics_queue[1].deadline = 2 * OSVGPU_HEAD_TIMEOUT_100NS + 1;
    QUERY_FENCE query = {0};
    pthread_t timer;
    if (scenario != NULL && !strcmp(scenario, "stop-head-successor-race")) {
        stop_head_successor_race(&adapter);
        return;
    }
    if (scenario != NULL && !strncmp(scenario, "combined-", 9)) {
        combined(&adapter, push, get, scenario);
        return;
    }
    if (scenario != NULL && !strncmp(scenario, "residual-", 9)) {
        residual(&adapter, !strcmp(scenario, "residual-overlap"));
        return;
    }
    if (scenario != NULL && !strcmp(scenario, "deferred-preempt")) {
        deferred_preemption(&adapter, 0);
        return;
    }
    if (scenario != NULL && !strcmp(scenario, "stop-preempt")) {
        deferred_preemption(&adapter, 1);
        return;
    }
    if (scenario != NULL && !strncmp(scenario, "detached-", 9)) {
        PREEMPT request = {.PreemptionFenceId = 20};
        adapter.graphics_submit_active = 0;
        adapter.graphics_queue_count = 0;
        osvgpu_wddm_stop_graphics_completion(&adapter);
        irql = 2;
        fail_sync = !strcmp(scenario, "detached-sync-error");
        skip_sync = !strcmp(scenario, "detached-no-callback");
        if (!strcmp(scenario, "detached-no-dpc"))
            adapter.dxgk.DxgkCbQueueDpc = NULL;
        NTSTATUS status = osvgpu_wddm_preempt_command(&adapter, &request);
        CHECK(status == STATUS_SUCCESS);
        CHECK(!adapter.preempt_requests && !adapter.preempt_pending);
        CHECK(!interrupts && !requests && !preempted_fence);
        CHECK(!preempt_rearms && !timer_rearms && !next_start_calls);
        return;
    }
    if (scenario != NULL && !strcmp(scenario, "idle-preempt")) {
        idle_preemption(&adapter);
        return;
    }
    if (scenario != NULL && !strcmp(scenario, "between-polls")) {
        query_between_polls(&adapter, push, get, 0);
        return;
    }
    if (scenario != NULL && !strcmp(scenario, "timer-wins")) {
        query_between_polls(&adapter, push, get, 1);
        return;
    }
    if (scenario != NULL && !strcmp(scenario, "preempt-query-race")) {
        preempt_query_race(&adapter);
        return;
    }
    if (scenario != NULL && !strcmp(scenario, "stale-generation")) {
        stale_generation(&adapter);
        return;
    }
    if (scenario != NULL && (!strcmp(scenario, "query-before-final-return") ||
                     !strcmp(scenario, "query-after-final-return"))) {
        query_before_markers(&adapter, push, !strcmp(scenario, "query-before-final-return"));
        return;
    }
    if (scenario != NULL && !strncmp(scenario, "late-", 5)) {
        late_report(&adapter, push, get, scenario);
        return;
    }
    fail_fault_sync = scenario != NULL;
    push[SEMAPHORE] = 0;

    CHECK(osvgpu_wddm_query_fence(&adapter, &query) == STATUS_SUCCESS);
    CHECK(query.CurrentFence == 0 && interrupts == 0 && requests == 0);
    push[SEMAPHORE] = OSVGPU_HOST_SEMA_C;
    fail_sync = 1;
    tick(&adapter);
    CHECK(adapter.graphics_queue_count == 1 && adapter.graphics_submit_active);
    CHECK(timer_rearms == 1 && interrupts == 0 && requests == 0);
    CHECK(osvgpu_wddm_query_fence(&adapter, &query) == STATUS_UNSUCCESSFUL);
    CHECK(query.CurrentFence == 0);
    fail_sync = 0;
    skip_sync = 1;
    tick(&adapter);
    CHECK(timer_rearms == 2 && adapter.graphics_queue_count == 1);
    skip_sync = 0;

    CHECK(!pthread_barrier_init(&timer_waiting, NULL, 2));
    CHECK(!pthread_barrier_init(&resume_timer, NULL, 2));
    pause_timer = 1;
    CHECK(!pthread_create(&timer, NULL, tick, &adapter));
    pthread_barrier_wait(&timer_waiting);
    adapter.dxgk.DxgkCbQueueDpc = NULL;
    CHECK(osvgpu_wddm_query_fence(&adapter, &query) == STATUS_NOT_SUPPORTED);
    adapter.dxgk.DxgkCbQueueDpc = queue_dpc;
    CHECK(osvgpu_wddm_query_fence(&adapter, &query) == STATUS_SUCCESS);
    CHECK(query.CurrentFence == 7 && notified_fence == 7);
    CHECK(interrupts == 1 && requests == 1 && queued);
    drain(&adapter);
    pthread_barrier_wait(&resume_timer);
    CHECK(!pthread_join(timer, NULL));
    pause_timer = 0;
    CHECK(osvgpu_wddm_query_fence(&adapter, &query) == STATUS_SUCCESS);
    CHECK(interrupts == 1 && requests == 1 && drain_count == 1 && !queued);
    CHECK(adapter.graphics_completion_success_count == 1);

    adapter.graphics_pending_fence_id = 8;
    adapter.graphics_submit_active = 1;
    adapter.graphics_queue_count = 2;
    const UINT next = (adapter.graphics_queue_head + 1) % OSVGPU_WDDM_SUBMIT_QUEUE_SIZE;
    adapter.graphics_queue[next].fence_id = 9;
    adapter.graphics_queue[next].deadline = clock_100ns + OSVGPU_HEAD_TIMEOUT_100NS;
    tick(&adapter);
    CHECK(next_start_calls == 1 && notified_fence == 8);
    clock_100ns = adapter.graphics_queue[adapter.graphics_queue_head].deadline;
    tick(&adapter);
    CHECK(adapter.graphics_queued_fault_fence == 9 && adapter.graphics_queue_count == 1);
    if (fail_fault_sync) {
        CHECK(interrupts == 2 && requests == 2 && faulted_fence == 0);
        CHECK(adapter.graphics_queued_fault_notify == STATUS_UNSUCCESSFUL);
    } else {
        CHECK(interrupts == 3 && requests == 3 && faulted_fence == 9);
        CHECK(completion_before_fault && adapter.graphics_dpc_queue_status == FALSE);
    }
    CHECK(queued);
    drain(&adapter);
    fail_fault_sync = 0;
    CHECK(osvgpu_wddm_query_fence(&adapter, &query) == STATUS_SUCCESS);
    CHECK(query.CurrentFence == 8 && drain_count == 2 && !queued);
    CHECK(timeout_snapshots == 1 && adapter.graphics_queue_count == 1 &&
           !adapter.graphics_submit_active);
}

#define SCENARIOS(X) \
    X(normal, "normal") \
    X(fail_fault_sync, "fail-fault-sync") \
    X(between_polls, "between-polls") \
    X(timer_wins, "timer-wins") \
    X(preempt_query_race, "preempt-query-race") \
    X(late_sync_error, "late-sync-error") \
    X(late_false_callback, "late-false-callback") \
    X(late_penultimate, "late-penultimate") \
    X(late_overlap, "late-overlap") \
    X(late_no_semaphore, "late-no-semaphore") \
    X(late_no_gpget, "late-no-gpget") \
    X(late_stop_before, "late-stop-before") \
    X(late_stop_after, "late-stop-after") \
    X(query_before_final_return, "query-before-final-return") \
    X(query_after_final_return, "query-after-final-return") \
    X(stale_generation, "stale-generation") \
    X(stop_head_successor_race, "stop-head-successor-race") \
    X(detached_success, "detached-success") \
    X(detached_sync_error, "detached-sync-error") \
    X(detached_no_callback, "detached-no-callback") \
    X(detached_no_dpc, "detached-no-dpc") \
    X(deferred_preempt, "deferred-preempt") \
    X(stop_preempt, "stop-preempt") \
    X(idle_preempt, "idle-preempt") \
    X(combined_normal, "combined-normal") \
    X(combined_overlap, "combined-overlap") \
    X(combined_stop_dma, "combined-stop-dma") \
    X(combined_stop_preempt, "combined-stop-preempt") \
    X(combined_early_query_first, "combined-early-query-first") \
    X(combined_early_timer_first, "combined-early-timer-first") \
    X(residual_overlap, "residual-overlap") \
    X(residual_sustained, "residual-sustained")
#define DEFINE_CASE(function, name) \
    static void scenario_##function(void) { run_scenario(strcmp(name, "normal") ? name : NULL); }
SCENARIOS(DEFINE_CASE)
#undef DEFINE_CASE

int main(int argc, char **argv)
{
#define REGISTER_CASE(function, name) {name, scenario_##function, 10},
    const ctest_case cases[] = {SCENARIOS(REGISTER_CASE)};
#undef REGISTER_CASE
    return ctest_main("test_wddm_fence_notification", cases,
                      sizeof(cases) / sizeof(*cases), argc, argv);
}
