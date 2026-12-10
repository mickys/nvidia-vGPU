/* SPDX-License-Identifier: MIT */
#include <ntifs.h>

/* VA-history export and ring-log publication have separate suites. Keep this
 * fixture focused on timeout accounting, worker ordering and the receipt. */
static void timeout_ignore_va_history(const void *adapter)
{
    UNREFERENCED_PARAMETER(adapter);
}

static void timeout_ignore_ringlog(ULONG kind, ULONG fence, ULONG status)
{
    UNREFERENCED_PARAMETER(kind);
    UNREFERENCED_PARAMETER(fence);
    UNREFERENCED_PARAMETER(status);
}

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "timeout-miniport.inc"
#pragma GCC diagnostic pop

#include "ctest.h"
#include "fakewdk.h"

enum timing { BEFORE_FINAL_READ, AFTER_FINAL_READ, AFTER_OBSERVER_DRAINS };
static enum timing timing;
static osvgpu_wddm_adapter adapter;
static unsigned samples, sleeps, drains;
static ULONGLONG poll_time;
static IO_WORKITEM_ROUTINE *pending_timeout;

static void terminal_poll(void)
{
    CHECK(fake_locks_held() == 0);
    poll_time = fake_clock_100ns();
    osvgpu_wddm_graphics_completion_timer(adapter.graphics_completion_timer, &adapter);
    CHECK(fake_locks_held() == 0);
}

void __real_IoQueueWorkItem(PIO_WORKITEM, PIO_WORKITEM_ROUTINE, WORK_QUEUE_TYPE, PVOID);

void __wrap_IoQueueWorkItem(PIO_WORKITEM item, PIO_WORKITEM_ROUTINE routine,
                            WORK_QUEUE_TYPE queue, PVOID context)
{
    CHECK(queue == DelayedWorkQueue && context == &adapter);
    if (item == adapter.graphics_timeout_work_item) {
        /* Keep the timeout write pending across the live-state changes. */
        CHECK(!pending_timeout && fake_locks_held() == 1);
        pending_timeout = routine;
        return;
    }
    CHECK(item == adapter.graphics_snapshot_work_item);
    __real_IoQueueWorkItem(item, routine, queue, context);
}

NTSTATUS __real_KeDelayExecutionThread(KPROCESSOR_MODE, BOOLEAN, PLARGE_INTEGER);

NTSTATUS __wrap_KeDelayExecutionThread(KPROCESSOR_MODE mode, BOOLEAN alertable,
                                     PLARGE_INTEGER delay)
{
    CHECK(mode == KernelMode && !alertable && fake_locks_held() == 0);
    if (delay->QuadPart == -10000) {
        CHECK(adapter.graphics_timeout_work_pending && pending_timeout);
        PIO_WORKITEM_ROUTINE callback = pending_timeout;
        pending_timeout = NULL;
        ++drains;
        callback(NULL, &adapter);
    } else {
        CHECK(delay->QuadPart == -1000000);
        ++sleeps;
    }
    return __real_KeDelayExecutionThread(mode, alertable, delay);
}

NTSTATUS __real_ZwSetValueKey(HANDLE, PUNICODE_STRING, ULONG, ULONG, PVOID, ULONG);

NTSTATUS __wrap_ZwSetValueKey(HANDLE key, PUNICODE_STRING name, ULONG index,
                             ULONG type, PVOID data, ULONG size)
{
    if (name->Length == sizeof(L"WddmAsyncSnapshotCompletionSuccessCountTrace") - sizeof(WCHAR) &&
        !memcmp(name->Buffer, L"WddmAsyncSnapshotCompletionSuccessCountTrace", name->Length) &&
        samples == 49 && timing == BEFORE_FINAL_READ)
        terminal_poll();

    if (name->Length == sizeof(L"WddmAsyncSnapshotCompletionTimeoutCountTrace") - sizeof(WCHAR) &&
        !memcmp(name->Buffer, L"WddmAsyncSnapshotCompletionTimeoutCountTrace", name->Length)) {
        ++samples;
        ULONGLONG value;
        CHECK(type == REG_QWORD && size == sizeof(value));
        memcpy(&value, data, sizeof(value));
        CHECK(value == (samples == 50 && timing == BEFORE_FINAL_READ ? 1u : 0u));
        if (samples == 50 && timing == AFTER_FINAL_READ)
            terminal_poll();
    }

    if (name->Length == sizeof(L"WddmAsyncTerminalTimeoutTrace") - sizeof(WCHAR) &&
        !memcmp(name->Buffer, L"WddmAsyncTerminalTimeoutTrace", name->Length)) {
        CHECK(!fake_locks_held() && adapter.graphics_timeout_work_pending);
        CHECK(type == REG_BINARY && size == 64);
    }
    return __real_ZwSetValueKey(key, name, index, type, data, size);
}

static void check_timeout(enum timing when)
{
    timing = when;
    static ULONG push[(OSVGPU_GRAPHICS_SEMA_CPU_OFF + 0x20u) / sizeof(ULONG) + 1];
    static ULONG userd[OSVGPU_USERD_GPGET_OFF / sizeof(ULONG) + 1];
    push[RTL_NUMBER_OF(push) - 1] = 0xfeed;
    userd[RTL_NUMBER_OF(userd) - 1] = 10;
    fake_reset();
    adapter.graphics_push_page = (PUCHAR)push;
    adapter.graphics_userd_page = (PUCHAR)userd;
    adapter.graphics_snapshot_work_item = IoAllocateWorkItem(NULL);
    adapter.graphics_timeout_work_item = IoAllocateWorkItem(NULL);
    adapter.graphics_completion_timer = ExAllocateTimer(osvgpu_wddm_graphics_completion_timer,
                                                       &adapter, 0);
    CHECK(adapter.graphics_snapshot_work_item && adapter.graphics_timeout_work_item &&
          adapter.graphics_completion_timer);
    ExInitializeFastMutex(&adapter.escape_mutex);
    KeInitializeSpinLock(&adapter.graphics_submit_lock);
    adapter.graphics_completion_state = OSVGPU_COMPLETION_POLLING;
    adapter.graphics_submit_active = 1;
    adapter.graphics_queue_count = 3;
    adapter.graphics_queue_high_water = 7;
    adapter.graphics_pending_fence_id = UINT64_C(0x100000007);
    adapter.graphics_completed_fence_id = UINT64_C(0x100000006);
    adapter.graphics_last_submit_status = 42;
    adapter.graphics_submit_poll_count = 4999;
    adapter.graphics_submit_expected_gpget = 12;

    osvgpu_wddm_queue_graphics_snapshot(&adapter);
    CHECK(fake_run_work_items() == 1);
    if (when == AFTER_OBSERVER_DRAINS)
        terminal_poll();

    const char *receipt = "WddmAsyncTerminalTimeoutTrace";
    CHECK(samples == 50 && sleeps == 50 && !adapter.graphics_snapshot_work_queued);
    CHECK(adapter.graphics_timeout_work_pending && pending_timeout);
    CHECK(fake_registry_value_writes(receipt) == 0);
    CHECK(adapter.graphics_submit_active == 1 && adapter.graphics_queue_count == 3);
    CHECK(adapter.graphics_completion_timeout_count == 1);
    CHECK(adapter.graphics_escalation_attempts == 1);

    adapter.graphics_submit_active = 0;
    adapter.graphics_queue_count = 0;
    adapter.graphics_pending_fence_id = 0;
    osvgpu_wddm_wait_graphics_snapshot_workers(&adapter);
    CHECK(!adapter.graphics_timeout_work_pending && !pending_timeout);
    CHECK(sleeps == 50 && drains == 1 && fake_registry_value_writes(receipt) == 1);
    CHECK(fake_run_work_items() == 0);

    ULONG type, size;
    osvgpu_wddm_timeout_snapshot written;
    CHECK(fake_registry_value(receipt, &type, &written, sizeof(written), &size) == 0);
    CHECK(type == REG_BINARY && size == 64 && sizeof(written) == 64);
    CHECK(written.version == 1 && written.timeout_count == 1);
    CHECK(written.interrupt_time_100ns == poll_time);
    CHECK(written.pending_fence == UINT64_C(0x100000007));
    CHECK(written.completed_fence == UINT64_C(0x100000006));
    CHECK(written.poll_count == 5000 && written.semaphore == 0xfeed);
    CHECK(written.gpget == 10 && written.expected_gpget == 12);
    CHECK(written.queue_depth == 3 && written.queue_high_water == 7);
    CHECK(written.submit_active == 1 && written.last_submit_status == 42);

    IoFreeWorkItem(adapter.graphics_timeout_work_item);
    IoFreeWorkItem(adapter.graphics_snapshot_work_item);
    ExDeleteTimer(adapter.graphics_completion_timer, TRUE, TRUE, NULL);
    fake_reset();
}

static void before_final_read(void) { check_timeout(BEFORE_FINAL_READ); }
static void after_final_read(void) { check_timeout(AFTER_FINAL_READ); }
static void after_observer_drains(void) { check_timeout(AFTER_OBSERVER_DRAINS); }

static void check_teardown_path(char *source, const char *signature, int remove)
{
    char *start = strstr(source, signature);
    CHECK(start);
    char *end = strstr(start, "\n}");
    CHECK(end);
    *end = '\0';
    const char *stop = strstr(start, "osvgpu_wddm_stop_graphics_completion(adapter)");
    const char *drain = strstr(start, "osvgpu_wddm_wait_graphics_snapshot_workers(adapter)");
    const char *unmap = strstr(start, "osvgpu_wddm_unmap_bar(adapter)");
    CHECK(stop && drain && unmap && stop < drain && drain < unmap);
    if (remove) {
        const char *free_work = strstr(start, "IoFreeWorkItem(adapter->graphics_timeout_work_item)");
        const char *free_adapter = strstr(start, "ExFreePoolWithTag(adapter");
        CHECK(free_work && free_adapter && unmap < free_work && free_work < free_adapter);
    }
    *end = '\n';
}

static void teardown_order(void)
{
    char *source = ctest_read_file(ctest_path("src/kmd/wddm.c"), NULL);
    check_teardown_path(source, "static NTSTATUS NTAPI osvgpu_wddm_stop_device(", 0);
    check_teardown_path(source, "static NTSTATUS NTAPI osvgpu_wddm_remove_device(", 1);
    free(source);
}

int main(int argc, char **argv)
{
    const ctest_case cases[] = {
        {"teardown_order", teardown_order, 0},
        {"before_final_read", before_final_read, 0},
        {"after_final_read", after_final_read, 0},
        {"after_observer_drains", after_observer_drains, 0},
    };
    return ctest_main("test_timeout_snapshot", cases, RTL_NUMBER_OF(cases), argc, argv);
}
