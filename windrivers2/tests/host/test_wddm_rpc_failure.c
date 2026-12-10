/* SPDX-License-Identifier: MIT */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../../src/kmd/wddm.c"
#pragma GCC diagnostic pop

#include <dirent.h>
#include <regex.h>

#include "fakewdk.h"
#include "ctest.h"

enum { TEST_FUNCTION = 76, TEST_LENGTH = 48, TEST_SEQUENCE = 21 };

static osvgpu_wddm_adapter adapter;
static fake_rm_device device;
static struct {
    fake_rm_action action;
    ULONG results[3], token;
    unsigned silent_from, calls, frees;
    unsigned initial_zero_tokens, token_queries;
    ULONG token_sequence;
    ULONGLONG va;
    BOOLEAN bad_ack;
} host;

#define records() fake_registry_value_writes("RpcFailureTrace")

static fake_rm_action reply(void *context, const fake_rm_request *request, ULONG *result)
{
    (void)context;
    const unsigned call = host.calls++;
    ULONG *words = (ULONG *)request->message;

    if (request->function == OSVGPU_FN_FREE)
        ++host.frees;
    if (host.silent_from && host.calls >= host.silent_from)
        return FAKE_RM_NO_REPLY;
    if (host.action == FAKE_RM_NO_REPLY)
        return host.action;

    *result = call < RTL_NUMBER_OF(host.results) ? host.results[call] : 0;
    words[9] = 0xc0de0001u;
    words[10] = host.token;
    if (request->function == OSVGPU_FN_CTRL_GET_WORK_SUBMIT_TOKEN) {
        CHECK(!host.token_queries || host.token_sequence != words[6]);
        host.token_sequence = words[6];
        if (++host.token_queries <= host.initial_zero_tokens)
            words[10] = 0;
    }
    for (unsigned i = 11; i < 16; ++i)
        words[i] = i;
    if (request->function == OSVGPU_FN_ALLOC_VIRTMEM)
        memcpy(request->message + 32 + 0x40, &host.va, sizeof(host.va));
    if (host.bad_ack)
        ((ULONG *)device.recv_page)[3] = 1; /* Reject the misaligned index. */
    return host.action;
}

static ULONGLONG now(void)
{
    LARGE_INTEGER time;
    KeQuerySystemTimePrecise(&time);
    return (ULONGLONG)time.QuadPart;
}

static void reset(void)
{
    CHECK(!fake_locks_held() && fake_irql() == PASSIVE_LEVEL);
    if (device.bar0)
        fake_rm_detach(&device);
    fake_reset();
    memset(&adapter, 0, sizeof(adapter));
    memset(&host, 0, sizeof(host));
    host.va = 0x123400000ull;
    fake_rm_attach(&device, reply, NULL);
    adapter.bar0 = device.bar0;
    adapter.bar0_length = device.bar0_bytes;
    adapter.send_page = device.send_page;
    adapter.recv_page = device.recv_page;
    adapter.message_page = device.message_page;
    ExInitializeFastMutex(&adapter.rpc_mutex);
    ExInitializeFastMutex(&adapter.escape_mutex);
    osvgpu_wddm_start_attempt_id = 3;
    fake_clock_advance_100ns(1000);
}

static void read_registry(const char *name, ULONG type, void *data, ULONG bytes)
{
    ULONG actual_type, actual_bytes;
    CHECKF(!fake_registry_value(name, &actual_type, data, bytes, &actual_bytes),
           "%s absent", name);
    CHECK(actual_type == type && actual_bytes == bytes);
}

static osvgpu_wddm_rpc_failure failure(void)
{
    osvgpu_wddm_rpc_failure record;
    CHECK(records() == 1);
    read_registry("RpcFailureTrace", REG_BINARY, &record, sizeof(record));
    return record;
}

static void check_record(const osvgpu_wddm_rpc_failure *record, ULONG step,
                         ULONG function, ULONG length, ULONG sequence)
{
    CHECKF(record->step == step, "expected step %lu, got %lu",
           (unsigned long)step, (unsigned long)record->step);
    CHECK(record->version == 2 && !record->reserved);
    CHECK(record->function == function && record->length == length && record->sequence == sequence);
    CHECK(record->start_attempt == (ULONG)osvgpu_wddm_start_attempt_id);
    CHECK(record->time_100ns == now());
}

static NTSTATUS exchange(void)
{
    ULONG *message = device.message_page;
    const ULONG header[] = {
        OSVGPU_RPC_VERSION_V03_00, OSVGPU_RPC_SIGNATURE, TEST_LENGTH,
        TEST_FUNCTION, OSVGPU_RPC_RESULT_PENDING, 0, TEST_SEQUENCE, 0,
    };
    if (!adapter.rpc_poisoned)
        memcpy(message, header, sizeof(header));
    const unsigned locks = fake_locks_held();
    const KIRQL irql = fake_irql();
    const NTSTATUS status = osvgpu_wddm_rpc_exchange(&adapter, TEST_FUNCTION,
                                                     TEST_LENGTH, TEST_SEQUENCE);
    CHECK(fake_irql() == irql && fake_locks_held() == locks);
    return status;
}

static void test_success_refusal_unmapped(void)
{
    reset();
    CHECK(exchange() == STATUS_SUCCESS && !records() && !adapter.rpc_poisoned);
    CHECK(((ULONG *)device.recv_page)[3] == ((ULONG *)device.recv_page)[2]);

    reset();
    host.results[0] = 0x1a;
    CHECK(exchange() == STATUS_UNSUCCESSFUL && !records() && !adapter.rpc_poisoned);

    reset();
    adapter.bar0 = NULL;
    adapter.bar0_length = 0;
    CHECK(exchange() == STATUS_DEVICE_NOT_READY && !records() && !adapter.rpc_poisoned);
    for (unsigned i = 0; i < PAGE_SIZE / sizeof(ULONG); ++i)
        CHECK(!((ULONG *)device.send_page)[i]);
}

static void inject_exchange_failure(ULONG step)
{
    ULONG *send = device.send_page;
    switch (step) {
    case OSVGPU_RPC_FAILED_DESCRIPTOR:
        fake_override_physical_address(device.message_page, -1);
        break;
    case OSVGPU_RPC_FAILED_NOT_CONSUMED:
        send[2] = 8; /* A previous request remains outstanding. */
        break;
    case OSVGPU_RPC_FAILED_SEND_RING:
        send[2] = send[3] = 1; /* At rest but misaligned. */
        break;
    case OSVGPU_RPC_FAILED_STORES:
        adapter.bar0_length = 4;
        break;
    case OSVGPU_RPC_FAILED_NO_REPLY:
        host.action = FAKE_RM_NO_REPLY;
        break;
    case OSVGPU_RPC_FAILED_REPLY_HEADER:
        host.action = FAKE_RM_BAD_HEADER;
        break;
    case OSVGPU_RPC_FAILED_ACK:
        host.bad_ack = TRUE;
        break;
    default:
        ctest_fail("unsupported exchange failure");
    }
}

static void check_exchange_snapshot(ULONG step, const osvgpu_wddm_rpc_failure *record)
{
    if (step == OSVGPU_RPC_FAILED_SEND_RING)
        CHECK(record->send_put == 1 && record->send_get == 1);
    if (step == OSVGPU_RPC_FAILED_NO_REPLY)
        CHECK(record->waited_us >= OSVGPU_RPC_TIMEOUT_US);
    if (step == OSVGPU_RPC_FAILED_REPLY_HEADER)
        CHECK(record->reply[3] == TEST_FUNCTION && record->reply[6] == TEST_SEQUENCE + 1 &&
              record->reply[9] == 0xc0de0001u && record->reply[15] == 15);
    if (step == OSVGPU_RPC_FAILED_ACK)
        CHECK(record->reply[6] == TEST_SEQUENCE && record->reply[11] == 11);
}

static void test_poisoned_once(void)
{
    for (ULONG step = OSVGPU_RPC_FAILED_DESCRIPTOR; step <= OSVGPU_RPC_FAILED_ACK; ++step) {
        reset();
        inject_exchange_failure(step);
        CHECK(exchange() == STATUS_DEVICE_PROTOCOL_ERROR);
        CHECK(adapter.rpc_poisoned && !adapter.rpc_failure_waiting);
        const osvgpu_wddm_rpc_failure record = failure();
        check_record(&record, step, TEST_FUNCTION, TEST_LENGTH, TEST_SEQUENCE);
        check_exchange_snapshot(step, &record);
        CHECK(exchange() == STATUS_DEVICE_PROTOCOL_ERROR && records() == 1);
    }

    /* A different start has its own stamp, including on the timeout path. */
    reset();
    osvgpu_wddm_start_attempt_id = 4;
    fake_clock_advance_100ns(1000);
    inject_exchange_failure(OSVGPU_RPC_FAILED_NO_REPLY);
    CHECK(exchange() == STATUS_DEVICE_PROTOCOL_ERROR);
    const osvgpu_wddm_rpc_failure record = failure();
    check_record(&record, OSVGPU_RPC_FAILED_NO_REPLY, TEST_FUNCTION, TEST_LENGTH, TEST_SEQUENCE);
}

static void check_capture_reply(void)
{
    const ULONG steps[] = {
        0, OSVGPU_RPC_FAILED_NO_REPLY, OSVGPU_RPC_FAILED_REPLY_HEADER, OSVGPU_RPC_FAILED_ACK, 0,
    };
    for (unsigned scenario = 0; scenario < RTL_NUMBER_OF(steps); ++scenario) {
        reset();
        osvgpu_capture_probe_result result = {0};
        adapter.capture_result = &result;
        adapter.capture_rpc_thread = scenario == 4 ? NULL : PsGetCurrentThread();
        host.results[0] = 0x1a;
        if (steps[scenario])
            inject_exchange_failure(steps[scenario]);
        CHECK(exchange() == (steps[scenario] ? STATUS_DEVICE_PROTOCOL_ERROR : STATUS_UNSUCCESSFUL));
        if (scenario == 4) {
            CHECK(!result.rpc_count);
            continue;
        }
        CHECK(result.rpc_count == 1 && result.rpc[0].function == TEST_FUNCTION &&
              result.rpc[0].sequence == TEST_SEQUENCE);
        CHECK(result.rpc[0].failure_step == steps[scenario]);
        CHECK(result.rpc[0].sampled == (scenario != 1));
        CHECK(result.rpc[0].header[4] == (scenario == 1 ? 0u : 0x1au));
        if (result.rpc[0].sampled)
            CHECK(result.rpc[0].header[6] == TEST_SEQUENCE + (scenario == 2));
    }
}

static void test_token_refusal(void)
{
    const ULONG tokens[] = {0, 0x100, 24};
    for (unsigned i = 0; i < RTL_NUMBER_OF(tokens); ++i) {
        reset();
        adapter.ce_stage = 6;
        host.token = tokens[i];
        osvgpu_wddm_start_attempt_id = 5 + (LONG)i;
        fake_clock_advance_100ns(2000 + i);
        const BOOLEAN valid = i == 2;
        if (valid)
            fake_fault_once(FAKE_FAULT_CONTIGUOUS, 1); /* Stop at stage 7. */
        CHECK(osvgpu_wddm_setup_ce_channel(&adapter) ==
              (valid ? STATUS_INSUFFICIENT_RESOURCES : STATUS_DEVICE_PROTOCOL_ERROR));
        CHECK(!records() && !adapter.rpc_poisoned);
        CHECK(adapter.ce_stage == (valid ? 7u : 6u));
        CHECK(adapter.ce_work_token == (valid ? tokens[i] : 0));
        CHECK(fake_registry_value_writes("CeWorkTokenTrace") == 1);
        ULONGLONG traced_token;
        read_registry("CeWorkTokenTrace", REG_QWORD, &traced_token, sizeof(traced_token));
        CHECK(traced_token == tokens[i]);
        CHECK(fake_registry_value_writes("CeTokenRefusalTrace") == (valid ? 0u : 1u));
        if (!valid) {
            osvgpu_wddm_ce_token_refusal refusal;
            read_registry("CeTokenRefusalTrace", REG_BINARY, &refusal, sizeof(refusal));
            CHECK(refusal.version == 2 && refusal.start_attempt == 5 + i &&
                  refusal.time_100ns == now());
            CHECK(refusal.reply[3] == OSVGPU_FN_CTRL_GET_WORK_SUBMIT_TOKEN &&
                  refusal.reply[6] == host.token_sequence && refusal.reply[10] == tokens[i] &&
                  refusal.reply[15] == 15);
        }
    }
}

static ULONGLONG token_trace(const char *name)
{
    ULONGLONG value;
    read_registry(name, REG_QWORD, &value, sizeof(value));
    return value;
}

static void test_token_retry_recovers(void)
{
    reset();
    adapter.ce_stage = 6;
    host.initial_zero_tokens = 3;
    host.token = 24;
    host.va = OSVGPU_CE_PUSH_GPU_OFFSET;
    const ULONGLONG before = now();

    const NTSTATUS status = osvgpu_wddm_setup_ce_channel(&adapter);
    if (adapter.ce_push_page != NULL)
        MmFreeContiguousMemory(adapter.ce_push_page);
    CHECK(status == STATUS_SUCCESS);
    CHECK(adapter.ce_stage == 10 && adapter.ce_work_token == 24);
    CHECK(host.token_queries == 4 && now() - before >= 1500000ull);
    CHECK(token_trace("CeWorkTokenAttemptsTrace") == 4);
    CHECK(token_trace("CeWorkTokenFirstTrace") == 0);
    CHECK(token_trace("CeWorkTokenLastTrace") == 24);
    CHECK(token_trace("CeWorkTokenTrace") == 24);
    CHECK(!fake_registry_value_writes("CeTokenRefusalTrace") && !records());
}

static void test_token_retry_exhausted(void)
{
    reset();
    adapter.ce_stage = 6;
    const ULONGLONG before = now();

    CHECK(osvgpu_wddm_setup_ce_channel(&adapter) == (NTSTATUS)0xc0000186u);
    CHECK(adapter.ce_stage == 6 && adapter.ce_work_token == 0);
    CHECK(host.token_queries == 10 && now() - before >= 4500000ull);
    CHECK(token_trace("CeWorkTokenAttemptsTrace") == 10);
    CHECK(token_trace("CeWorkTokenFirstTrace") == 0);
    CHECK(token_trace("CeWorkTokenLastTrace") == 0);
    CHECK(!adapter.rpc_poisoned && !records());
}

static NTSTATUS guest_info(void)
{
    adapter.send_pfn = 0x111;
    adapter.recv_pfn = 0x222;
    const NTSTATUS status = osvgpu_wddm_rpc_guest_info(&adapter);
    CHECK(!fake_locks_held());
    return status;
}

static NTSTATUS failed_delay(void) { return STATUS_UNSUCCESSFUL; }

static void bootstrap_failed(ULONG step, NTSTATUS expected)
{
    CHECK(guest_info() == expected);
    const osvgpu_wddm_rpc_failure record = failure();
    check_record(&record, step, OSVGPU_FN_SET_GUEST_SYSTEM_INFO, OSVGPU_GUEST_INFO_MESSAGE, 1);
    CHECK(!record.waited_us && adapter.message_published && !adapter.guest_info_complete);
    CHECK(guest_info() == STATUS_IO_TIMEOUT && records() == 1);
}

static void check_guest_info(void)
{
    reset();
    CHECK(guest_info() == STATUS_SUCCESS && !records() && !adapter.rpc_poisoned);

    reset();
    adapter.bar0 = NULL;
    CHECK(guest_info() == STATUS_DEVICE_NOT_READY && !records() && !adapter.rpc_poisoned);

    reset();
    adapter.rings_published = TRUE;
    adapter.bar0_length = 4;
    bootstrap_failed(OSVGPU_RPC_POISONED_BOOTSTRAP_SEND, STATUS_DATA_ERROR);

    reset();
    fake_set_delay_hook(failed_delay);
    bootstrap_failed(OSVGPU_RPC_POISONED_BOOTSTRAP_SEND, STATUS_UNSUCCESSFUL);

    reset();
    host.action = FAKE_RM_NO_REPLY;
    bootstrap_failed(OSVGPU_RPC_POISONED_BOOTSTRAP_NO_REPLY, STATUS_IO_TIMEOUT);

    reset();
    host.action = FAKE_RM_BAD_HEADER;
    bootstrap_failed(OSVGPU_RPC_POISONED_BOOTSTRAP_REPLY, STATUS_DEVICE_PROTOCOL_ERROR);
    CHECK(failure().reply[6] == 2);

    reset();
    host.bad_ack = TRUE;
    bootstrap_failed(OSVGPU_RPC_POISONED_BOOTSTRAP_ACK, STATUS_DEVICE_PROTOCOL_ERROR);
}

enum { ALLOC_SEQUENCE = 0x1001, MAP_SEQUENCE, FREE_SEQUENCE };

static NTSTATUS dynamic_map(ULONG memory, ULONGLONG *va)
{
    return osvgpu_wddm_map_dynamic_system_page(&adapter, memory, 0xcafe0001u, va);
}

static void recorded(ULONG step, ULONG function, ULONG length, ULONG sequence)
{
    CHECK(!fake_locks_held() && adapter.rpc_poisoned && !adapter.rpc_failure_waiting);
    const osvgpu_wddm_rpc_failure record = failure();
    check_record(&record, step, function, length, sequence);
    CHECK(!record.waited_us);
}

static void check_dynamic_map(void)
{
    ULONGLONG va = 0;

    reset();
    CHECK(dynamic_map(0xbeef0001u, &va) == STATUS_SUCCESS && va == host.va);
    CHECK(!records() && !adapter.rpc_poisoned && host.calls == 2);

    reset();
    host.results[0] = 0x1a;
    CHECK(dynamic_map(0xbeef0001u, &va) == STATUS_UNSUCCESSFUL);
    CHECK(!records() && !adapter.rpc_poisoned);

    reset();
    host.va += 0x800;
    CHECK(dynamic_map(0xbeef0001u, &va) == STATUS_DEVICE_PROTOCOL_ERROR);
    recorded(OSVGPU_RPC_POISONED_MAP_ADDRESS, OSVGPU_FN_ALLOC_VIRTMEM,
             OSVGPU_VIRTMEM_MESSAGE, ALLOC_SEQUENCE);

    reset();
    CHECK(dynamic_map(0, &va) == STATUS_DATA_ERROR);
    recorded(OSVGPU_RPC_POISONED_MAP_ENCODE, OSVGPU_FN_MAP_MEMORY_DMA,
             OSVGPU_MAP_DMA_MESSAGE, MAP_SEQUENCE);

    reset();
    host.results[1] = 0x1f;
    CHECK(dynamic_map(0xbeef0001u, &va) == STATUS_UNSUCCESSFUL);
    recorded(OSVGPU_RPC_POISONED_MAP_FAILED, OSVGPU_FN_MAP_MEMORY_DMA,
             OSVGPU_MAP_DMA_MESSAGE, MAP_SEQUENCE);
    const osvgpu_wddm_rpc_failure record = failure();
    CHECK(record.reply[3] == OSVGPU_FN_MAP_MEMORY_DMA && record.reply[4] == 0x1f &&
          record.reply[6] == MAP_SEQUENCE);

    reset();
    host.silent_from = 2;
    CHECK(dynamic_map(0xbeef0001u, &va) == STATUS_DEVICE_PROTOCOL_ERROR);
    CHECK(adapter.rpc_poisoned && !fake_locks_held());
    const osvgpu_wddm_rpc_failure timeout = failure();
    check_record(&timeout, OSVGPU_RPC_FAILED_NO_REPLY, OSVGPU_FN_MAP_MEMORY_DMA,
                 OSVGPU_MAP_DMA_MESSAGE, MAP_SEQUENCE);
}

static NTSTATUS alias_map(ULONGLONG *va)
{
    return osvgpu_wddm_map_compute_alias(&adapter, OSVGPU_COMPUTE_PROCESS_HANDLE_BASE | 1u,
        0xbeef0002u, OSVGPU_COMPUTE_PROCESS_HANDLE_BASE | 2u, 4096, 0, va);
}

static void check_alias_free(void)
{
    ULONGLONG va = 0;

    reset();
    CHECK(alias_map(&va) == STATUS_SUCCESS && va == host.va && !host.frees && !records());

    reset();
    host.results[1] = 0x1f;
    CHECK(alias_map(&va) == STATUS_UNSUCCESSFUL && host.frees == 1);
    CHECK(!records() && !adapter.rpc_poisoned);

    reset();
    host.results[1] = 0x1f;
    host.results[2] = 0x1a;
    CHECK(alias_map(&va) == STATUS_UNSUCCESSFUL && host.frees == 1);
    recorded(OSVGPU_RPC_POISONED_ALIAS_FREE, OSVGPU_FN_FREE, 0, 0);

    reset();
    host.results[1] = 0x1f;
    host.silent_from = 3;
    CHECK(alias_map(&va) == STATUS_UNSUCCESSFUL && host.frees == 1 && adapter.rpc_poisoned);
    const osvgpu_wddm_rpc_failure record = failure();
    check_record(&record, OSVGPU_RPC_FAILED_NO_REPLY, OSVGPU_FN_FREE,
                 OSVGPU_FREE_MESSAGE, FREE_SEQUENCE);
}

static ULONG userd[PAGE_SIZE / 4], gpfifo[PAGE_SIZE / 4], push[PAGE_SIZE / 4],
    system_page[PAGE_SIZE / 4], destination[PAGE_SIZE / 4];
static ULONG copy_bar[OSVGPU_USERMODE_DOORBELL / 4u + 1u];
static const ULONG copy_data[] = {1, 2, 3, 4};

static NTSTATUS complete_copy(void)
{
    CHECK(copy_bar[OSVGPU_USERMODE_DOORBELL / 4] == 24);
    CHECK(userd[OSVGPU_USERD_GPPUT_OFF / 4] == 1);
    CHECK(!memcmp(system_page, copy_data, sizeof(copy_data)));
    memcpy(destination, system_page, sizeof(copy_data));
    push[OSVGPU_CE_DMA_SEMA_CPU / 4] = OSVGPU_CE_DMA_SEMA_C;
    userd[OSVGPU_USERD_GPGET_OFF / 4] = userd[OSVGPU_USERD_GPPUT_OFF / 4];
    return STATUS_SUCCESS;
}

static NTSTATUS copy(void)
{
    ULONG output[RTL_NUMBER_OF(copy_data)] = {0};

    memset(userd, 0, sizeof(userd));
    memset(push, 0, sizeof(push));
    copy_bar[OSVGPU_USERMODE_DOORBELL / 4] = 0;
    adapter.bar0 = (PUCHAR)copy_bar;
    adapter.bar0_length = sizeof(copy_bar);
    adapter.ce_stage = 10;
    adapter.ce_work_token = 24;
    adapter.ce_userd_page = userd;
    adapter.ce_gpfifo_page = gpfifo;
    adapter.ce_push_page = push;
    adapter.system_memory_page = system_page;
    adapter.destination_page = destination;
    adapter.system_gpu_va = 0x100000000ull;
    adapter.destination_gpu_va = 0x100001000ull;
    const NTSTATUS status = osvgpu_wddm_run_copy_locked(&adapter, adapter.system_gpu_va,
                                                       copy_data, output, sizeof(output));
    CHECK(!fake_locks_held());
    if (NT_SUCCESS(status))
        CHECK(!memcmp(copy_data, output, sizeof(output)));
    return status;
}

static void check_copy(void)
{
    reset();
    fake_set_delay_hook(complete_copy);
    CHECK(copy() == STATUS_SUCCESS && adapter.copy_complete && !records() && !adapter.rpc_poisoned);

    reset();
    CHECK(copy() == STATUS_IO_TIMEOUT && !adapter.copy_complete);
    recorded(OSVGPU_RPC_POISONED_COPY, 0, 0, 0);
}

static void hold_escape(void) { ExAcquireFastMutex(&adapter.escape_mutex); }
static void drop_escape(void) { osvgpu_wddm_escape_unlock(&adapter); }

static void nothing_more(void)
{
    hold_escape();
    drop_escape();
    CHECK(records() == 1 && !adapter.rpc_failure_waiting && !fake_locks_held());
}

static void recorded_after_unlock(ULONG step)
{
    CHECK(exchange() == STATUS_DEVICE_PROTOCOL_ERROR);
    CHECK(adapter.rpc_poisoned && !records() && adapter.rpc_failure_waiting);
    const osvgpu_wddm_rpc_failure pending = adapter.rpc_failure;
    check_record(&pending, step, TEST_FUNCTION, TEST_LENGTH, TEST_SEQUENCE);
    CHECK(exchange() == STATUS_DEVICE_PROTOCOL_ERROR && !records());

    fake_clock_advance_100ns(4000);
    osvgpu_wddm_start_attempt_id = 9;
    memset(device.message_page, 0xa5, PAGE_SIZE);
    ((ULONG *)device.send_page)[2] = ((ULONG *)device.send_page)[3] = 0x70;
    drop_escape();
    const osvgpu_wddm_rpc_failure record = failure();
    CHECK(!memcmp(&record, &pending, sizeof(record)));
    check_exchange_snapshot(step, &record);
    nothing_more();
}

static void check_under_escape_mutex(void)
{
    ULONGLONG va = 0;

    reset();
    hold_escape();
    CHECK(exchange() == STATUS_SUCCESS);
    drop_escape();
    CHECK(!records() && !adapter.rpc_failure_waiting);

    for (ULONG step = OSVGPU_RPC_FAILED_DESCRIPTOR; step <= OSVGPU_RPC_FAILED_ACK; ++step) {
        reset();
        inject_exchange_failure(step);
        hold_escape();
        recorded_after_unlock(step);
    }

    reset();
    host.va += 0x800;
    hold_escape();
    CHECK(dynamic_map(0xbeef0001u, &va) == STATUS_DEVICE_PROTOCOL_ERROR && !records());
    drop_escape();
    recorded(OSVGPU_RPC_POISONED_MAP_ADDRESS, OSVGPU_FN_ALLOC_VIRTMEM,
             OSVGPU_VIRTMEM_MESSAGE, ALLOC_SEQUENCE);
    nothing_more();

    reset();
    host.results[1] = 0x1f;
    host.results[2] = 0x1a;
    hold_escape();
    CHECK(alias_map(&va) == STATUS_UNSUCCESSFUL && host.frees == 1 && !records());
    drop_escape();
    recorded(OSVGPU_RPC_POISONED_ALIAS_FREE, OSVGPU_FN_FREE, 0, 0);
    nothing_more();

    reset();
    host.silent_from = 2;
    hold_escape();
    CHECK(dynamic_map(0xbeef0001u, &va) == STATUS_DEVICE_PROTOCOL_ERROR);
    osvgpu_wddm_poison_rpc(&adapter, OSVGPU_RPC_POISONED_COPY, 0, 0, 0);
    CHECK(!records());
    drop_escape();
    const osvgpu_wddm_rpc_failure record = failure();
    check_record(&record, OSVGPU_RPC_FAILED_NO_REPLY, OSVGPU_FN_MAP_MEMORY_DMA,
                 OSVGPU_MAP_DMA_MESSAGE, MAP_SEQUENCE);

    FAST_MUTEX other_mutex;
    reset();
    host.action = FAKE_RM_NO_REPLY;
    ExInitializeFastMutex(&other_mutex);
    ExAcquireFastMutex(&other_mutex);
    hold_escape();
    CHECK(exchange() == STATUS_DEVICE_PROTOCOL_ERROR);
    drop_escape();
    CHECK(!records() && adapter.rpc_failure_waiting);
    ExReleaseFastMutex(&other_mutex);
    hold_escape();
    drop_escape();
    CHECK(failure().step == OSVGPU_RPC_FAILED_NO_REPLY);
    nothing_more();
}

/* The scan inspects source text for an escape before the deferred trace is
 * written. It never uses the text to construct code for the test binary. */
static void remove_comments(char *code)
{
    char *out = code;
    for (const char *in = code; *in;) {
        if (in[0] == '/' && in[1] == '*') {
            in += 2;
            while (*in && !(in[0] == '*' && in[1] == '/')) {
                if (*in == '\n')
                    *out++ = '\n';
                ++in;
            }
            if (*in)
                in += 2;
        } else if (in[0] == '/' && in[1] == '/') {
            while (*in && *in != '\n')
                ++in;
        } else {
            *out++ = *in++;
        }
    }
    *out = '\0';
}

static void test_escape_mutex_release(void)
{
    regex_t name, allowed, release, unlock;
    CHECK(!regcomp(&name, "(^|[^[:alnum:]_])escape_mutex([^[:alnum:]_]|$)", REG_EXTENDED));
    CHECK(!regcomp(&allowed, "^[[:space:]]*(FAST_MUTEX escape_mutex;|"
        "Ex(Acquire|Initialize)FastMutex\\(&([[:alnum:]_]+->)*escape_mutex\\);)[[:space:]]*$",
        REG_EXTENDED));
    CHECK(!regcomp(&release, "^[[:space:]]*ExReleaseFastMutex\\(&adapter->escape_mutex\\);"
                            "[[:space:]]*$", REG_EXTENDED));
    /* The definition ends at its first column-zero closing brace. */
    CHECK(!regcomp(&unlock, "\nstatic void osvgpu_wddm_escape_unlock\\([^;{]*\\{",
                   REG_EXTENDED));

    DIR *dir = opendir(ctest_path("src/kmd"));
    CHECK(dir != NULL);
    unsigned releases = 0;
    for (struct dirent *entry; (entry = readdir(dir));) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
            continue;
        char relative[sizeof("src/kmd/") + sizeof(entry->d_name)];
        snprintf(relative, sizeof(relative), "src/kmd/%.255s", entry->d_name);
        char *code = ctest_read_file(ctest_path(relative), NULL);
        remove_comments(code);

        char *start = NULL, *end = NULL;
        if (!strcmp(entry->d_name, "wddm.c")) {
            regmatch_t match;
            CHECK(!regexec(&unlock, code, 1, &match, 0));
            start = code + match.rm_so;
            end = strstr(code + match.rm_eo, "\n}");
            CHECK(end != NULL);
        }

        unsigned number = 0;
        for (char *line = code, *next; line; line = next) {
            ++number;
            next = strchr(line, '\n');
            if (next)
                *next++ = '\0';
            if (regexec(&name, line, 0, NULL, 0) || !regexec(&allowed, line, 0, NULL, 0))
                continue;
            CHECKF(!regexec(&release, line, 0, NULL, 0) &&
                   start && line > start && line <= end,
                   "%.120s:%u: unexpected use of escape_mutex: %.110s", relative, number, line);
            ++releases;
        }
        free(code);
    }
    closedir(dir);
    regfree(&unlock);
    regfree(&release);
    regfree(&allowed);
    regfree(&name);
    CHECK(releases == 1);
}

static const ctest_case cases[] = {
    {"test_escape_mutex_release", test_escape_mutex_release, 0},
    {"check_capture_reply", check_capture_reply, 0},
    {"test_success_refusal_unmapped", test_success_refusal_unmapped, 0},
    {"test_poisoned_once", test_poisoned_once, 0},
    {"test_token_refusal", test_token_refusal, 0},
    {"test_token_retry_recovers", test_token_retry_recovers, 0},
    {"test_token_retry_exhausted", test_token_retry_exhausted, 0},
    {"check_guest_info", check_guest_info, 0},
    {"check_dynamic_map", check_dynamic_map, 0},
    {"check_alias_free", check_alias_free, 0},
    {"check_copy", check_copy, 0},
    {"check_under_escape_mutex", check_under_escape_mutex, 0},
};

static void report_fake_failure(const char *message) { ctest_fail("%s", message); }

int main(int argc, char **argv)
{
    fake_fatal_hook = report_fake_failure;
    return ctest_main("test_wddm_rpc_failure", cases, RTL_NUMBER_OF(cases), argc, argv);
}
