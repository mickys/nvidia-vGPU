/* SPDX-License-Identifier: MIT */
#include "fakewdk.h"
#include "ctest.h"

static void lifecycle_write_register(volatile ULONG *reg, ULONG value);
static PEX_TIMER lifecycle_allocate_timer(PEXT_CALLBACK callback, PVOID context, ULONG attributes);
static BOOLEAN lifecycle_delete_timer(PEX_TIMER timer, BOOLEAN cancel, BOOLEAN wait,
                                      PEXT_DELETE_PARAMETERS parameters);
static void lifecycle_unmap(PVOID address, SIZE_T bytes);
static void lifecycle_free_work_item(PIO_WORKITEM item);

#define WRITE_REGISTER_ULONG lifecycle_write_register
#define ExAllocateTimer lifecycle_allocate_timer
#define ExDeleteTimer lifecycle_delete_timer
#define MmUnmapIoSpace lifecycle_unmap
#define IoFreeWorkItem lifecycle_free_work_item
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "lifecycle-miniport.inc"
#pragma GCC diagnostic pop
#undef WRITE_REGISTER_ULONG
#undef ExAllocateTimer
#undef ExDeleteTimer
#undef MmUnmapIoSpace
#undef IoFreeWorkItem

static fake_rm_device device, owned_device;
static DXGKRNL_INTERFACE interface;
static fake_rm_action reply_action, free_action;
static ULONG *host_message;
static const ULONG texture_memory_handle = 0xc1d20001u;
static ULONG free_result;
static unsigned setup_stage, bar_writes, post_starts;

static unsigned timer_creates, timer_deletes, bar_unmaps, work_items_freed;

static PEX_TIMER lifecycle_allocate_timer(PEXT_CALLBACK callback, PVOID context, ULONG attributes)
{
    const osvgpu_wddm_adapter *adapter = context;
    CHECK(callback && adapter && attributes == EX_TIMER_HIGH_RESOLUTION);
    CHECK(!adapter->graphics_accepting_submissions);
    ++timer_creates;
    return ExAllocateTimer(callback, context, attributes);
}

static BOOLEAN lifecycle_delete_timer(PEX_TIMER timer, BOOLEAN cancel, BOOLEAN wait,
                                      PEXT_DELETE_PARAMETERS parameters)
{
    CHECK(!fake_locks_held() && cancel && wait);
    ++timer_deletes;
    return ExDeleteTimer(timer, cancel, wait, parameters);
}

static void lifecycle_unmap(PVOID address, SIZE_T bytes)
{
    CHECK(address == device.bar0 && bytes == OSVGPU_BAR0_BYTES);
    ++bar_unmaps;
    MmUnmapIoSpace(address, bytes);
}

static void lifecycle_free_work_item(PIO_WORKITEM item)
{
    ++work_items_freed;
    IoFreeWorkItem(item);
}

static volatile ULONG *bar_register(unsigned offset)
{
    return (volatile ULONG *)(device.bar0 + OSVGPU_BAR0_RPC + offset);
}

static PVOID published_page(unsigned low, unsigned high)
{
    const ULONG lo = *bar_register(low);
    CHECK(lo & OSVGPU_DESC_VALID);
    const ULONGLONG pfn = (ULONGLONG)*bar_register(high) << 20 | lo >> PAGE_SHIFT;
    return (PVOID)(ULONG_PTR)(pfn << PAGE_SHIFT);
}

static void lifecycle_write_register(volatile ULONG *reg, ULONG value)
{
    ++bar_writes;
    if (device.bar0 && reg == bar_register(OSVGPU_RPC_DOORBELL)) {
        device.send_page = published_page(OSVGPU_RPC_SEND_LO, OSVGPU_RPC_SEND_HI);
        device.recv_page = published_page(OSVGPU_RPC_RECV_LO, OSVGPU_RPC_RECV_HI);
    }
    WRITE_REGISTER_ULONG(reg, value);
}

static fake_rm_action bootstrap_reply(void *context, const fake_rm_request *request, ULONG *result)
{
    (void)context;
    if (request->function == OSVGPU_FN_FREE) {
        ULONG handle;
        CHECK(request->length == OSVGPU_FREE_MESSAGE);
        memcpy(&handle, request->message + OSVGPU_RPC_HEADER_BYTES + 2 * sizeof(ULONG),
               sizeof(handle));
        CHECK(handle == texture_memory_handle);
        /* The pages must still be live when the host is asked to free them. */
        CHECK(fake_mdl_live() == 1);
        *result = free_result;
        return free_action;
    }
    CHECK(request->function == OSVGPU_FN_SET_GUEST_SYSTEM_INFO && request->sequence == 1);
    host_message = (ULONG *)request->message;
    *result = 0;
    return reply_action;
}

static NTSTATUS APIENTRY device_info(HANDLE context, DXGK_DEVICE_INFO *info)
{
    static CM_RESOURCE_LIST resources = {
        .Count = 1,
        .List = {{.PartialResourceList = {
            .Count = 1,
            .PartialDescriptors = {{.Type = CmResourceTypeMemory,
                                    .u.Memory.Length = OSVGPU_BAR0_BYTES}},
        }}},
    };
    resources.List[0].PartialResourceList.PartialDescriptors[0].u.Memory.Start.QuadPart =
        (ULONG_PTR)device.bar0;
    info->TranslatedResourceList = &resources;
    info->PhysicalDeviceObject = ((osvgpu_wddm_adapter *)context)->physical_device;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY read_pci(HANDLE context, ULONG space, PVOID buffer,
                                   ULONG offset, ULONG length, PULONG read)
{
    const PCI_COMMON_HEADER pci = {
        .VendorID = OSVGPU_PCI_VENDOR_NVIDIA, .DeviceID = OSVGPU_PCI_DEVICE_W11_04,
    };
    CHECK(context && space == DXGK_WHICHSPACE_CONFIG && !offset && length == sizeof(pci));
    memcpy(buffer, &pci, length);
    *read = length;
    return STATUS_SUCCESS;
}

static ULONGLONG system_time(void)
{
    LARGE_INTEGER time;
    KeQuerySystemTimePrecise(&time);
    return (ULONGLONG)time.QuadPart;
}

static NTSTATUS APIENTRY acquire_post(HANDLE context, PDXGK_DISPLAY_INFORMATION info)
{
    const osvgpu_wddm_adapter *adapter = context;
    (void)info;
    CHECK(adapter->graphics_accepting_submissions && setup_stage == 4);
    ++post_starts;
    return STATUS_NOT_SUPPORTED;
}

static void report_fake_failure(const char *message)
{
    ctest_fail("%s", message);
}

static void reset(void)
{
    fake_reset();
    fake_fatal_hook = report_fake_failure;
    fake_rm_attach(&device, bootstrap_reply, NULL);
    owned_device = device;
    fake_dxgkrnl_interface(&interface);
    interface.DxgkCbGetDeviceInformation = device_info;
    interface.DxgkCbReadDeviceSpace = read_pci;
    interface.DxgkCbAcquirePostDisplayOwnership = acquire_post;
    reply_action = FAKE_RM_REPLY;
    free_action = FAKE_RM_REPLY;
    free_result = 0;
    host_message = NULL;
    setup_stage = bar_writes = post_starts = 0;
    timer_creates = timer_deletes = bar_unmaps = work_items_freed = 0;
    fake_clock_advance_100ns(1);
}

static void finish(void)
{
    /* The doorbell can replace the peer's pointers with driver-owned pages. */
    device = owned_device;
    fake_rm_detach(&device);
    CHECK(fake_contiguous_live() == 0 && fake_pool_live() == 0);
    fake_reset();
}

static osvgpu_wddm_adapter *add_adapter(void)
{
    PVOID context = NULL;
    CHECK(osvgpu_wddm_add_device(interface.DeviceHandle, &context) == STATUS_SUCCESS);
    return context;
}

static NTSTATUS start(osvgpu_wddm_adapter *adapter, ULONG *sources, ULONG *children)
{
    DXGK_START_INFO info = {0};
    interface.DeviceHandle = adapter;
    return osvgpu_wddm_start_device(adapter, &info, &interface, sources, children);
}

static NTSTATUS lifecycle_setup_objects(osvgpu_wddm_adapter *adapter)
{
    CHECK(adapter->guest_info_complete && setup_stage++ == 0);
    return STATUS_SUCCESS;
}

static NTSTATUS lifecycle_setup_system_memory(osvgpu_wddm_adapter *adapter)
{
    CHECK(adapter->bar0 && setup_stage++ == 1);
    return STATUS_SUCCESS;
}

static NTSTATUS lifecycle_setup_ce_channel(osvgpu_wddm_adapter *adapter)
{
    CHECK(adapter->bar0 && setup_stage++ == 2);
    return STATUS_SUCCESS;
}

static NTSTATUS lifecycle_run_copy(osvgpu_wddm_adapter *adapter,
                                   const ULONG *source, ULONG *target, SIZE_T bytes)
{
    CHECK(adapter->bar0 && setup_stage++ == 3);
    memcpy(target, source, bytes);
    return STATUS_SUCCESS;
}

static NTSTATUS lifecycle_setup_nvenc_channel(osvgpu_wddm_adapter *adapter)
{
    CHECK(adapter->bar0 && setup_stage == 4);
    return STATUS_DEVICE_NOT_READY;
}

static NTSTATUS lifecycle_probe_nvenc_channel(osvgpu_wddm_adapter *adapter)
{
    (void)adapter;
    ctest_fail("probe called after NVENC setup failed");
}

static void expect_restart_callback(const char *name, NTSTATUS status,
                                    ULONG uid, ULONG state, ULONG action)
{
    ULONG words[8], type, size;
    CHECK(fake_registry_value(name, &type, words, sizeof(words), &size) == 0);
    CHECK(type == REG_BINARY && size == sizeof(words));
    const ULONGLONG now = system_time();
    const ULONG expected[] = {(ULONG)now, (ULONG)(now >> 32), 1, (ULONG)status, uid, state, action, 0};
    CHECK(memcmp(words, expected, sizeof(expected)) == 0);
}

static void test_restart_observation(void)
{
    reset();
    osvgpu_wddm_adapter *adapter = add_adapter();
    const DXGK_DISPLAY_INFORMATION original = {.Width = 0xabcdef};
    DXGK_DISPLAY_INFORMATION display = original;

    CHECK(osvgpu_wddm_set_power_state(adapter, (ULONG)-1, PowerDeviceD3,
                                     PowerActionShutdownReset) == STATUS_SUCCESS);
    expect_restart_callback("AdapterShutdownResetTrace", STATUS_SUCCESS,
                            (ULONG)-1, PowerDeviceD3, PowerActionShutdownReset);
    CHECK(osvgpu_wddm_set_power_state(adapter, (ULONG)-1, PowerDeviceD0,
                                     PowerActionShutdownReset) == STATUS_SUCCESS);
    expect_restart_callback("AdapterPowerD0Trace", STATUS_SUCCESS,
                            (ULONG)-1, PowerDeviceD0, PowerActionShutdownReset);
    CHECK(osvgpu_wddm_set_power_state(adapter, 7, PowerDeviceD3,
                                     PowerActionShutdownReset) == STATUS_SUCCESS);
    expect_restart_callback("ChildShutdownResetTrace", STATUS_SUCCESS,
                            7, PowerDeviceD3, PowerActionShutdownReset);
    CHECK(osvgpu_wddm_set_power_state(NULL, 7, PowerDeviceD3, PowerActionSleep) == STATUS_SUCCESS);
    expect_restart_callback("ChildPowerTransitionTrace", STATUS_SUCCESS, 7, PowerDeviceD3,
                            PowerActionSleep);
    CHECK(osvgpu_wddm_stop_and_release_post_display(adapter, 0, &display) == STATUS_NOT_SUPPORTED);
    expect_restart_callback("StopReleasePostDisplayTrace", STATUS_NOT_SUPPORTED, 0, 0, 0);
    CHECK(osvgpu_wddm_stop_and_release_post_display(adapter, 1, &display) == STATUS_INVALID_PARAMETER);
    expect_restart_callback("StopReleasePostDisplayTrace", STATUS_INVALID_PARAMETER, 1, 0, 0);
    CHECK(osvgpu_wddm_stop_and_release_post_display(NULL, 0, &display) == STATUS_INVALID_PARAMETER);
    CHECK(osvgpu_wddm_stop_and_release_post_display(adapter, 0, NULL) == STATUS_INVALID_PARAMETER);
    CHECK(memcmp(&display, &original, sizeof(display)) == 0);
    CHECK(osvgpu_wddm_remove_device(adapter) == STATUS_SUCCESS);
    finish();
}

static void test_free_unpublished(void)
{
    reset();
    osvgpu_wddm_adapter *adapter = add_adapter();
    const size_t initial = fake_contiguous_live();
    adapter->send_page = osvgpu_wddm_alloc_page();
    adapter->message_page = osvgpu_wddm_alloc_page();
    adapter->send_pfn = 1;
    CHECK(fake_contiguous_live() == initial + 2);
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        osvgpu_wddm_free_unpublished(adapter);
        CHECK(fake_contiguous_live() == initial);
        CHECK(!adapter->send_page && !adapter->recv_page && !adapter->message_page &&
              !adapter->send_pfn && !adapter->recv_pfn);
    }
    PVOID send = osvgpu_wddm_alloc_page(), recv = osvgpu_wddm_alloc_page();
    PVOID message = osvgpu_wddm_alloc_page();
    adapter->rings_published = adapter->message_published = TRUE;
    adapter->send_page = send;
    adapter->recv_page = recv;
    adapter->message_page = message;
    adapter->send_pfn = 1;
    adapter->recv_pfn = 2;
    osvgpu_wddm_free_unpublished(adapter);
    CHECK(fake_contiguous_live() == initial + 3);
    CHECK(adapter->send_page == send && adapter->recv_page == recv &&
          adapter->message_page == message && adapter->send_pfn == 1 && adapter->recv_pfn == 2);
    CHECK(osvgpu_wddm_remove_device(adapter) == STATUS_SUCCESS);
    MmFreeContiguousMemory(send);
    MmFreeContiguousMemory(recv);
    MmFreeContiguousMemory(message);
    finish();
}

static void test_stop_graphics_completion(void)
{
    reset();
    osvgpu_wddm_adapter *adapter = add_adapter();
    adapter->graphics_completion_timer =
        ExAllocateTimer(osvgpu_wddm_graphics_completion_timer, adapter, EX_TIMER_HIGH_RESOLUTION);
    CHECK(adapter->graphics_completion_timer);
    osvgpu_wddm_stop_graphics_completion(adapter);
    CHECK(timer_deletes == 1 && !adapter->graphics_completion_timer && !adapter->graphics_restart_blocked);

    adapter->graphics_stop_publication_valid = FALSE;
    adapter->graphics_completion_timer =
        ExAllocateTimer(osvgpu_wddm_graphics_completion_timer, adapter, EX_TIMER_HIGH_RESOLUTION);
    CHECK(adapter->graphics_completion_timer);
    adapter->graphics_submit_active = 1;
    adapter->graphics_queue_head = 3;
    adapter->graphics_queue_count = 2;
    adapter->graphics_queue[3].fence_id = 41;
    adapter->graphics_queue[4].fence_id = 42;
    adapter->preempt_pending = TRUE;
    adapter->preempt_fence_id = 91;
    adapter->preempt_report_inflight = 1;
    adapter->preempt_report_fence_id = 90;
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        osvgpu_wddm_stop_graphics_completion(adapter);
        CHECK(timer_deletes == 2 && !adapter->graphics_completion_timer && !adapter->graphics_submit_active &&
              adapter->graphics_restart_blocked && !adapter->graphics_queue_head &&
              !adapter->graphics_queue_count && !adapter->preempt_pending &&
              adapter->graphics_stop_queue_count == 2 &&
              adapter->graphics_stop_queue_fences[0] == 41 &&
              adapter->graphics_stop_queue_fences[1] == 42);
        const osvgpu_wddm_stop_preempt_receipt *receipt = &adapter->graphics_stop_preempt_receipt;
        CHECK(receipt->version == 1 && receipt->pending == 1 && receipt->fence == 91 &&
              receipt->report_inflight == 1 && receipt->report_fence == 90 &&
              receipt->capture_time_100ns == system_time() && receipt->queue_depth == 2);
    }
    CHECK(osvgpu_wddm_remove_device(adapter) == STATUS_SUCCESS);
    finish();
}

static void check_stopped_queued_fault(void)
{
    reset();
    osvgpu_wddm_adapter *adapter = add_adapter();
    adapter->rings_published = adapter->message_published = TRUE;
    adapter->send_page = device.send_page;
    adapter->recv_page = device.recv_page;
    adapter->message_page = device.message_page;
    adapter->graphics_queue_head = 3;
    adapter->graphics_queue_count = 1;
    const size_t initial = fake_contiguous_live();
    CHECK(osvgpu_wddm_stop_device(adapter) == STATUS_SUCCESS);
    CHECK(adapter->graphics_restart_blocked && !adapter->graphics_queue_count);
    CHECK(osvgpu_wddm_stop_device(adapter) == STATUS_SUCCESS);
    ULONG sources = 0, children = 0;
    CHECK(start(adapter, &sources, &children) == STATUS_DEVICE_CONFIGURATION_ERROR);
    CHECK(!sources && !children && !adapter->bar0 && !bar_writes &&
          fake_contiguous_live() == initial && adapter->send_page == device.send_page &&
          adapter->recv_page == device.recv_page && adapter->message_page == device.message_page);
    CHECK(osvgpu_wddm_remove_device(adapter) == STATUS_SUCCESS);
    finish();
}

static void check_one_stale_descriptor(void)
{
    const unsigned offsets[] = {OSVGPU_RPC_SEND_LO, OSVGPU_RPC_RECV_LO};
    for (unsigned i = 0; i < RTL_NUMBER_OF(offsets); ++i) {
        reset();
        osvgpu_wddm_adapter *adapter = add_adapter();
        adapter->bar0 = device.bar0;
        adapter->bar0_length = OSVGPU_BAR0_BYTES;
        volatile ULONG *descriptor = bar_register(offsets[i]);
        *descriptor = 0x7ffce000u | OSVGPU_DESC_VALID;
        const unsigned long allocations = fake_calls(FAKE_FAULT_CONTIGUOUS);
        CHECK(osvgpu_wddm_prepare_rings(adapter) == STATUS_DEVICE_CONFIGURATION_ERROR);
        ULONGLONG trace;
        CHECK(fake_registry_value("RingInheritedDescriptorTrace", NULL, &trace, sizeof(trace), NULL) == 0);
        CHECK(trace == 1 && !adapter->rings_published && !adapter->send_page &&
              !adapter->recv_page && !adapter->message_page);
        CHECK(*descriptor == (0x7ffce000u | OSVGPU_DESC_VALID) &&
              fake_calls(FAKE_FAULT_CONTIGUOUS) == allocations && !bar_writes);
        CHECK(osvgpu_wddm_remove_device(adapter) == STATUS_SUCCESS);
        finish();
    }
}

static PMDL seed_texture_backing(osvgpu_wddm_adapter *adapter)
{
    PHYSICAL_ADDRESS low = {0}, high = {.QuadPart = MAXLONGLONG};
    PMDL mdl = MmAllocatePagesForMdl(low, high, low, PAGE_SIZE);
    CHECK(mdl != NULL);
    osvgpu_wddm_allocation *backing = ExAllocatePool2(POOL_FLAG_NON_PAGED,
        sizeof(*backing), OSVGPU_WDDM_ALLOCATION_TAG);
    CHECK(backing != NULL);
    backing->backing_mdl = mdl;
    backing->owns_backing_pages = TRUE;
    adapter->texture_backing = backing;
    return mdl;
}

/* C-only coverage: the Python lifecycle harness stubs private backing teardown. */
static void test_stop_retains_private_backing(void)
{
    reset();
    osvgpu_wddm_adapter *adapter = add_adapter();
    /* With no BAR mapping, StopDevice cannot confirm host-side release. */
    CHECK(adapter->bar0 == NULL);
    PMDL mdl = seed_texture_backing(adapter);
    osvgpu_wddm_allocation *backing = adapter->texture_backing;
    const size_t pool = fake_pool_live();

    CHECK(osvgpu_wddm_stop_device(adapter) == STATUS_SUCCESS);
    CHECK(adapter->texture_backing != NULL && adapter->texture_backing == backing);
    CHECK(backing->backing_mdl == mdl && fake_mdl_live() == 1);
    CHECK(fake_pool_live() == pool);
    CHECK(fake_registry_value_writes("PrivateBackingAbandonedTrace") == 0);

    CHECK(osvgpu_wddm_remove_device(adapter) == STATUS_SUCCESS);
    CHECK(fake_registry_value_writes("PrivateBackingAbandonedTrace") == 1);
    CHECK(fake_mdl_live() == 1);
    MmFreePagesFromMdl(mdl);
    ExFreePool(mdl);
    CHECK(fake_mdl_live() == 0);
    finish();
}

/* C-only coverage: the Python lifecycle harness stubs private backing teardown. */
static void test_stop_releases_private_backing(void)
{
    reset();
    osvgpu_wddm_adapter *adapter = add_adapter();
    ULONG sources = 0, children = 0;
    CHECK(start(adapter, &sources, &children) == STATUS_SUCCESS);
    CHECK(adapter->bar0 && adapter->message_page);
    PVOID send = adapter->send_page, recv = adapter->recv_page, message = adapter->message_page;

    seed_texture_backing(adapter);
    adapter->texture_backing->memory_registered = TRUE;
    adapter->texture_backing->memory_handle = texture_memory_handle;
    const unsigned long requests = fake_rm_requests();
    CHECK(fake_mdl_live() == 1);

    CHECK(osvgpu_wddm_stop_device(adapter) == STATUS_SUCCESS);
    CHECK(adapter->texture_backing == NULL && fake_mdl_live() == 0);
    CHECK(fake_rm_requests() == requests + 1);
    CHECK(fake_registry_value_writes("PrivateBackingAbandonedTrace") == 0);

    CHECK(osvgpu_wddm_remove_device(adapter) == STATUS_SUCCESS);
    /* The published RPC pages stay live until the host is retired. */
    MmFreeContiguousMemory(send);
    MmFreeContiguousMemory(recv);
    MmFreeContiguousMemory(message);
    finish();
}

static void check_stop_unconfirmed_free(fake_rm_action action, ULONG result)
{
    reset();
    osvgpu_wddm_adapter *adapter = add_adapter();
    ULONG sources = 0, children = 0;
    CHECK(start(adapter, &sources, &children) == STATUS_SUCCESS);
    CHECK(adapter->bar0 && adapter->message_page);
    PVOID send = adapter->send_page, recv = adapter->recv_page, message = adapter->message_page;
    PMDL mdl = seed_texture_backing(adapter);
    osvgpu_wddm_allocation *backing = adapter->texture_backing;
    backing->memory_registered = TRUE;
    backing->memory_handle = texture_memory_handle;
    const unsigned long requests = fake_rm_requests();
    free_action = action;
    free_result = result;
    CHECK(!adapter->rpc_poisoned);
    CHECK(osvgpu_wddm_stop_device(adapter) == STATUS_SUCCESS);
    CHECK(fake_rm_requests() == requests + 1);
    CHECK(adapter->texture_backing == backing && backing->backing_mdl == mdl && fake_mdl_live() == 1);
    CHECK(backing->memory_registered && backing->memory_handle == texture_memory_handle);
    CHECK(adapter->bar0 == NULL);
    CHECK(adapter->rpc_poisoned == (action == FAKE_RM_NO_REPLY));
    if (action == FAKE_RM_NO_REPLY) {
        CHECK(adapter->rpc_failure.step == OSVGPU_RPC_FAILED_NO_REPLY);
        CHECK(adapter->rpc_failure.function == OSVGPU_FN_FREE);
    }
    CHECK(fake_registry_value_writes("PrivateBackingAbandonedTrace") == 0);
    CHECK(osvgpu_wddm_remove_device(adapter) == STATUS_SUCCESS);
    CHECK(fake_rm_requests() == requests + 1);
    CHECK(fake_registry_value_writes("PrivateBackingAbandonedTrace") == 1);
    CHECK(fake_mdl_live() == 1);
    MmFreePagesFromMdl(mdl);
    ExFreePool(mdl);
    MmFreeContiguousMemory(send);
    MmFreeContiguousMemory(recv);
    MmFreeContiguousMemory(message);
    finish();
}

static void test_stop_refused_free_retains(void)
{
    check_stop_unconfirmed_free(FAKE_RM_REPLY, 1);
}

static void test_stop_timed_out_free_retains(void)
{
    /* A missing FREE reply leaves host ownership uncertain through Remove. */
    check_stop_unconfirmed_free(FAKE_RM_NO_REPLY, 0);
}

static void check_bootstrap(void)
{
    const struct {
        fake_rm_action reply;
        BOOLEAN fail_timer;
        NTSTATUS status;
    } scenarios[] = {
        {FAKE_RM_NO_REPLY, FALSE, STATUS_IO_TIMEOUT},
        {FAKE_RM_BAD_HEADER, FALSE, STATUS_DEVICE_PROTOCOL_ERROR},
        {FAKE_RM_NO_RING_POST, FALSE, STATUS_IO_TIMEOUT},
        {FAKE_RM_REPLY, FALSE, STATUS_SUCCESS},
        {FAKE_RM_REPLY, TRUE, STATUS_INSUFFICIENT_RESOURCES},
    };
    for (unsigned i = 0; i < RTL_NUMBER_OF(scenarios); ++i) {
        reset();
        const size_t pool = fake_pool_live();
        osvgpu_wddm_adapter *adapter = add_adapter();
        reply_action = scenarios[i].reply;
        if (scenarios[i].fail_timer)
            fake_fault_once(FAKE_FAULT_TIMER, 2);
        adapter->source_identity_chars = 8;
        adapter->source_identity_start = 99;
        adapter->graphics_publication.attempt = 77;
        ULONG sources = 0, children = 0;
        const size_t initial = fake_contiguous_live();
        const NTSTATUS status = start(adapter, &sources, &children);
        CHECKF(status == scenarios[i].status, "scenario %u: status %#x expected %#x",
               i, (unsigned)status, (unsigned)scenarios[i].status);
        const BOOLEAN started = status == STATUS_SUCCESS;
        const BOOLEAN acked = reply_action == FAKE_RM_REPLY;
        CHECK(adapter->graphics_accepting_submissions == started &&
              (adapter->source_identity_start != 0) == started &&
              adapter->graphics_publication.attempt == (started ? 0u : 77u));
        CHECK(sources == started && children == started && post_starts == started &&
              setup_stage == (acked ? 4u : 0u));
        CHECK(adapter->guest_info_complete == acked && adapter->rpc_poisoned == !acked &&
              adapter->rings_published && adapter->message_published);
        CHECK(fake_contiguous_live() == initial + 3 && adapter->message_page == host_message);
        ULONG *captured = host_message;
        PVOID send = adapter->send_page;
        ULONG *recv = adapter->recv_page;
        CHECK(acked ? recv[2] == recv[3] : recv[3] == 0);
        if (!started)
            CHECK(!adapter->bar0 && !adapter->vsync_timer && !adapter->graphics_completion_timer);

        CHECK(timer_creates == (acked ? 2u : 0u));
        adapter->preempt_capture.enabled = 1;
        adapter->post.drawn = TRUE;
        CHECK(osvgpu_wddm_stop_device(adapter) == STATUS_SUCCESS);
        CHECK(!adapter->post.drawn && bar_unmaps == 1 &&
              timer_deletes == (started ? 2u : acked ? 1u : 0u));
        CHECK(!adapter->preempt_capture.enabled && adapter->preempt_capture.stopped &&
              fake_registry_value_writes("StopDevicePreemptTelemetryStatus") == 1);
        CHECK(!adapter->bar0 && !adapter->dxgk.DeviceHandle &&
              !adapter->graphics_accepting_submissions && !adapter->source_identity_start &&
              fake_contiguous_live() == initial + 3 && adapter->message_page == captured);
        if (!acked) {
            /* The host still holds this descriptor after the guest stops. */
            captured[4] = 0;
            ULONG late_reply[PAGE_SIZE / sizeof(ULONG)];
            memcpy(late_reply, captured, sizeof(late_reply));
            const unsigned writes = bar_writes;
            CHECK(start(adapter, &sources, &children) == STATUS_IO_TIMEOUT);
            CHECK(memcmp(late_reply, captured, sizeof(late_reply)) == 0 &&
                  bar_writes == writes && !recv[3] && !adapter->guest_info_complete);
        }
        adapter->preempt_capture.enabled = 1;
        PMDL mdl = seed_texture_backing(adapter);
        CHECK(fake_mdl_live() == 1);

        CHECK(osvgpu_wddm_remove_device(adapter) == STATUS_SUCCESS);
        CHECK(fake_registry_value_writes("PrivateBackingAbandonedTrace") == 1);
        CHECK(fake_mdl_live() == 1);
        MmFreePagesFromMdl(mdl);
        ExFreePool(mdl);
        CHECK(fake_mdl_live() == 0);
        CHECK(fake_registry_value_writes("RemoveDevicePreemptTelemetryStatus") == 1);
        CHECK(bar_unmaps == (acked ? 1u : 2u));
        CHECK(fake_contiguous_live() == initial + 3 && fake_pool_live() == pool &&
              work_items_freed == 2);
        captured[4] = 0x12345678;
        CHECK(captured[4] == 0x12345678);

        osvgpu_wddm_adapter *fresh = add_adapter();
        const unsigned writes = bar_writes;
        const unsigned long allocations = fake_calls(FAKE_FAULT_CONTIGUOUS);
        for (unsigned attempt = 0; attempt < 64; ++attempt)
            CHECK(start(fresh, &sources, &children) == STATUS_DEVICE_CONFIGURATION_ERROR);
        CHECK(!fresh->bar0 && !fresh->message_page && !fresh->send_page && !fresh->recv_page &&
              fake_calls(FAKE_FAULT_CONTIGUOUS) == allocations && bar_writes == writes);

        if (!acked) {
            /* Clearing the BAR descriptors does not revoke the captured PFNs. */
            *bar_register(OSVGPU_RPC_SEND_LO) = *bar_register(OSVGPU_RPC_RECV_LO) = 0;
            reply_action = FAKE_RM_NO_REPLY;
            CHECK(start(fresh, &sources, &children) == STATUS_IO_TIMEOUT);
            ULONG *replacement = fresh->message_page;
            PVOID replacement_send = fresh->send_page, replacement_recv = fresh->recv_page;
            CHECK(replacement != captured && fake_contiguous_live() == initial + 6);
            CHECK(osvgpu_wddm_remove_device(fresh) == STATUS_SUCCESS);
            CHECK(fake_contiguous_live() == initial + 6);
            captured[4] = 0;
            CHECK(replacement[4] == OSVGPU_RPC_RESULT_PENDING);
            MmFreeContiguousMemory(replacement_send);
            MmFreeContiguousMemory(replacement_recv);
            MmFreeContiguousMemory(replacement);
        } else {
            CHECK(osvgpu_wddm_remove_device(fresh) == STATUS_SUCCESS);
        }
        MmFreeContiguousMemory(send);
        MmFreeContiguousMemory(recv);
        MmFreeContiguousMemory(captured);
        finish();
    }
}

static void check_failure_before_message_publication(void)
{
    reset();
    osvgpu_wddm_adapter *adapter = add_adapter();
    ULONG *send = device.send_page;
    adapter->send_page = send;
    adapter->recv_page = device.recv_page;
    adapter->rings_published = TRUE;
    send[2] = OSVGPU_RING_ENTRY_BYTES;
    const size_t initial = fake_contiguous_live();
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        ULONG sources = 0, children = 0;
        CHECK(start(adapter, &sources, &children) == STATUS_DEVICE_BUSY);
        CHECK(!adapter->message_published && !adapter->rpc_poisoned && !adapter->message_page);
        CHECK(fake_contiguous_live() == initial && adapter->send_page == send &&
              adapter->recv_page == device.recv_page && !bar_writes);
    }
    CHECK(osvgpu_wddm_remove_device(adapter) == STATUS_SUCCESS);
    finish();
}

static void test_scanout_gamma(void)
{
    osvgpu_wddm_post_display post={0};
    ExInitializeFastMutex(&post.mutex);
    ULONG target[2]={0};
    post.view=(PUCHAR)target; post.info.Width=2; post.info.Pitch=sizeof(target);
    D3DDDI_GAMMA_RAMP_RGB256x3x16 values;
    for (UINT i=0;i<256;++i) {
        values.Red[i]=(USHORT)((255-i)*257); values.Green[i]=0; values.Blue[i]=(USHORT)(i*257);
    }
    D3DKMDT_GAMMA_RAMP ramp={.Type=D3DDDI_GAMMARAMP_RGB256x3x16,
        .DataSize=sizeof(values),.Data.pRgb256x3x16=&values};
    CHECK(osvgpu_wddm_set_path_gamma(&post,&ramp)==STATUS_SUCCESS);
    ULONG row[]={0xff123456,0x9900abcd};
    osvgpu_wddm_post_put_row(&post,0,row,NULL);
    CHECK(target[0]==0xffed0056 && target[1]==0x99ff00cd);
    --ramp.DataSize;
    CHECK(osvgpu_wddm_set_path_gamma(&post,&ramp)==STATUS_INVALID_PARAMETER && post.use_gamma);
    CHECK(osvgpu_wddm_set_path_gamma(&post,NULL)==STATUS_SUCCESS);
    row[0]=0xff123456;
    osvgpu_wddm_post_put_row(&post,0,row,NULL);
    CHECK(target[0]==0xff123456);
}

int main(int argc, char **argv)
{
    const ctest_case cases[] = {
        {"test_scanout_gamma",test_scanout_gamma,0},
        {"test_restart_observation", test_restart_observation, 0},
        {"test_free_unpublished", test_free_unpublished, 0},
        {"test_stop_graphics_completion", test_stop_graphics_completion, 0},
        {"check_stopped_queued_fault", check_stopped_queued_fault, 0},
        {"check_one_stale_descriptor", check_one_stale_descriptor, 0},
        {"test_stop_retains_private_backing", test_stop_retains_private_backing, 0},
        {"test_stop_releases_private_backing", test_stop_releases_private_backing, 0},
        {"test_stop_refused_free_retains", test_stop_refused_free_retains, 0},
        {"test_stop_timed_out_free_retains", test_stop_timed_out_free_retains, 0},
        {"check_bootstrap", check_bootstrap, 0},
        {"check_failure_before_message_publication", check_failure_before_message_publication, 0},
    };
    return ctest_main("test_wddm_lifecycle", cases, RTL_NUMBER_OF(cases), argc, argv);
}
