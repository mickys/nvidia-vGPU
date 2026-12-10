/* SPDX-License-Identifier: MIT */
#include "fakewdk.h"
#include "ctest.h"
#include <pthread.h>

static void copy_checked(void *dest, const void *source, size_t bytes);
static void acquire_for_export_test(PKSPIN_LOCK lock, PKIRQL old);
static void release_for_export_test(PKSPIN_LOCK lock, KIRQL old);
#define KeReleaseSpinLock release_for_export_test
#define KeAcquireSpinLock acquire_for_export_test
#undef RtlCopyMemory
#define RtlCopyMemory(d, s, n) copy_checked((d), (s), (n))
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../../src/kmd/wddm.c"
#pragma GCC diagnostic pop

#undef RtlCopyMemory
#undef KeAcquireSpinLock
#undef KeReleaseSpinLock

static unsigned ring_copies;

static void copy_checked(void *dest, const void *source, size_t bytes)
{
    const uintptr_t address = (uintptr_t)source;
    const uintptr_t ring = (uintptr_t)osvgpu_ringlog_records;
    if (address >= ring && address - ring < sizeof(osvgpu_ringlog_records)) {
        CHECK(fake_locks_held() == 1 && fake_irql() == DISPATCH_LEVEL);
        ++ring_copies;
    }
    memcpy(dest, source, bytes);
}

static osvgpu_wddm_adapter adapter;

static const DRIVER_INITIALIZATION_DATA *initialize(void)
{
    DRIVER_OBJECT object = {0};
    UNICODE_STRING registry = {0};
    fake_reset();
    CHECK(DriverEntry(&object, &registry) == STATUS_SUCCESS);
    return fake_dxgk_initialization();
}

static DXGKARG_ESCAPE request(osvgpu_ringlog_escape *packet)
{
    memset(packet, 0xa5, sizeof(*packet));
    packet->magic = OSVGPU_ESCAPE_MAGIC;
    packet->version = OSVGPU_ESCAPE_VERSION;
    packet->operation = 15;
    packet->reserved = 0;
    return (DXGKARG_ESCAPE){
        .pPrivateDriverData = packet, .PrivateDriverDataSize = sizeof(*packet),
    };
}

static void snapshot(osvgpu_wddm_adapter *source, osvgpu_ringlog_escape *packet)
{
    const DXGKARG_ESCAPE args = request(packet);
    const size_t live = fake_pool_live();
    CHECK(osvgpu_wddm_escape(source, &args) == STATUS_SUCCESS);
    CHECK(fake_pool_live() == live);
}

static void test_export_and_wrap(void)
{
    initialize();
    osvgpu_ringlog_escape packet;
    snapshot(&adapter, &packet);
    const unsigned char empty_header[32] = {
        'O', 'S', 'V', 'G', 'R', 'I', 'N', 'G', 1, [12] = 32, [16] = 32,
    };
    CHECK(memcmp((const char *)&packet + 16, empty_header, sizeof(empty_header)) == 0);

    for (unsigned i = 1; i <= 67; ++i) {
        fake_clock_advance_100ns(10);
        osvgpu_ringlog_append(OSVGPU_RINGLOG_SUBMIT, i, 0);
    }
    snapshot(&adapter, &packet);
    CHECK(packet.header.count == 64);
    CHECK(packet.header.last_sequence == 67);
    const unsigned char oldest[32] = {4, [8] = 40, [16] = 4, [20] = 4};
    CHECK(memcmp((const char *)&packet + 48, oldest, sizeof(oldest)) == 0);
    for (unsigned i = 0; i < 64; ++i) {
        CHECK(packet.records[i].sequence == i + 4);
        CHECK(packet.records[i].a == i + 4);
    }

    DXGKARG_ESCAPE args = request(&packet);
    --args.PrivateDriverDataSize;
    CHECK(osvgpu_wddm_escape(&adapter, &args) == STATUS_INVALID_PARAMETER);
    ++args.PrivateDriverDataSize;
    args.Flags.Value = 1;
    CHECK(osvgpu_wddm_escape(&adapter, &args) == STATUS_INVALID_PARAMETER);
    args.Flags.Value = 0;
    fake_set_privilege_granted(FALSE);
    CHECK(osvgpu_wddm_escape(&adapter, &args) == STATUS_ACCESS_DENIED);
    fake_set_privilege_granted(TRUE);
    fake_fault_once(FAKE_FAULT_POOL, 1);
    CHECK(osvgpu_wddm_escape(&adapter, &args) == STATUS_INSUFFICIENT_RESOURCES);
    CHECK(((unsigned char *)&packet)[16] == 0xa5);
}

static void test_sequence_rollover(void)
{
    initialize();
    osvgpu_ringlog_last = UINT64_MAX - 1;
    osvgpu_ringlog_append(OSVGPU_RINGLOG_SUBMIT, 1, 0);
    CHECK(osvgpu_ringlog_last == UINT64_MAX);
    osvgpu_ringlog_append(OSVGPU_RINGLOG_SUBMIT, 2, 0);
    osvgpu_ringlog_escape packet;
    snapshot(&adapter, &packet);
    CHECK(packet.header.count == 1 && packet.header.last_sequence == 1);
    CHECK(packet.records[0].sequence == 1 && packet.records[0].a == 2);
}

static pthread_barrier_t writers_ready;

static void *writer(void *arg)
{
    const unsigned id = *(const unsigned *)arg;
    const int wait = pthread_barrier_wait(&writers_ready);
    CHECK(wait == 0 || wait == PTHREAD_BARRIER_SERIAL_THREAD);
    for (unsigned i = 0; i < 16; ++i)
        osvgpu_ringlog_append(OSVGPU_RINGLOG_SUBMIT, id, i);
    CHECK(fake_irql() == PASSIVE_LEVEL && fake_locks_held() == 0);
    return NULL;
}

static void test_concurrent_writers(void)
{
    initialize();
    pthread_t threads[4];
    unsigned ids[] = {0, 1, 2, 3};
    CHECK(pthread_barrier_init(&writers_ready, NULL, 4) == 0);
    for (unsigned i = 0; i < 4; ++i)
        CHECK(pthread_create(&threads[i], NULL, writer, &ids[i]) == 0);
    for (unsigned i = 0; i < 4; ++i)
        CHECK(pthread_join(threads[i], NULL) == 0);
    CHECK(pthread_barrier_destroy(&writers_ready) == 0);

    osvgpu_ringlog_escape packet;
    snapshot(&adapter, &packet);
    CHECK(packet.header.count == 64 && packet.header.last_sequence == 64);
    unsigned next[4] = {0};
    for (unsigned i = 0; i < 64; ++i) {
        const osvgpu_ringlog_record *record = &packet.records[i];
        CHECK(record->sequence == i + 1);
        CHECK(record->event == OSVGPU_RINGLOG_SUBMIT && record->a < 4);
        CHECK(record->b == next[record->a]++);
    }
    for (unsigned i = 0; i < 4; ++i)
        CHECK(next[i] == 16);
}

static void await_export_round(void)
{
    const int wait = pthread_barrier_wait(&writers_ready);
    CHECK(wait == 0 || wait == PTHREAD_BARRIER_SERIAL_THREAD);
}

static _Thread_local int export_in_progress;

static void acquire_for_export_test(PKSPIN_LOCK lock, PKIRQL old)
{
    if (lock == &osvgpu_ringlog_lock && export_in_progress) {
        /* Let the writer complete an append before the snapshot takes the lock. */
        await_export_round();
        await_export_round();
    }
    KeAcquireSpinLock(lock, old);
}

static void release_for_export_test(PKSPIN_LOCK lock, KIRQL old)
{
    KeReleaseSpinLock(lock, old);
    if (lock == &osvgpu_ringlog_lock && export_in_progress) {
        export_in_progress = 0;
        /* The exported header must still describe the snapshot taken under the lock. */
        await_export_round();
        await_export_round();
    }
}

static void *export_writer(void *arg)
{
    (void)arg;
    for (unsigned i = 0; i < 128; ++i) {
        await_export_round();
        osvgpu_ringlog_append(OSVGPU_RINGLOG_SUBMIT, 1, i);
        await_export_round();
    }
    return NULL;
}

static void test_concurrent_export(void)
{
    initialize();
    for (unsigned i = 0; i < 65; ++i)
        osvgpu_ringlog_append(OSVGPU_RINGLOG_SUBMIT, 0, i);

    pthread_t thread;
    CHECK(pthread_barrier_init(&writers_ready, NULL, 2) == 0);
    CHECK(pthread_create(&thread, NULL, export_writer, NULL) == 0);
    ring_copies = 0;
    for (unsigned i = 0; i < 64; ++i) {
        osvgpu_ringlog_escape packet;
        export_in_progress = 1;
        snapshot(&adapter, &packet);
        CHECK(packet.header.last_sequence == 66 + 2 * i);
        CHECK(packet.header.count == 64);
        const uint64_t first = packet.header.last_sequence - packet.header.count + 1;
        for (unsigned j = 0; j < packet.header.count; ++j)
            CHECK(packet.records[j].sequence == first + j);
    }
    CHECK(ring_copies == 128);
    CHECK(pthread_join(thread, NULL) == 0);
    CHECK(pthread_barrier_destroy(&writers_ready) == 0);
}

static void test_recovery_wrappers(void)
{
    const DRIVER_INITIALIZATION_DATA *table = initialize();
    NTSTATUS (APIENTRY *reset)(HANDLE, INOUT_PDXGKARG_RESETENGINE) =
        table->DxgkDdiResetEngine;
    NTSTATUS (APIENTRY *stop)(PVOID, D3DDDI_VIDEO_PRESENT_TARGET_ID,
                              PDXGK_DISPLAY_INFORMATION) =
        table->DxgkDdiStopDeviceAndReleasePostDisplayOwnership;
    DXGKARG_RESETENGINE reset_args = {.EngineOrdinal = 1};
    DXGK_DISPLAY_INFORMATION display = {0};
    CHECK(reset(&adapter, &reset_args) == STATUS_INVALID_PARAMETER);
    CHECK(stop(&adapter, 1, &display) == STATUS_INVALID_PARAMETER);

    osvgpu_ringlog_escape packet;
    snapshot(&adapter, &packet);
    CHECK(packet.header.count == 3);
    CHECK(packet.records[0].event == OSVGPU_RINGLOG_RESET && packet.records[0].a == 1);
    CHECK(packet.records[1].event == OSVGPU_RINGLOG_STOP_ENTER && packet.records[1].a == 1);
    CHECK(packet.records[2].event == OSVGPU_RINGLOG_STOP_RETURN && packet.records[2].a == 1);
    CHECK(packet.records[2].b == (ULONG)STATUS_INVALID_PARAMETER);
}

static void test_irql_and_cost(void)
{
    const DRIVER_INITIALIZATION_DATA *table = initialize();
    NTSTATUS (APIENTRY *submit)(HANDLE, IN_CONST_PDXGKARG_SUBMITCOMMAND) =
        table->DxgkDdiSubmitCommand;
    osvgpu_wddm_context invalid_context = {0};
    const DXGKARG_SUBMITCOMMAND submit_args = {
        .hContext = &invalid_context, .SubmissionFenceId = 29,
    };
    KSPIN_LOCK lock;
    KIRQL old;
    KeInitializeSpinLock(&lock);
    const unsigned long allocations = fake_calls(FAKE_FAULT_POOL);
    KeAcquireSpinLock(&lock, &old);
    CHECK(submit(&adapter, &submit_args) == STATUS_INVALID_PARAMETER);
    CHECK(fake_irql() == DISPATCH_LEVEL && fake_locks_held() == 1);
    osvgpu_ringlog_escape packet;
    const DXGKARG_ESCAPE args = request(&packet);
    CHECK(osvgpu_wddm_escape(&adapter, &args) == STATUS_ACCESS_DENIED);
    KeReleaseSpinLock(&lock, old);
    CHECK(fake_irql() == PASSIVE_LEVEL && fake_locks_held() == 0);
    CHECK(fake_calls(FAKE_FAULT_POOL) == allocations);

    snapshot(&adapter, &packet);
    CHECK(packet.header.count == 1);
    CHECK(packet.records[0].event == OSVGPU_RINGLOG_SUBMIT);
    CHECK(packet.records[0].a == 29 && packet.records[0].b == 0);
}

static void test_adapter_restart(void)
{
    const DRIVER_INITIALIZATION_DATA *table = initialize();
    NTSTATUS (NTAPI *stop)(PVOID) = table->DxgkDdiStopDevice;
    NTSTATUS (NTAPI *start)(PVOID, PDXGK_START_INFO, PDXGKRNL_INTERFACE,
                           PULONG, PULONG) = table->DxgkDdiStartDevice;
    NTSTATUS (APIENTRY *reset)(HANDLE) = table->DxgkDdiResetFromTimeout;
    NTSTATUS (NTAPI *add)(PDEVICE_OBJECT, PVOID *) = table->DxgkDdiAddDevice;
    NTSTATUS (NTAPI *remove)(PVOID) = table->DxgkDdiRemoveDevice;
    DEVICE_OBJECT pdo = {0};
    PVOID first = NULL, successor = NULL;
    CHECK(add(&pdo, &first) == STATUS_SUCCESS);
    CHECK(stop(first) == STATUS_SUCCESS);
    CHECK(remove(first) == STATUS_SUCCESS);
    CHECK(add(&pdo, &successor) == STATUS_SUCCESS);
    CHECK(reset(NULL) == STATUS_INVALID_PARAMETER);
    CHECK(start(successor, NULL, NULL, NULL, NULL) == STATUS_INVALID_PARAMETER);

    osvgpu_ringlog_escape packet;
    snapshot(successor, &packet);
    CHECK(packet.header.count == 5 && packet.header.last_sequence == 5);
    CHECK(packet.records[0].event == OSVGPU_RINGLOG_STOP_ENTER);
    CHECK(packet.records[1].event == OSVGPU_RINGLOG_STOP_RETURN);
    CHECK(packet.records[1].b == (ULONG)STATUS_SUCCESS);
    CHECK(packet.records[2].event == OSVGPU_RINGLOG_RESET && packet.records[2].a == 0);
    CHECK(packet.records[3].event == OSVGPU_RINGLOG_START_PHASE);
    CHECK(packet.records[3].b == (ULONG)STATUS_PENDING);
    CHECK(packet.records[4].b == (ULONG)STATUS_INVALID_PARAMETER);
    CHECK(remove(successor) == STATUS_SUCCESS);
    CHECK(fake_pool_live() == 0);
    fake_reset();
}

static void test_fault_before_worker(void)
{
    initialize();
    DEVICE_OBJECT pdo = {0};
    adapter.graphics_timeout_work_item = IoAllocateWorkItem(&pdo);
    CHECK(adapter.graphics_timeout_work_item != NULL);
    ExInitializeFastMutex(&adapter.escape_mutex);
    adapter.graphics_pending_fence_id = 55;
    ExInitializeFastMutex(&adapter.escape_mutex);

    KIRQL old;
    KeInitializeSpinLock(&adapter.graphics_submit_lock);
    KeAcquireSpinLock(&adapter.graphics_submit_lock, &old);
    osvgpu_wddm_queue_graphics_timeout_snapshot(&adapter, 1, 0, 0, 0, 1);
    KeReleaseSpinLock(&adapter.graphics_submit_lock, old);

    osvgpu_ringlog_escape packet;
    snapshot(&adapter, &packet);
    CHECK(packet.header.count == 1);
    CHECK(packet.records[0].event == OSVGPU_RINGLOG_FAULT);
    CHECK(packet.records[0].a == 55 && packet.records[0].b == (ULONG)STATUS_IO_TIMEOUT);
    CHECK(fake_run_work_items() == 1);
    IoFreeWorkItem(adapter.graphics_timeout_work_item);
    CHECK(fake_pool_live() == 0);
    fake_reset();
}

#include "../../src/um/osvgpu_ringlog_snapshot.h"

enum provider_reply { VALID, TRUNCATED, GARBLED, RESERVED, COUNT_MISMATCH };

static int32_t provider_query(void *context, osvgpu_ringlog_escape *packet, size_t capacity)
{
    const enum provider_reply reply = *(enum provider_reply *)context;
    const DXGKARG_ESCAPE args = {
        .pPrivateDriverData = packet,
        .PrivateDriverDataSize = (ULONG)capacity - (reply == TRUNCATED),
    };
    const NTSTATUS status = osvgpu_wddm_escape(&adapter, &args);
    if (reply == GARBLED || reply == COUNT_MISMATCH)
        packet->records[0].sequence++;
    if (reply == COUNT_MISMATCH)
        packet->header.last_sequence++;
    if (reply == RESERVED)
        packet->records[0].reserved = 1;
    return status;
}

static void test_provider_privilege(void)
{
    initialize();
    osvgpu_ringlog_append(OSVGPU_RINGLOG_SUBMIT, 42, 0);
    enum provider_reply reply = VALID;
    osvgpu_ringlog_escape packet;
    int32_t status;
    CHECK(ringlog_snapshot(provider_query, &reply, &packet, &status) == 64);
    CHECK(status == STATUS_SUCCESS);
    CHECK(packet.header.count == 1 && packet.records[0].a == 42);
    fake_set_privilege_granted(FALSE);
    CHECK(ringlog_snapshot(provider_query, &reply, &packet, &status) == 0);
    CHECK(status == STATUS_ACCESS_DENIED);
}

static void test_provider_malformed(void)
{
    initialize();
    osvgpu_ringlog_append(OSVGPU_RINGLOG_SUBMIT, 42, 0);
    osvgpu_ringlog_escape packet;
    enum provider_reply reply = TRUNCATED;
    int32_t status;
    CHECK(ringlog_snapshot(provider_query, &reply, &packet, &status) == 0);
    CHECK(status == STATUS_INVALID_PARAMETER);
    reply = GARBLED;
    CHECK(ringlog_snapshot(provider_query, &reply, &packet, &status) == 0);
    CHECK(status == STATUS_SUCCESS);
    reply = RESERVED;
    CHECK(ringlog_snapshot(provider_query, &reply, &packet, &status) == 0);
    CHECK(status == STATUS_SUCCESS);
    reply = COUNT_MISMATCH;
    CHECK(ringlog_snapshot(provider_query, &reply, &packet, &status) == 0);
    CHECK(status == STATUS_SUCCESS);
}

int main(int argc, char **argv)
{
    const ctest_case cases[] = {
        {"provider_privilege", test_provider_privilege, 0},
        {"provider_malformed", test_provider_malformed, 0},
        {"export_and_wrap", test_export_and_wrap, 0},
        {"sequence_rollover", test_sequence_rollover, 0},
        {"concurrent_export", test_concurrent_export, 0},
        {"recovery_wrappers", test_recovery_wrappers, 0},
        {"concurrent_writers", test_concurrent_writers, 0},
        {"irql_and_cost", test_irql_and_cost, 0},
        {"adapter_restart", test_adapter_restart, 0},
        {"fault_before_worker", test_fault_before_worker, 0},
    };
    return ctest_main("test_wddm_ringlog", cases, RTL_NUMBER_OF(cases), argc, argv);
}
