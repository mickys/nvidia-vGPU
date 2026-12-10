/* SPDX-License-Identifier: MIT */
/* Virtual submission (card #100), part of the C6 replay when it is built with
 * OSVGPU_INTERNAL_GPUMMU: make test-wddm-virtual.
 *
 * The driver's own CreateProcess, mapping layer, CreateContext, channel setup,
 * SubmitCommandVirtual, graphics queue, completion timer, reset and teardown
 * run here against the stand-in host (c6_virtual_host.inc). A stand-in GPU
 * reads a channel's GPFIFO and translates every address, the ring's, the
 * command buffer's and the fence's, through that channel's own address space
 * as the host was told to build it. So a command runs only if the address
 * VidMm gave it reaches the host mapping of the pages VidMm named. No GPU,
 * host or Windows kernel is used: this does not show what the real host or
 * Windows does. */

#define VIRTUAL_VA 0x200000ull

#include "standin_methods.inc"

static struct { UINT count; ULONG dword[64]; } executed;
/* Set by the copy cases (card #264): a command buffer is run as methods by
 * standin_methods.inc instead of being recorded in `executed`. */
static BOOLEAN gpu_methods;
static struct standin_run gpu_standin;
static ULONG gpu_vas;

static unsigned char *gpu_translate(void *context, uint64_t address)
{
    (void)context;
    return host_translate(gpu_vas, address);
}
static osvgpu_wddm_device virtual_devices[8];
static UINT virtual_device_count;

/* What a channel was given, GPGET to GPPUT. */
static void gpu_run(const osvgpu_wddm_compute_channel *state)
{
    const ULONG channel =
        host_expect(state->channel_handle, HOST_CHANNEL);
    const ULONG vas = host_objects[host_expect(host_objects[channel].parent,
        HOST_TSG)].vas;
    const ULONG memory =
        host_expect(host_objects[channel].userd, HOST_MEMORY);
    PUCHAR control =
        host_pages[host_objects[memory].frame[0] - HOST_PAGE_FRAME];
    ULONG get = *(ULONG *)(control + OSVGPU_USERD_GPGET_OFF);
    const ULONG put = *(ULONG *)(control + OSVGPU_USERD_GPPUT_OFF);

    executed.count = 0;
    CHECK(get != put);
    while (get != put) {
        const ULONG *entry = (const ULONG *)host_translate(vas,
            host_objects[channel].gpfifo_va + get * sizeof(ULONGLONG));
        CHECK(entry != NULL);
        const ULONGLONG at = entry[0] | ((ULONGLONG)(entry[1] & 0xffu) << 32);
        const ULONG dwords = entry[1] >> OSVGPU_GPFIFO_LENGTH_SHIFT;
        const ULONG *first = (const ULONG *)host_translate(vas, at);
        CHECK(first != NULL && dwords != 0);
        if (dwords == OSVGPU_HOST_SEMA_DWORDS &&
            *first == OSVGPU_HOST_SEMA_HDR) {
            ULONG sema[OSVGPU_HOST_SEMA_DWORDS];
            for (ULONG i = 0; i < OSVGPU_HOST_SEMA_DWORDS; ++i) {
                const ULONG *word =
                    (const ULONG *)host_translate(vas, at + i * 4u);
                CHECK(word != NULL);
                sema[i] = *word;
            }
            /* Released only once the engine is idle. */
            CHECK(!(sema[4] & (1u << 20)));
            ULONG *target = (ULONG *)host_translate(vas,
                ((ULONGLONG)(sema[1] & 0xffu) << 32) | sema[2]);
            CHECK(target != NULL);
            *target = sema[3];
        } else if (gpu_methods) {
            static uint32_t words[4096];
            CHECK(dwords <= RTL_NUMBER_OF(words));
            for (ULONG i = 0; i < dwords; ++i) {
                const ULONG *word =
                    (const ULONG *)host_translate(vas, at + i * 4u);
                CHECK(word != NULL);
                words[i] = *word;
            }
            gpu_vas = vas;
            standin_execute(words, dwords, gpu_translate, NULL, &gpu_standin);
        } else {
            for (ULONG i = 0; i < dwords; ++i) {
                const ULONG *word =
                    (const ULONG *)host_translate(vas, at + i * 4u);
                CHECK(word != NULL &&
                      executed.count < RTL_NUMBER_OF(executed.dword));
                executed.dword[executed.count++] = *word;
            }
        }
        get = (get + 1u) % OSVGPU_CHANNEL_ENTRIES;
    }
    *(ULONG *)(control + OSVGPU_USERD_GPGET_OFF) = put;
}

/* The NVDA cases' expectation (card #601). The kernel switch sets it; the
 * revert control builds the kernel with the switch off and this at 1, and
 * must fail. */
#ifndef OSVGPU_TEST_EXPECT_NVUMD_SUBMIT
#define OSVGPU_TEST_EXPECT_NVUMD_SUBMIT OSVGPU_INTERNAL_NVUMD_SUBMIT
#endif

/* GPFIFO entries a channel's setup took (card #600's compute bind). */
#if OSVGPU_INTERNAL_COMPUTE_BIND
#define BIND_ENTRIES 1u
#else
#define BIND_ENTRIES 0u
#endif

/* Card #606's expectation: a channel with the compute bind also gets its copy
 * object on subchannel 4. The kernel switch sets it; the revert control
 * builds the kernel with the switch off and this at 1, and must fail. */
#ifndef OSVGPU_TEST_EXPECT_VIRTUAL_CE
#define OSVGPU_TEST_EXPECT_VIRTUAL_CE OSVGPU_INTERNAL_VIRTUAL_CE
#endif
/* The bind segment's length: the SET_OBJECTs, then the release. */
#define BIND_DWORDS ((OSVGPU_TEST_EXPECT_VIRTUAL_CE ? 4u : 2u) + OSVGPU_HOST_SEMA_DWORDS)

#if OSVGPU_INTERNAL_COMPUTE_BIND
/* AMPERE_DMA_COPY_B objects the stand-in host has under a channel. */
static ULONG ce_objects_on(const osvgpu_wddm_compute_channel *state)
{
    ULONG n = 0;
    for (ULONG i = 0; i < HOST_OBJECTS; ++i)
        n += host_objects[i].kind == HOST_CLASS &&
            host_objects[i].hclass == OSVGPU_AMPERE_DMA_COPY_B &&
            host_objects[i].channel == state->channel_handle;
    return n;
}
#endif

static ULONG gp_put_of(const osvgpu_wddm_compute_channel *state)
{
    return *(const ULONG *)((PUCHAR)state->userd_page + OSVGPU_USERD_GPPUT_OFF);
}

static void tick(void)
{
    osvgpu_wddm_graphics_completion_timer(timer, &adapter);
    CHECK(!locks && !mutex_depth);
}

static ULONG query_current_fence(void)
{
    DXGKARG_QUERYCURRENTFENCE query = {0};
    CHECK(osvgpu_wddm_query_fence(&adapter, &query) == STATUS_SUCCESS);
    return query.CurrentFence;
}

static ULONGLONG traced_value(PCWSTR name)
{
    for (ULONG i = 0; i < host_trace_count; ++i)
        if (!wcscmp(host_traces[i].name, name))
            return host_traces[i].value;
    return ~0ull;
}

static void fences_are(ULONG completed, ULONG reported)
{
    CHECK(adapter.graphics_completed_fence_id == completed &&
          adapter.graphics_last_reported_fence_id == reported);
}

static void virtual_adapter(void)
{
    host_reset();
    virtual_host = TRUE;
    scheduler_matrix = FALSE;
    allocations = 0;
    host_trace_count = 0;
    memset(&adapter, 0, sizeof(adapter));
#if OSVGPU_INTERNAL_GPUVA_OVERLAP_PROBE
    /* These cases are not the probe's (test_wddm_virtual_probe_cases.inc):
     * as if it had found the host clear earlier in the boot. */
    adapter.gpuva_overlap_verdict = OSVGPU_OVERLAP_CLEAR;
#endif
    adapter.graphics_completion_timer = timer;
    adapter.graphics_accepting_submissions = TRUE;
    adapter.graphics_push_page = push;
    adapter.graphics_userd_page = userd;
    adapter.graphics_gpfifo_page = fifo;
    adapter.graphics_push_gpu_va = 0x3200000000ULL;
    adapter.graphics_work_token = 1;
    adapter.graphics_stage = 12;
    adapter.message_page = host_message;
    adapter.memory_stage = 3;
    adapter.bar0 = (PVOID)1;
    adapter.dxgk.DxgkCbSynchronizeExecution = synchronize;
    adapter.dxgk.DxgkCbNotifyInterrupt = notify;
    adapter.dxgk.DxgkCbQueueDpc = queue_dpc;
    InitializeListHead(&adapter.allocations);
    InitializeListHead(&adapter.compute_processes);
    InitializeListHead(&adapter.gpuva_processes);
    InitializeListHead(&adapter.gpuva_records);
    memset(push, 0, sizeof(push));
    memset(userd, 0, sizeof(userd));
    now = 1;
    fail_notify = fail_fault = FALSE;
}

static osvgpu_wddm_process *new_process(ULONG_PTR dxgk, BOOLEAN system)
{
    DXGKARG_CREATEPROCESS args;
    memset(&args, 0, sizeof(args));
    args.hDxgkProcess = (HANDLE)dxgk;
    args.Flags.SystemProcess = system;
    CHECK(osvgpu_wddm_create_process(&adapter, &args) == STATUS_SUCCESS);
    return args.hKmdProcess;
}

/* As CreateDevice leaves it: the device holds a reference. */
static osvgpu_wddm_device *new_device(osvgpu_wddm_process *process)
{
    CHECK(virtual_device_count < RTL_NUMBER_OF(virtual_devices));
    osvgpu_wddm_device *d = &virtual_devices[virtual_device_count++];
    memset(d, 0, sizeof(*d));
    d->magic = OSVGPU_WDDM_DEVICE_MAGIC;
    d->adapter = &adapter;
    d->process = process;
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
    d->trace_id = virtual_device_count;
    d->guard_next = adapter.nvumd_devices;
    adapter.nvumd_devices = d;
#endif
    InterlockedIncrement(&process->references);
    return d;
}

static NTSTATUS open_context(osvgpu_wddm_device *d, BOOLEAN virtual_addressing,
    osvgpu_wddm_context **result)
{
    DXGKARG_CREATECONTEXT args;
    memset(&args, 0, sizeof(args));
    args.Flags.VirtualAddressing = virtual_addressing;
    const NTSTATUS status = osvgpu_wddm_create_context(d, &args);
    *result = NT_SUCCESS(status) ? args.hContext : NULL;
    CHECK(!mutex_depth);
    return status;
}

/* VidMm's leaf update: `count` pages of system memory at `va`. */
static void vidmm_maps(osvgpu_wddm_process *process, ULONGLONG va,
    ULONG ram_page, ULONG count, BOOLEAN large)
{
    DXGK_PTE entry[4];
    DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE update;
    CHECK(count <= RTL_NUMBER_OF(entry));
    memset(entry, 0, sizeof(entry));
    memset(&update, 0, sizeof(update));
    for (ULONG i = 0; i < count; ++i) {
        entry[i].Valid = 1;
        entry[i].PageAddress = HOST_RAM_FRAME + ram_page + i;
    }
    update.hProcess = process;
    update.FirstPteVirtualAddress = va;
    update.pPageTableEntries = entry;
    update.NumPageTableEntries = count;
    update.Flags.Use64KBPages = large;
    osvgpu_wddm_gpuva_leaf(&adapter, &update);
}

/* Words the user-mode driver would write at `offset` of a RAM page. */
static void write_commands(ULONG offset, ULONG count, ULONG value)
{
    for (ULONG i = 0; i < count; ++i)
        ((ULONG *)(host_ram[0] + offset))[i] = value + i;
}

static void ran(ULONG count, ULONG value)
{
    CHECK(executed.count == count);
    for (ULONG i = 0; i < count; ++i)
        CHECK(executed.dword[i] == value + i);
}

static DXGKARG_SUBMITCOMMANDVIRTUAL virtual_args(osvgpu_wddm_context *c,
    ULONGLONG va, UINT bytes, UINT fence)
{
    DXGKARG_SUBMITCOMMANDVIRTUAL args;
    memset(&args, 0, sizeof(args));
    args.hContext = c;
    args.DmaBufferVirtualAddress = va;
    args.DmaBufferSize = bytes;
    args.SubmissionFenceId = fence;
    return args;
}

static NTSTATUS submit_args(const DXGKARG_SUBMITCOMMANDVIRTUAL *args)
{
    const NTSTATUS status = osvgpu_wddm_submit_command_virtual(&adapter, args);
    CHECK(!locks && !mutex_depth);
    return status;
}

static NTSTATUS submit(osvgpu_wddm_context *c, ULONGLONG va, UINT bytes,
    UINT fence)
{
    const DXGKARG_SUBMITCOMMANDVIRTUAL args = virtual_args(c, va, bytes, fence);
    return submit_args(&args);
}

/* A refusal on an idle queue: the one error Windows accepts, the reason, no
 * doorbell and no interrupt, and the fence completed at once. */
static void refused(DXGKARG_SUBMITCOMMANDVIRTUAL args, ULONG reason,
    UINT fence)
{
    const UINT rung = doorbells, notified = notifications;
    args.SubmissionFenceId = fence;
    CHECK(submit_args(&args) == STATUS_INVALID_PARAMETER);
    CHECK(adapter.gpuva_virtual_refusal == reason);
    CHECK(doorbells == rung && !adapter.graphics_queue_count);
    fences_are(fence, fence);
    CHECK(query_current_fence() == fence && notifications == notified &&
          adapter.graphics_last_submitted_fence == fence);
}

/* The wait before a free (osvgpu_wddm_drain_va_users) itself, for an
 * allocation last used by DMA buffer 1, on the queue as it is (card #272): the
 * 1 ms sleeps it takes, and what it counts and traces. It changes nothing in the
 * queue, and here nothing else runs while it sleeps (no hook is set), so a
 * packet that could retire does not. */
static void drained(const char *when, UINT sleeps, LONG waits, LONG gave_up)
{
    const LONG waits_before = adapter.va_drain_waits;
    const LONG gave_up_before = adapter.va_drain_gave_up;
    const ULONG count = adapter.graphics_queue_count;
    host_trace_count = 0;
    drain_sleeps = 0;
    drain_sleeps_allowed = TRUE;
    osvgpu_wddm_drain_va_users(&adapter, 1);
    drain_sleeps_allowed = FALSE;
    if (drain_sleeps != sleeps ||
        adapter.va_drain_waits - waits_before != waits ||
        adapter.va_drain_gave_up - gave_up_before != gave_up)
        printf("free wait, %s: %u sleeps, %ld waits, %ld give-ups\n", when,
               drain_sleeps, (long)(adapter.va_drain_waits - waits_before),
               (long)(adapter.va_drain_gave_up - gave_up_before));
    CHECK(drain_sleeps == sleeps &&
          adapter.va_drain_waits - waits_before == waits &&
          adapter.va_drain_gave_up - gave_up_before == gave_up);
    CHECK(traced_value(L"VaDrainWaitCountTrace") ==
              (waits ? (ULONG)adapter.va_drain_waits : ~0ull) &&
          traced_value(L"VaDrainGaveUpCountTrace") ==
              (gave_up ? (ULONG)adapter.va_drain_gave_up : ~0ull));
    CHECK(adapter.graphics_queue_count == count && !locks && !mutex_depth);
}

/* The GPU finishes the packet at the head and the completion timer sees it, as
 * either may while the wait before a free sleeps. */
static const osvgpu_wddm_process *retiring;
static ULONG retire_seen_sleeps;
static void head_retires(void)
{
    retire_seen_sleeps = drain_sleeps;
    CHECK(!locks && !mutex_depth);
    gpu_run(&retiring->virtual_channel);
    ran(8, 0xc0de0100u);
    tick();
}

/* A packet waiting behind another one was accepted while its space followed
 * VidMm. If that ends before its turn, it is not given to the channel. */
static void virtual_queued_recheck(BOOLEAN lost_reply)
{
    osvgpu_wddm_context *context_a, *context_b;

    virtual_adapter();
    virtual_device_count = 0;
    osvgpu_wddm_process *a = new_process(0x600, FALSE);
    osvgpu_wddm_process *b = new_process(0x700, FALSE);
    vidmm_maps(a, VIRTUAL_VA, 0, 1, FALSE);
    /* VidMm's first mapping was at 64 KiB on a guest (card #182): the host takes
     * it only in a space made with that base (the stand-in checks it). */
    vidmm_maps(a, 0x10000u, 6, 1, FALSE);
    CHECK(NT_SUCCESS(a->gpuva.failure));
    vidmm_maps(b, VIRTUAL_VA, 2, 1, FALSE);
    CHECK(open_context(new_device(a), TRUE, &context_a) == STATUS_SUCCESS);
    CHECK(open_context(new_device(b), TRUE, &context_b) == STATUS_SUCCESS);
    write_commands(0x10, 8, 0xc0de0100u);
    CHECK(submit(context_a, VIRTUAL_VA + 0x10, 32, 201) == STATUS_SUCCESS);
    CHECK(submit(context_b, VIRTUAL_VA + 0x10, 32, 202) == STATUS_SUCCESS);
    CHECK(adapter.graphics_queue_count == 2);
    /* A virtual packet lists no allocation, so a free of any used address waits
     * for both while they may still run. */
    CHECK(osvgpu_wddm_dma_may_be_queued(&adapter, 1));

    if (lost_reply) {
        adapter.rpc_poisoned = TRUE;
    } else {
        vidmm_maps(b, VIRTUAL_VA + 0x10000, 4, 1, TRUE);
        CHECK(!NT_SUCCESS(b->gpuva.failure));
    }

    /* A free that waits while the packet ahead still runs (card #295). The GPU
     * finishes that packet during the third sleep. B's turn then gives its
     * channel nothing, so nothing is left that could read the address: the wait
     * ends there, and counts a wait and no give-up. */
    const UINT rung = doorbells, faults = fault_notifications;
    const LONG waits_before = adapter.va_drain_waits;
    const LONG gave_up_before = adapter.va_drain_gave_up;
    CHECK(osvgpu_wddm_dma_may_be_queued(&adapter, 1));
    retiring = a;
    retire_seen_sleeps = 0;
    host_trace_count = 0;
    drain_sleeps = 0;
    drain_hook_sleep = 3;
    drain_hook = head_retires;
    drain_sleeps_allowed = TRUE;
    osvgpu_wddm_drain_va_users(&adapter, 1);
    drain_sleeps_allowed = FALSE;
    CHECK(drain_hook == NULL && retire_seen_sleeps == 3 && drain_sleeps == 3);
    CHECK(adapter.va_drain_waits - waits_before == 1 &&
          adapter.va_drain_gave_up == gave_up_before);
    CHECK(traced_value(L"VaDrainWaitCountTrace") ==
              (ULONG)adapter.va_drain_waits &&
          traced_value(L"VaDrainGaveUpCountTrace") == ~0ull);
    CHECK(!locks && !mutex_depth);
    fences_are(201, 201);
    CHECK(doorbells == rung && gp_put_of(&b->virtual_channel) == BIND_ENTRIES &&
          !adapter.graphics_submit_active &&
          adapter.graphics_queue_count == 1);
    CHECK(adapter.graphics_queued_fault_fence == 202 &&
          adapter.graphics_queued_fault_status == STATUS_DEVICE_NOT_READY);
    /* Held back, never shown to the host: no free waits for it (card #215). */
    CHECK(!osvgpu_wddm_dma_may_be_queued(&adapter, 1));
    /* Nor does the wait itself: with the held packet alone it returns without a
     * sleep and counts nothing. */
    drained("the held packet alone", 0, 0, 0);
    if (!lost_reply) {
        /* A packet accepted behind it has not been held back: it counts. */
        CHECK(submit(context_a, VIRTUAL_VA + 0x10, 32, 203) == STATUS_SUCCESS);
        CHECK(adapter.graphics_queue_count == 2 &&
              osvgpu_wddm_dma_may_be_queued(&adapter, 1));
    }

    if (!lost_reply) {
        /* The packet behind the held one counts, and the queue is not terminal
         * yet (the held head waits for its fault in MARKERS_MATCHED): the wait
         * sleeps its 2 s out and gives up. Its caller then frees, with that
         * packet queued. */
        CHECK(adapter.graphics_completion_state == OSVGPU_COMPLETION_MARKERS_MATCHED);
        /* The bound, written out: 2 s of 1 ms sleeps. */
        drained("a packet behind the held one", 2000, 1, 1);
        CHECK(osvgpu_wddm_dma_may_be_queued(&adapter, 1));
        /* The same queue while a reset is under way (card #295): the wait gives
         * up at once, counts it, and its caller frees with that packet queued.
         * The state is set here; no reset runs. */
        adapter.graphics_completion_state = OSVGPU_COMPLETION_RESETTING;
        drained("a resetting queue with a packet behind", 0, 1, 1);
        adapter.graphics_completion_state = OSVGPU_COMPLETION_MARKERS_MATCHED;
    } else {
        drained("a lost reply, before the fault", 0, 0, 0);
    }

    /* It takes the queued-fault path once its time is up. */
    now += OSVGPU_HEAD_TIMEOUT_100NS;
    tick();
    CHECK(fault_notifications == faults + 1 && faulted_fence == 202);
    fences_are(201, 201);
    /* The queue is terminal now. With a packet still queued behind the held one
     * the wait gives up at once and counts it, and its caller frees. With the
     * held packet alone there is nothing to wait for. */
    CHECK(adapter.graphics_completion_state == OSVGPU_COMPLETION_TERMINAL);
    if (!lost_reply)
        drained("the terminal queue with a packet behind", 0, 1, 1);
    else
        drained("the terminal queue with the held packet alone", 0, 0, 0);
}

/* The live mappings made through one object: VidMm's go through the space's
 * virtual memory object, a channel's own do not. */
static ULONG maps_through(ULONG handle)
{
    ULONG n = 0;
    for (ULONG i = 0; i < HOST_MAPS; ++i)
        n += host_maps[i].live && host_maps[i].dma == handle;
    return n;
}

/* The teardown after an unmap the host refused, refused in the destroy a failed
 * update makes or in the one the teardown's close makes (card #247). Either way
 * the close fails, and the mapping, the virtual memory object it was made
 * through and the address space stay at the host. The process record stays only
 * with a virtual channel: a space that a leaf update opened, with no virtual
 * context, has no channel stage, and its record is freed. The test processes
 * have no Windows process, so no reference to one is checked here. */
static void virtual_refused_unmap_teardown(BOOLEAN with_context,
    BOOLEAN in_update)
{
    virtual_adapter();
    virtual_device_count = 0;
    osvgpu_wddm_process *a = new_process(0x600, FALSE);
    osvgpu_wddm_device *device = NULL;
    osvgpu_wddm_context *context = NULL;
    if (with_context) {
        device = new_device(a);
        CHECK(open_context(device, TRUE, &context) == STATUS_SUCCESS);
    }
    vidmm_maps(a, VIRTUAL_VA, 0, 1, FALSE);
    CHECK(NT_SUCCESS(a->gpuva.failure));
    const ULONG vas = a->virtual_channel.vas_handle;
    const ULONG range = a->gpuva_virtual;
    const ULONG channel = a->virtual_channel.channel_handle;
    const ULONG group = a->virtual_channel.tsg_handle;
    const ULONG share = a->virtual_channel.share_handle;
    const PVOID push_page = a->virtual_channel.push_page;
    CHECK(maps_through(range) == 1 && a->virtual_channel.stage ==
        (with_context ? OSVGPU_WDDM_VIRTUAL_CHANNEL_STAGE : 0u));
    if (with_context)
        CHECK(osvgpu_wddm_destroy_context(context) == STATUS_SUCCESS);
    host_refuse_function = OSVGPU_FN_UNMAP_MEMORY_DMA;
    if (in_update) {
        /* A 64 KiB update fails the space without a host call of its own. */
        vidmm_maps(a, VIRTUAL_VA + 0x10000, 4, 1, TRUE);
        CHECK(!host_refuse_function && !NT_SUCCESS(a->gpuva.failure));
    }
    if (with_context)
        osvgpu_wddm_release_process(device->process); /* DestroyDevice */
    CHECK(osvgpu_wddm_destroy_process(&adapter, a) == STATUS_SUCCESS &&
          !host_refuse_function);
    CHECK(traced_value(L"GpuVaDestroyStatusTrace") ==
              (ULONG)STATUS_UNSUCCESSFUL);
    CHECK(maps_through(range) == 1 && host_find(range) < HOST_OBJECTS &&
          host_find(vas) < HOST_OBJECTS);
    if (!with_context) {
        CHECK(a->magic == 0); /* the record was freed */
        return;
    }
    /* The record is kept, with the channel's group, context share and pages;
     * the channel itself was freed first. */
    CHECK(a->magic != 0 && a->gpuva_virtual == range);
    CHECK(host_find(channel) == HOST_OBJECTS &&
          host_find(group) < HOST_OBJECTS &&
          host_find(share) < HOST_OBJECTS &&
          a->virtual_channel.push_page == push_page &&
          host_page_used[((PUCHAR)push_page - host_pages[0]) / PAGE_SIZE]);
}

/* The other half of card #215's rule (from its review, card #245): a virtual
 * packet whose start succeeded is running, and a free waits for it like for
 * any other. Were the never-started mark set before its start was checked, it
 * would not count here. */
static void virtual_running_counts(void)
{
    osvgpu_wddm_context *context_a, *context_b;

    virtual_adapter();
    virtual_device_count = 0;
    osvgpu_wddm_process *a = new_process(0x600, FALSE);
    osvgpu_wddm_process *b = new_process(0x700, FALSE);
    vidmm_maps(a, VIRTUAL_VA, 0, 1, FALSE);
    vidmm_maps(a, 0x10000u, 6, 1, FALSE);
    CHECK(NT_SUCCESS(a->gpuva.failure));
    vidmm_maps(b, VIRTUAL_VA, 2, 1, FALSE);
    CHECK(open_context(new_device(a), TRUE, &context_a) == STATUS_SUCCESS);
    CHECK(open_context(new_device(b), TRUE, &context_b) == STATUS_SUCCESS);
    write_commands(0x10, 8, 0xc0de0100u);
    write_commands(2u * PAGE_SIZE + 0x10, 8, 0xc0de0200u);
    CHECK(submit(context_a, VIRTUAL_VA + 0x10, 32, 201) == STATUS_SUCCESS);
    CHECK(submit(context_b, VIRTUAL_VA + 0x10, 32, 202) == STATUS_SUCCESS);
    CHECK(adapter.graphics_queue_count == 2);

    /* A completes and B starts and runs: a free still waits for it. */
    gpu_run(&a->virtual_channel);
    ran(8, 0xc0de0100u);
    tick();
    fences_are(201, 201);
    CHECK(adapter.graphics_submit_active && adapter.graphics_queue_count == 1);
    CHECK(osvgpu_wddm_dma_may_be_queued(&adapter, 1));
    CHECK(adapter.graphics_queue[adapter.graphics_queue_head].dma_epoch !=
          OSVGPU_WDDM_DMA_EPOCH_NEVER_STARTED);

    /* B completes too, and then nothing is queued. */
    gpu_run(&b->virtual_channel);
    ran(8, 0xc0de0200u);
    tick();
    fences_are(202, 202);
    CHECK(!adapter.graphics_queue_count &&
          !osvgpu_wddm_dma_may_be_queued(&adapter, 1));
}

/* The copy consumer of the process channel (card #264). */
static NTSTATUS copy_escape(osvgpu_wddm_device *device, osvgpu_wddm_context *context,
    osvgpu_escape_packet *packet)
{
    DXGKARG_ESCAPE args;
    memset(&args, 0, sizeof(args));
    memset(packet, 0, sizeof(*packet));
    packet->magic = OSVGPU_ESCAPE_MAGIC;
    packet->version = OSVGPU_ESCAPE_VERSION;
    packet->operation = OSVGPU_ESCAPE_BIND_PROCESS_COPY;
    args.hDevice = device;
    args.hContext = context;
    args.pPrivateDriverData = packet;
    args.PrivateDriverDataSize = sizeof(*packet);
    const NTSTATUS status = osvgpu_wddm_bind_process_copy(&adapter, &args, packet);
    CHECK(!locks && !mutex_depth);
    return status;
}

/* FERMI_TWOD_A objects the stand-in host holds on a channel. */
static ULONG twod_objects_on(const osvgpu_wddm_compute_channel *state)
{
    ULONG n = 0;
    for (ULONG i = 0; i < HOST_OBJECTS; ++i)
        n += host_objects[i].kind == HOST_CLASS &&
            host_objects[i].hclass == OSVGPU_TWOD_CLASS &&
            host_objects[i].channel == state->channel_handle;
    return n;
}

#define COPY_SRC_VA 0x300000ull
#define COPY_DST_VA 0x310000ull
#define COPY_PROGRESS 0xf00u

/* What D3D12's CopyBufferRegion records (osvgpu_umd_d3d12_copy.inc), then
 * the release of the submission's number, at `offset` of RAM page 0. Returns
 * the bytes. */
static UINT copy_commands(ULONG offset, ULONGLONG src_offset, ULONGLONG dst_offset,
    UINT bytes, ULONG number)
{
    const osvgpu_twod_buffer src = {COPY_SRC_VA, PAGE_SIZE};
    const osvgpu_twod_buffer dst = {COPY_DST_VA, 2u * PAGE_SIZE};
    uint32_t words[OSVGPU_TWOD_BYTE_COPY_DWORDS + OSVGPU_HOST_SEMA_DWORDS];
    size_t n = 0;
    CHECK(osvgpu_encode_twod_bytes(&src, &dst, src_offset, dst_offset, bytes, words,
        OSVGPU_TWOD_BYTE_COPY_DWORDS, &n) == OSVGPU_OK && n == OSVGPU_TWOD_COPY_DWORDS);
    const ULONGLONG progress = VIRTUAL_VA + COPY_PROGRESS;
    words[n++] = OSVGPU_HOST_SEMA_HDR;
    words[n++] = (uint32_t)(progress >> 32);
    words[n++] = (uint32_t)progress;
    words[n++] = number;
    words[n++] = OSVGPU_HOST_SEMA_D & ~(1u << 20);
    memcpy(host_ram[0] + offset, words, n * sizeof(*words));
    return (UINT)(n * sizeof(*words));
}

/* Runs the channel's GPFIFO as methods; the copy object is there or not as
 * the stand-in host says. */
static void gpu_run_methods(const osvgpu_wddm_compute_channel *state)
{
    memset(&gpu_standin, 0, sizeof(gpu_standin));
    gpu_standin.twod_bound = twod_objects_on(state) == 1;
    gpu_methods = TRUE;
    gpu_run(state);
    gpu_methods = FALSE;
}

static void virtual_copy(void)
{
    osvgpu_wddm_context *context_a, *context_b, *context_s, *other;
    osvgpu_escape_packet packet;

    virtual_adapter();
    virtual_device_count = 0;
    osvgpu_wddm_process *paging = new_process(0x500, TRUE);
    osvgpu_wddm_process *a = new_process(0x600, FALSE);
    osvgpu_wddm_process *b = new_process(0x700, FALSE);
    /* Commands at VIRTUAL_VA, a source page and two destination pages. */
    vidmm_maps(a, VIRTUAL_VA, 0, 1, FALSE);
    vidmm_maps(a, COPY_SRC_VA, 4, 1, FALSE);
    vidmm_maps(a, COPY_DST_VA, 5, 2, FALSE);
    vidmm_maps(b, VIRTUAL_VA, 8, 1, FALSE);
    osvgpu_wddm_device *device_a = new_device(a);
    osvgpu_wddm_device *device_b = new_device(b);
    osvgpu_wddm_device *device_s = new_device(paging);
    CHECK(open_context(device_a, TRUE, &context_a) == STATUS_SUCCESS);
    CHECK(open_context(device_s, TRUE, &context_s) == STATUS_SUCCESS &&
          !context_s->virtual_process);
    CHECK(a->virtual_channel.copy_state == OSVGPU_VIRTUAL_COPY_NONE &&
          !twod_objects_on(&a->virtual_channel));

    /* Malformed requests are refused before anything is asked. */
    ULONG calls = host_calls;
    DXGKARG_ESCAPE bad;
    memset(&bad, 0, sizeof(bad));
    CHECK(copy_escape(device_b, context_a, &packet) == STATUS_INVALID_PARAMETER);
    CHECK(copy_escape(NULL, NULL, &packet) == STATUS_INVALID_PARAMETER);
    bad.hContext = context_a;
    bad.pPrivateDriverData = &packet;
    bad.PrivateDriverDataSize = sizeof(packet) - 4u;
    CHECK(osvgpu_wddm_bind_process_copy(&adapter, &bad, &packet) ==
          STATUS_INVALID_PARAMETER);
    packet.payload[1] = 1;
    bad.PrivateDriverDataSize = sizeof(packet);
    CHECK(osvgpu_wddm_bind_process_copy(&adapter, &bad, &packet) ==
          STATUS_INVALID_PARAMETER);
    /* The paging process has no virtual channel. */
    CHECK(copy_escape(device_s, context_s, &packet) == STATUS_NOT_SUPPORTED &&
          packet.status == (ULONG)STATUS_NOT_SUPPORTED && !packet.payload[0]);
    /* The escape never makes a channel: only CreateContext does, after card
     * #175's verdict in a probe build. B has no virtual context yet. */
    CHECK(copy_escape(device_b, NULL, &packet) == STATUS_DEVICE_NOT_READY &&
          packet.status == (ULONG)STATUS_DEVICE_NOT_READY && !packet.payload[0] &&
          b->virtual_channel.stage == 0 && !b->virtual_channel.channel_handle &&
          b->virtual_channel.copy_state == OSVGPU_VIRTUAL_COPY_NONE);
    CHECK(host_calls == calls);

    /* Bound through the D3D12 queue's context: one object, a child of the
     * process's own channel. A second request asks the host nothing. */
    CHECK(copy_escape(NULL, context_a, &packet) == STATUS_SUCCESS &&
          !packet.status && packet.payload[0] == OSVGPU_TWOD_CLASS);
    CHECK(host_calls == calls + 1 && twod_objects_on(&a->virtual_channel) == 1 &&
          a->virtual_channel.copy_state == OSVGPU_VIRTUAL_COPY_BOUND &&
          a->virtual_channel.copy_wanted);
    CHECK(traced_value(L"GpuVaVirtualCopyStatusTrace") == 0 &&
          traced_value(L"GpuVaVirtualCopyStateTrace") ==
              (((ULONGLONG)OSVGPU_WDDM_VIRTUAL_CHANNEL_STAGE << 32) |
               OSVGPU_VIRTUAL_COPY_BOUND));
    CHECK(copy_escape(device_a, NULL, &packet) == STATUS_SUCCESS &&
          packet.payload[0] == OSVGPU_TWOD_CLASS && host_calls == calls + 1);

    /* A copy through VidMm's addresses: 300 bytes from an odd source offset
     * into the destination across its page boundary, then the progress
     * release. Every other destination byte stays. */
    for (ULONG i = 0; i < PAGE_SIZE; ++i)
        host_ram[4][i] = (UCHAR)(i * 7u + 3u);
    memset(host_ram[5], 0xee, PAGE_SIZE);
    memset(host_ram[6], 0xee, PAGE_SIZE);
    UINT bytes = copy_commands(0x100, 5, 4000, 300, 0x2640001u);
    CHECK(submit(context_a, VIRTUAL_VA + 0x100, bytes, 301) == STATUS_SUCCESS);
    gpu_run_methods(&a->virtual_channel);
    CHECK(!gpu_standin.fault && gpu_standin.copies == 1 &&
          gpu_standin.copied_bytes == 300 && gpu_standin.releases == 1);
    for (ULONG i = 0; i < 2u * PAGE_SIZE; ++i) {
        const UCHAR got = i < PAGE_SIZE ? host_ram[5][i] : host_ram[6][i - PAGE_SIZE];
        CHECK(got == (i >= 4000 && i < 4300 ? (UCHAR)((i - 4000 + 5) * 7u + 3u) : 0xee));
    }
    CHECK(*(ULONG *)(host_ram[0] + COPY_PROGRESS) == 0x2640001u);
    tick();
    fences_are(301, 301);
    CHECK(!adapter.graphics_queue_count);

    /* The same words on a channel without the object: the stand-in faults at
     * SET_OBJECT, as a channel would. So the request is what makes them safe. */
    memset(&gpu_standin, 0, sizeof(gpu_standin));
    gpu_vas = a->virtual_channel.vas_handle;
    standin_execute((const uint32_t *)(host_ram[0] + 0x100), bytes / 4u,
        gpu_translate, NULL, &gpu_standin);
    CHECK(gpu_standin.fault == 2 && !gpu_standin.copies);

    /* A host that refuses the class: the request fails, nothing else does.
     * The channel and its context go on, the adapter is not stopped, and the
     * host is not asked again for that channel. */
    CHECK(open_context(device_b, TRUE, &context_b) == STATUS_SUCCESS);
    host_refuse_class = OSVGPU_TWOD_CLASS;
    calls = host_calls;
    const UINT faults = fault_notifications;
    CHECK(copy_escape(NULL, context_b, &packet) == STATUS_UNSUCCESSFUL &&
          packet.status == (ULONG)STATUS_UNSUCCESSFUL && !packet.payload[0]);
    CHECK(host_calls == calls + 1 && !twod_objects_on(&b->virtual_channel) &&
          b->virtual_channel.copy_state == OSVGPU_VIRTUAL_COPY_REFUSED &&
          !b->virtual_channel.copy_wanted && !adapter.rpc_poisoned &&
          b->virtual_channel.stage == OSVGPU_WDDM_VIRTUAL_CHANNEL_STAGE);
    CHECK(traced_value(L"GpuVaVirtualCopyStatusTrace") == (ULONG)STATUS_UNSUCCESSFUL);
    CHECK(copy_escape(device_b, NULL, &packet) == STATUS_NOT_SUPPORTED &&
          host_calls == calls + 1);
    host_refuse_class = 0;
    for (ULONG i = 0; i < 8; ++i) /* B's command page is RAM page 8 */
        ((ULONG *)(host_ram[8] + 0x10))[i] = 0xc0de0400u + i;
    CHECK(submit(context_b, VIRTUAL_VA + 0x10, 32, 302) == STATUS_SUCCESS);
    gpu_run(&b->virtual_channel);
    ran(8, 0xc0de0400u);
    tick();
    fences_are(302, 302);
    CHECK(fault_notifications == faults && adapter.graphics_accepting_submissions);
    /* Another context of the process opens as before. */
    CHECK(open_context(device_b, TRUE, &other) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_destroy_context(other) == STATUS_SUCCESS);

    /* A reset frees the channel and its objects. The channel made again for
     * the next context gets the copy object back before the context has it;
     * if the host refuses it then, there is no context. */
    osvgpu_wddm_submit_packet reset_packet;
    memset(&reset_packet, 0, sizeof(reset_packet));
    reset_packet.compute_channel = &a->virtual_channel;
    CHECK(osvgpu_wddm_quiesce_scheduled_channel(&adapter, &reset_packet) == STATUS_SUCCESS);
    CHECK(a->virtual_channel.stage == 5 && !twod_objects_on(&a->virtual_channel) &&
          a->virtual_channel.copy_state == OSVGPU_VIRTUAL_COPY_NONE &&
          a->virtual_channel.copy_wanted);
    host_refuse_class = OSVGPU_TWOD_CLASS;
    /* CreateContext reports a failed virtual channel as STATUS_NO_MEMORY. */
    CHECK(open_context(device_a, TRUE, &other) == STATUS_NO_MEMORY);
    CHECK(a->virtual_channel.copy_state == OSVGPU_VIRTUAL_COPY_REFUSED);
    /* The channel was made again, but without the object that the process's
     * older contexts may still name (review B1): their D3D12 lists record
     * SET_OBJECT 0x902d, a class error on the channel. So a channel that once
     * had the object takes nothing until it has it again: the submission is
     * refused, its fence completes, and nothing reaches the channel. */
    CHECK(a->virtual_channel.stage == OSVGPU_WDDM_VIRTUAL_CHANNEL_STAGE &&
          !twod_objects_on(&a->virtual_channel) && a->virtual_channel.copy_wanted);
    {
        const UINT refused_faults = fault_notifications;
        const UINT refused_bytes = copy_commands(0x400, 0, 0, 128, 0x2640003u);
        refused(virtual_args(context_a, VIRTUAL_VA + 0x400, refused_bytes, 0),
            OSVGPU_VIRTUAL_REFUSE_CHANNEL, 303);
        CHECK(fault_notifications == refused_faults &&
              adapter.graphics_accepting_submissions &&
              *(ULONG *)(host_ram[0] + COPY_PROGRESS) == 0x2640001u);
    }
    /* That refusal is kept for this channel; a channel made again asks anew. */
    CHECK(osvgpu_wddm_quiesce_scheduled_channel(&adapter, &reset_packet) == STATUS_SUCCESS);
    host_refuse_class = 0;
    CHECK(open_context(device_a, TRUE, &other) == STATUS_SUCCESS &&
          twod_objects_on(&a->virtual_channel) == 1 &&
          a->virtual_channel.copy_state == OSVGPU_VIRTUAL_COPY_BOUND);
    bytes = copy_commands(0x400, 0, 0, 128, 0x2640002u);
    CHECK(submit(other, VIRTUAL_VA + 0x400, bytes, 304) == STATUS_SUCCESS);
    gpu_run_methods(&a->virtual_channel);
    CHECK(!gpu_standin.fault && gpu_standin.copies == 1 &&
          !memcmp(host_ram[5], host_ram[4], 128) &&
          *(ULONG *)(host_ram[0] + COPY_PROGRESS) == 0x2640002u);
    tick();
    fences_are(304, 304);
    /* With the object back, the older context runs copies again. */
    bytes = copy_commands(0x600, 0, 128, 64, 0x2640004u);
    CHECK(submit(context_a, VIRTUAL_VA + 0x600, bytes, 305) == STATUS_SUCCESS);
    gpu_run_methods(&a->virtual_channel);
    CHECK(!gpu_standin.fault && gpu_standin.copies == 1 &&
          !memcmp(host_ram[5] + 128, host_ram[4], 64) &&
          *(ULONG *)(host_ram[0] + COPY_PROGRESS) == 0x2640004u);
    tick();
    fences_are(305, 305);

    /* Teardown: the object goes with its channel. */
    CHECK(osvgpu_wddm_destroy_context(other) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_destroy_context(context_a) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_destroy_context(context_b) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_destroy_context(context_s) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_destroy_process(&adapter, a) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_destroy_process(&adapter, b) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_destroy_process(&adapter, paging) == STATUS_SUCCESS);
    osvgpu_wddm_release_process(device_a->process);
    osvgpu_wddm_release_process(device_b->process);
    osvgpu_wddm_release_process(device_s->process);
    for (ULONG kind = HOST_VAS; kind <= HOST_CLASS; ++kind)
        CHECK(!host_count(kind));
    for (ULONG i = 0; i < HOST_PAGES; ++i)
        CHECK(!host_page_used[i]);
    CHECK(!adapter.gpuva_handles && !mutex_depth && !locks);
    puts("WDDM virtual submission: the process channel's copy object (card #264): "
         "bound on request through a context, a byte copy through VidMm's "
         "addresses before the progress release and the fence, a refused bind "
         "that fails only the request, no channel made by the request, older "
         "contexts refused while a rebuilt channel lacks the object, and the "
         "object back after a reset passed");
}

#if OSVGPU_INTERNAL_GPUVA_OVERLAP_PROBE
#include "test_wddm_virtual_probe_cases.inc"
#endif

#if OSVGPU_INTERNAL_COMPUTE_BIND
/* Card #606: the channel's AMPERE_DMA_COPY_B object, asked of the host when
 * the channel is made and bound on subchannel 4 in the compute bind's
 * segment. The host takes only its GRCE instance; with none, the channel
 * keeps compute alone and its contexts work as before. */
static void virtual_copy_engine(void)
{
    osvgpu_wddm_context *context, *other;
    osvgpu_wddm_submit_packet reset_packet;

    virtual_adapter();
    virtual_device_count = 0;
    compute_binds = ce_binds = 0;
    osvgpu_wddm_process *a = new_process(0x900, FALSE);
    vidmm_maps(a, VIRTUAL_VA, 0, 1, FALSE);
    osvgpu_wddm_device *device = new_device(a);
    memset(&reset_packet, 0, sizeof(reset_packet));
    reset_packet.compute_channel = &a->virtual_channel;

    printf("virtual copy engine: GRCE instance 0\n");
    CHECK(open_context(device, TRUE, &context) == STATUS_SUCCESS);
    CHECK(host_ce_asks == 1 && ce_objects_on(&a->virtual_channel) == 1 &&
          compute_binds == 1 && ce_binds == 1 &&
          gp_put_of(&a->virtual_channel) == 1);
    write_commands(0x10, 8, 0xc0de0900u);
    CHECK(submit(context, VIRTUAL_VA + 0x10, 32, 401) == STATUS_SUCCESS);
    gpu_run(&a->virtual_channel);
    ran(8, 0xc0de0900u);
    tick();
    fences_are(401, 401);
    /* Another context on the channel asks nothing; its destroy records the
     * instance and the host's answer. */
    ULONG calls = host_calls;
    CHECK(open_context(device, TRUE, &other) == STATUS_SUCCESS &&
          host_calls == calls);
    CHECK(osvgpu_wddm_destroy_context(other) == STATUS_SUCCESS &&
          traced_value(L"GpuVaVirtualCopyEngineTrace") == 0);

    /* A channel made again, on a host whose GRCE is instance 3: 0 to 2 are
     * refused, 3 is kept, and the next channel asks for 3 first. */
    CHECK(osvgpu_wddm_quiesce_scheduled_channel(&adapter, &reset_packet) == STATUS_SUCCESS);
    CHECK(!ce_objects_on(&a->virtual_channel));
    host_grce_instance = 3;
    ULONG asks = host_ce_asks;
    CHECK(open_context(device, TRUE, &other) == STATUS_SUCCESS);
    CHECK(host_ce_asks == asks + 4u && ce_objects_on(&a->virtual_channel) == 1 &&
          compute_binds == 2 && ce_binds == 2 && !adapter.rpc_poisoned);
    CHECK(osvgpu_wddm_destroy_context(other) == STATUS_SUCCESS &&
          traced_value(L"GpuVaVirtualCopyEngineTrace") == (3ull << 32));
    CHECK(osvgpu_wddm_quiesce_scheduled_channel(&adapter, &reset_packet) == STATUS_SUCCESS);
    asks = host_ce_asks;
    CHECK(open_context(device, TRUE, &other) == STATUS_SUCCESS);
    CHECK(host_ce_asks == asks + 1u && ce_binds == 3);
    CHECK(osvgpu_wddm_destroy_context(other) == STATUS_SUCCESS);

    /* No GRCE: all ten refused. The compute bind goes alone, the context is
     * given out and runs work, and the host is not asked again for the
     * channel. */
    printf("virtual copy engine: refused\n");
    CHECK(osvgpu_wddm_quiesce_scheduled_channel(&adapter, &reset_packet) == STATUS_SUCCESS);
    host_grce_instance = HOST_NO_GRCE;
    asks = host_ce_asks;
    CHECK(open_context(device, TRUE, &other) == STATUS_SUCCESS);
    CHECK(host_ce_asks == asks + 10u && !ce_objects_on(&a->virtual_channel) &&
          compute_binds == 4 && ce_binds == 3 && !adapter.rpc_poisoned &&
          adapter.graphics_accepting_submissions &&
          gp_put_of(&a->virtual_channel) == 1);
    write_commands(0x10, 8, 0xc0de0a00u);
    CHECK(submit(other, VIRTUAL_VA + 0x10, 32, 402) == STATUS_SUCCESS);
    gpu_run(&a->virtual_channel);
    ran(8, 0xc0de0a00u);
    tick();
    fences_are(402, 402);
    CHECK(osvgpu_wddm_destroy_context(other) == STATUS_SUCCESS &&
          traced_value(L"GpuVaVirtualCopyEngineTrace") ==
              ((0xffffffffull << 32) | (ULONG)STATUS_UNSUCCESSFUL));
    calls = host_calls;
    CHECK(open_context(device, TRUE, &other) == STATUS_SUCCESS &&
          host_calls == calls);
    CHECK(osvgpu_wddm_destroy_context(other) == STATUS_SUCCESS);
    host_grce_instance = 0;

    /* Teardown: the object went with its channel. */
    CHECK(osvgpu_wddm_destroy_context(context) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_destroy_process(&adapter, a) == STATUS_SUCCESS);
    osvgpu_wddm_release_process(device->process);
    for (ULONG kind = HOST_VAS; kind <= HOST_CLASS; ++kind)
        CHECK(!host_count(kind));
    CHECK(!adapter.gpuva_handles && !mutex_depth && !locks);
    puts("virtual copy engine cases passed: AMPERE_DMA_COPY_B on subchannel 4 "
         "with the compute bind, the host's GRCE found in turn and asked first "
         "next time, all refused leaves compute working, freed with the channel");
}
#endif

#include "test_wddm_virtual_connections.inc"

#include "test_wddm_virtual_faults.inc"
#include "test_wddm_virtual_escapes.inc"

#if OSVGPU_INTERNAL_NVUMD_SUBMIT
static void virtual_watched_mapping_boundaries(void)
{
    virtual_adapter();
    osvgpu_wddm_process *process = new_process(0x600, FALSE);
    vidmm_maps(process, OSVGPU_WATCH_VA_START - 2 * OSVGPU_GPUVA_PAGE_BYTES,
               0, 2, FALSE);
    vidmm_maps(process, OSVGPU_WATCH_VA_END, 2, 1, FALSE);
    CHECK(adapter.mapping_history.count >= 2 && adapter.watched_mappings.count == 0);
    vidmm_maps(process, OSVGPU_WATCH_VA_START - 3 * OSVGPU_GPUVA_PAGE_BYTES,
               4, 4, FALSE);
    CHECK(adapter.watched_mappings.count >= 1);
    CHECK(adapter.watched_mappings.records[0].operation == OsGpuMap &&
          adapter.watched_mappings.records[0].status == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_destroy_process(&adapter, process) == STATUS_SUCCESS);
}
#endif

#ifdef OSVGPU_TEST_NVUMD_4G
static void nvumd_map_one_mib(void)
{
    static DXGK_PTE ptes[256];
    const ULONGLONG va = 0x100000000ull;
    virtual_adapter();
    host_overlap_rules = TRUE;
    host_next_va = va;
    osvgpu_wddm_process *p = new_process(0x630, FALSE);
    osvgpu_wddm_device *d = new_device(p);
    osvgpu_wddm_context *c;
    CHECK(open_context(d, TRUE, &c) == STATUS_SUCCESS);
#if OSVGPU_INTERNAL_FIXED_ALIAS_609
    CHECK(p->virtual_channel.gpfifo_gpu_va ==
          osvgpu_nvumd_fixed_alias_va(p->virtual_channel.gpfifo_virtual_handle));
    CHECK(p->virtual_channel.push_gpu_va ==
          osvgpu_nvumd_fixed_alias_va(p->virtual_channel.push_virtual_handle));
#endif
    for (ULONG i = 0; i < RTL_NUMBER_OF(ptes); ++i) {
        ptes[i].Valid = 1;
        ptes[i].PageAddress = HOST_RAM_FRAME + i;
    }
    DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE update = {0};
    update.hProcess = p;
    update.FirstPteVirtualAddress = va;
    update.pPageTableEntries = ptes;
    update.NumPageTableEntries = RTL_NUMBER_OF(ptes);
    osvgpu_wddm_gpuva_leaf(&adapter, &update);
#if OSVGPU_INTERNAL_NVUMD_4G_RESERVATION
    CHECK(p->gpuva.failure == STATUS_SUCCESS);
    for (ULONG i = 0; i < RTL_NUMBER_OF(ptes); ++i)
        CHECK(host_translate(p->virtual_channel.vas_handle, va + i * PAGE_SIZE) ==
              host_ram[i]);
#else
    CHECK(p->gpuva.failure == STATUS_UNSUCCESSFUL &&
          adapter.gpuva_refused_function == OSVGPU_FN_MAP_MEMORY_DMA &&
          adapter.gpuva_refused_result == 0x51);
#endif
    CHECK(osvgpu_wddm_destroy_context(c) == STATUS_SUCCESS);
    osvgpu_wddm_release_process(d->process);
    CHECK(osvgpu_wddm_destroy_process(&adapter, p) == STATUS_SUCCESS);
    CHECK(!adapter.gpuva_handles);
    for (ULONG i = 0; i < HOST_OBJECTS; ++i)
        CHECK(host_objects[i].kind == HOST_NONE);
    for (ULONG i = 0; i < HOST_PAGES; ++i)
        CHECK(!host_page_used[i]);
    puts(OSVGPU_INTERNAL_NVUMD_4G_RESERVATION ?
        "1 MiB at 4 GiB: all 256 translations and teardown passed" :
        "1 MiB at 4 GiB control: reproduced MAP_MEMORY_DMA result 0x51");
}
#endif

static void virtual_submission(void)
{
    osvgpu_wddm_context *context_a, *context_b, *ordinary_a, *context_s, *other;

    virtual_adapter();
    osvgpu_wddm_process *paging = new_process(0x500, TRUE);
    osvgpu_wddm_process *a = new_process(0x600, FALSE);
    osvgpu_wddm_process *b = new_process(0x700, FALSE);
    CHECK(!paging->gpuva_listed && a->gpuva_listed && b->gpuva_listed);

    /* VidMm maps the same address in two processes, to different pages. */
    vidmm_maps(paging, VIRTUAL_VA, 8, 1, FALSE);
    CHECK(!host_calls);
#if OSVGPU_INTERNAL_NVUMD_SUBMIT
    const ULONGLONG watched_va = OSVGPU_WATCH_VA_START + PAGE_SIZE;
    vidmm_maps(a, watched_va, 0, 2, FALSE);
    CHECK(adapter.mapping_history.count == 1 && adapter.watched_mappings.count == 1);
    const osvgpu_mapping_record *mapped = &adapter.mapping_history.records[0];
    CHECK(mapped->operation == OsGpuMap && mapped->address == watched_va &&
          mapped->pages == 2 && mapped->vas == a->virtual_channel.vas_handle &&
          mapped->status == STATUS_SUCCESS && mapped->reserved == 0);
    /* Remove this known mapping through VidMm before restoring it for
     * submission. Channel-private host mappings have a different lifetime. */
    DXGK_PTE invalid[2] = {0};
    DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE clear = {0};
    clear.hProcess = a;
    clear.FirstPteVirtualAddress = watched_va;
    clear.pPageTableEntries = invalid;
    clear.NumPageTableEntries = RTL_NUMBER_OF(invalid);
    osvgpu_wddm_gpuva_leaf(&adapter, &clear);
    CHECK(adapter.mapping_history.count == 3);
    const osvgpu_mapping_record *unmap = &adapter.mapping_history.records[1];
    const osvgpu_mapping_record *release = &adapter.mapping_history.records[2];
    CHECK(unmap->operation == OsGpuUnmap && release->operation == OsGpuRelease);
    CHECK(unmap->address == mapped->address && release->address == mapped->address &&
          unmap->memory == mapped->memory && release->memory == mapped->memory &&
          unmap->pages == 2 && release->pages == 2 &&
          unmap->status == STATUS_SUCCESS && release->status == STATUS_SUCCESS);
    CHECK(adapter.watched_mappings.count == 3);
    CHECK(!memcmp(adapter.watched_mappings.records, adapter.mapping_history.records,
                  3 * sizeof(*mapped)));
#endif
    vidmm_maps(a, VIRTUAL_VA, 0, 2, FALSE);
    vidmm_maps(b, VIRTUAL_VA, 2, 1, FALSE);
#if OSVGPU_INTERNAL_NVUMD_SUBMIT
    CHECK(adapter.watched_mappings.count == 3);
#endif
    CHECK(host_count(HOST_VAS) == 2 && a->virtual_channel.vas_handle &&
          a->virtual_channel.vas_handle != b->virtual_channel.vas_handle);

    /* An ordinary context, and a virtual one of the paging process, get no
     * channel and make no host call. */
    osvgpu_wddm_device *device_a = new_device(a);
    osvgpu_wddm_device *device_b = new_device(b);
    osvgpu_wddm_device *device_s = new_device(paging);
    const ULONG calls = host_calls;
    CHECK(open_context(device_a, FALSE, &ordinary_a) == STATUS_SUCCESS &&
          !ordinary_a->virtual_process);
    CHECK(open_context(device_s, TRUE, &context_s) == STATUS_SUCCESS &&
          !context_s->virtual_process);
    CHECK(host_calls == calls && !a->virtual_channel.stage);

    /* A virtual context: a channel group in the space VidMm's mappings are
     * in, with a compute and a 3D object. */
    CHECK(open_context(device_a, TRUE, &context_a) == STATUS_SUCCESS &&
          context_a->virtual_process == a);
#if OSVGPU_INTERNAL_NVUMD_SUBMIT
    CHECK(adapter.channel_bindings.count == 1);
    const osvgpu_channel_binding *binding = adapter.channel_bindings.records;
    CHECK(binding->ordinal == 1 && binding->channel == a->virtual_channel.channel_handle &&
          binding->work_token == a->virtual_channel.work_token &&
          binding->tsg == a->virtual_channel.tsg_handle && binding->reserved == 0 &&
          binding->context_share == a->virtual_channel.share_handle &&
          binding->vas == adapter.watched_mappings.records[0].vas);
#endif
    CHECK(a->virtual_channel.stage == OSVGPU_WDDM_VIRTUAL_CHANNEL_STAGE);
    CHECK(host_objects[host_expect(a->virtual_channel.tsg_handle,
              HOST_TSG)].vas == a->virtual_channel.vas_handle);
    CHECK(host_objects[host_expect(a->virtual_channel.class_handle,
              HOST_CLASS)].hclass == OSVGPU_ADA_COMPUTE_A);
    CHECK(host_objects[host_expect(a->virtual_channel.graphics_handle,
              HOST_CLASS)].hclass == OSVGPU_ADA_A);
    CHECK(traced_value(L"GpuVaVirtualContextStatusTrace") == 0 &&
          traced_value(L"GpuVaVirtualChannelStageTrace") == 10);
#if OSVGPU_INTERNAL_COMPUTE_BIND
    /* Card #600: the compute object went onto subchannel 1 on the channel
     * itself before the context was given out; the release landed. */
    CHECK(a->virtual_channel.compute_bind == OSVGPU_VIRTUAL_COMPUTE_BOUND &&
          compute_binds == 1 && gp_put_of(&a->virtual_channel) == 1 &&
          rung_token == a->virtual_channel.work_token &&
          traced_value(L"GpuVaVirtualComputeBindTrace") ==
              ((ULONGLONG)OSVGPU_ADA_COMPUTE_A << 32) &&
          traced_value(L"GpuVaVirtualComputeBindValueTrace") ==
              ((1ull << 32) | OSVGPU_VIRTUAL_COMPUTE_PAYLOAD));
#endif
    const ULONG made = host_calls;
    CHECK(open_context(device_a, TRUE, &other) == STATUS_SUCCESS &&
          host_calls == made);
#if OSVGPU_INTERNAL_COMPUTE_BIND
    /* A second context on the same channel binds nothing again. */
    CHECK(compute_binds == 1 && gp_put_of(&a->virtual_channel) == 1);
#endif
    CHECK(osvgpu_wddm_destroy_context(other) == STATUS_SUCCESS);
    CHECK(open_context(device_b, TRUE, &context_b) == STATUS_SUCCESS);
    CHECK(b->virtual_channel.work_token != a->virtual_channel.work_token);
#if OSVGPU_INTERNAL_COMPUTE_BIND
    CHECK(b->virtual_channel.compute_bind == OSVGPU_VIRTUAL_COMPUTE_BOUND &&
          compute_binds == 2);
#endif

    /* The commands at a VidMm address reach the GPU: the pages VidMm named,
     * through the process's own space, across a page boundary. */
    write_commands(0x10, 8, 0xc0de0100u);
    write_commands(2u * PAGE_SIZE + 0x10, 8, 0xc0de0200u);
    CHECK(submit(context_a, VIRTUAL_VA + 0x10, 32, 101) == STATUS_SUCCESS);
    CHECK(rung_token == a->virtual_channel.work_token &&
          gp_put_of(&a->virtual_channel) == BIND_ENTRIES + 2 &&
          adapter.graphics_queue[adapter.graphics_queue_head].compute_channel ==
              &a->virtual_channel);
    /* Nothing completes before the GPU has released the fence. */
    UINT notified = notifications;
    tick();
    CHECK(adapter.graphics_queue_count == 1 && notifications == notified);
    gpu_run(&a->virtual_channel);
    ran(8, 0xc0de0100u);
    tick();
    CHECK(!adapter.graphics_queue_count && notifications == notified + 1 &&
          notified_fence == 101);
    fences_are(101, 101);

    write_commands(PAGE_SIZE - 16, 8, 0xc0de0300u);
    CHECK(submit(context_a, VIRTUAL_VA + PAGE_SIZE - 16, 32, 102) ==
          STATUS_SUCCESS);
    gpu_run(&a->virtual_channel);
    ran(8, 0xc0de0300u);
    tick();
    fences_are(102, 102);

    /* The same address in the other process is the other process's page. */
    CHECK(submit(context_b, VIRTUAL_VA + 0x10, 32, 103) == STATUS_SUCCESS);
    CHECK(rung_token == b->virtual_channel.work_token);
    gpu_run(&b->virtual_channel);
    ran(8, 0xc0de0200u);
    tick();
    fences_are(103, 103);

    /* One packet runs at a time. A refusal behind queued work completes its
     * fence only when the work ahead of it has. */
    notified = notifications;
    UINT rung = doorbells;
    CHECK(submit(context_a, VIRTUAL_VA + 0x10, 32, 104) == STATUS_SUCCESS);
    CHECK(submit(context_b, VIRTUAL_VA + 0x10, 32, 105) == STATUS_SUCCESS);
    CHECK(submit(context_a, VIRTUAL_VA + 0x10000, 32, 106) ==
          STATUS_INVALID_PARAMETER);
    CHECK(adapter.gpuva_virtual_refusal == OSVGPU_VIRTUAL_REFUSE_UNMAPPED &&
          adapter.graphics_queue_count == 2 && doorbells == rung + 1);
    CHECK(query_current_fence() == 103);
    gpu_run(&a->virtual_channel);
    tick();
    fences_are(104, 104);
    CHECK(doorbells == rung + 2 && notifications == notified + 1);
    gpu_run(&b->virtual_channel);
    tick();
    fences_are(106, 106);
    CHECK(!adapter.graphics_queue_count && notifications == notified + 2 &&
          notified_fence == 105);
    CHECK(query_current_fence() == 106 && notifications == notified + 2);

#if OSVGPU_INTERNAL_D3D12
    /* DxgkDdiPresent supplies a private record for a one-source composed
     * flip. Submit its Flip-only record without an application DMA address. */
    static osvgpu_wddm_dma_private present_private;
    osvgpu_wddm_allocation surface = {
        .magic = OSVGPU_WDDM_ALLOCATION_MAGIC, .is_standard = TRUE,
        .desc.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM,
    };
    DXGK_ALLOCATIONLIST surface_list[DXGK_PRESENT_SOURCE_INDEX + 1] = {0};
    surface_list[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation = &surface;
    ULONG present_dma[4] = {0};
    DXGKARG_PRESENT present = {
        .NumSrcAllocations = 1, .pAllocationList = surface_list,
        .pDmaBuffer = present_dma, .DmaSize = sizeof(present_dma),
        .pDmaBufferPrivateData = &present_private, .DmaBufferPrivateDataSize = sizeof(present_private),
    };
    present.Flags.RedirectedFlip = 1;
    CHECK(osvgpu_wddm_present(context_a, &present) == STATUS_SUCCESS);
    DXGKARG_SUBMITCOMMANDVIRTUAL flip = virtual_args(context_a, 0, sizeof(present_dma), 107);
    flip.Flags.Flip = 1;
    flip.pDmaBufferPrivateData = &present_private;
    flip.DmaBufferPrivateDataSize = sizeof(present_private);
    CHECK(submit_args(&flip) == STATUS_SUCCESS);
    gpu_run(&a->virtual_channel);
    ran(0, 0);
    tick();
    fences_are(107, 107);
    puts("D3D12 redirected flip: exact ordered completion with no command fetch passed");
#endif

    /* A completion not yet reported is not dropped by a later refusal: the
     * next notification carries the refused fence, which covers it. */
    adapter.graphics_completed_fence_id = 108;
    notified = notifications;
    CHECK(submit(ordinary_a, VIRTUAL_VA, 32, 109) == STATUS_INVALID_PARAMETER);
    fences_are(109, OSVGPU_INTERNAL_D3D12 ? 107 : 106);
    CHECK(query_current_fence() == 109 && notifications == notified + 1 &&
          notified_fence == 109);
    fences_are(109, 109);

    /* Every other refusal. None rings a doorbell or stops the adapter. */
    const DXGKARG_SUBMITCOMMANDVIRTUAL good =
        virtual_args(context_a, VIRTUAL_VA + 0x10, 32, 0);
    DXGKARG_SUBMITCOMMANDVIRTUAL bad = good;
    bad.hContext = ordinary_a;
    refused(bad, OSVGPU_VIRTUAL_REFUSE_CONTEXT, 110);
    bad.hContext = context_s;
    refused(bad, OSVGPU_VIRTUAL_REFUSE_CONTEXT, 111);
    bad.hContext = NULL;
    refused(bad, OSVGPU_VIRTUAL_REFUSE_CONTEXT, 112);
    bad = good;
    bad.NodeOrdinal = 1;
    refused(bad, OSVGPU_VIRTUAL_REFUSE_CONTEXT, 113);
    bad = good;
    bad.Flags.Paging = 1;
    refused(bad, OSVGPU_VIRTUAL_REFUSE_FLAGS, 114);
    bad = good;
    bad.Flags.Present = 1;
    refused(bad, OSVGPU_VIRTUAL_REFUSE_FLAGS, 115);
    bad = good;
    bad.DmaBufferVirtualAddress += 2;
    refused(bad, OSVGPU_VIRTUAL_REFUSE_RANGE, 116);
    bad = good;
    bad.DmaBufferSize = 30;
    refused(bad, OSVGPU_VIRTUAL_REFUSE_RANGE, 117);
    bad = good;
    bad.DmaBufferVirtualAddress = OSVGPU_GPUVA_LIMIT - 16;
    refused(bad, OSVGPU_VIRTUAL_REFUSE_RANGE, 118);
    bad = good;
    bad.DmaBufferSize = (OSVGPU_GPFIFO_MAX_DWORDS + 1u) * 4u;
    refused(bad, OSVGPU_VIRTUAL_REFUSE_RANGE, 119);
    bad = good; /* it starts in a mapped page and runs past the last one */
    bad.DmaBufferVirtualAddress = VIRTUAL_VA + 2u * PAGE_SIZE - 16;
    refused(bad, OSVGPU_VIRTUAL_REFUSE_UNMAPPED, 120);
    adapter.graphics_accepting_submissions = FALSE;
    refused(good, OSVGPU_VIRTUAL_REFUSE_CLOSED, 121);
    adapter.graphics_accepting_submissions = TRUE;
    adapter.rpc_poisoned = TRUE;
    refused(good, OSVGPU_VIRTUAL_REFUSE_SPACE, 122);
    adapter.rpc_poisoned = FALSE;
    /* A channel with no room for two entries. */
    ULONG *a_get = (ULONG *)((PUCHAR)a->virtual_channel.userd_page +
        OSVGPU_USERD_GPGET_OFF);
    const ULONG kept_get = *a_get;
    *a_get = (gp_put_of(&a->virtual_channel) + 1u) % OSVGPU_CHANNEL_ENTRIES;
    const UINT faults = fault_notifications, engine_timeouts = timeouts;
    refused(good, OSVGPU_VIRTUAL_REFUSE_START, 123);
    *a_get = kept_get;
    CHECK(!adapter.graphics_submit_active);
    /* A full queue: the refused fence goes to the last queued packet. */
    adapter.graphics_queue_count = OSVGPU_WDDM_SUBMIT_QUEUE_SIZE;
    adapter.graphics_queue_head = 3;
    bad = good;
    bad.SubmissionFenceId = 124;
    CHECK(submit_args(&bad) == STATUS_INVALID_PARAMETER &&
          adapter.gpuva_virtual_refusal == OSVGPU_VIRTUAL_REFUSE_FULL &&
          adapter.graphics_queue[2].skipped_fence == 124);
    fences_are(123, 123);
    adapter.graphics_queue[2].skipped_fence = 0;
    adapter.graphics_queue_head = adapter.graphics_queue_count = 0;

#if !OSVGPU_TEST_EXPECT_NVUMD_SUBMIT
    /* NVIDIA's NVDA private data (card #597): Commands = 1 and the GPFIFO
     * list in the blob, one entry per CUDA connection. With the switch off a
     * parsed and mapped single-connection list is still refused, before the
     * channel sees it; several connections are refused and counted. */
    {
        UCHAR nvda[0x184 + 8];
        const ULONG two_waits[] = { 1, 1, 8 };
        const ULONG entries[] = {
            (ULONG)(VIRTUAL_VA + 0x10), (8u << 10) | 0x200u,
            (ULONG)(VIRTUAL_VA + 0x1000), 4u << 10,
        };
        const ULONG header[] = { 0x4e564441u, 0x00010004u, 0, 0x184 };
        memset(nvda, 0, sizeof(nvda));
        memcpy(nvda, header, sizeof(header));
        memcpy(nvda + 0x184, entries, 8);
        bad = virtual_args(context_a, 1, sizeof(nvda), 0);
        bad.pDmaBufferPrivateData = nvda;
        bad.DmaBufferPrivateDataSize = sizeof(nvda);
        bad.DmaBufferUmdPrivateDataSize = sizeof(nvda);
        const ULONG submits = adapter.gpuva_virtual_submits;
        const ULONG multi = adapter.gpuva_nvumd_multi_refusals;
        adapter.gpuva_nvumd_parsed_entries = 99;
        refused(bad, OSVGPU_VIRTUAL_REFUSE_NVUMD_DISABLED, 125);
        CHECK(adapter.gpuva_nvumd_parsed_entries == 1 &&
              adapter.gpuva_nvumd_multi_refusals == multi &&
              adapter.gpuva_virtual_submits == submits);
        /* The entry outside the mapping. */
        const ULONG outside = (ULONG)(VIRTUAL_VA + 0x10000);
        memcpy(nvda + 0x184, &outside, 4);
        refused(bad, OSVGPU_VIRTUAL_REFUSE_UNMAPPED, 126);
        CHECK(adapter.gpuva_nvumd_parsed_entries == 1);
        /* Two connections, both entries mapped. */
        UCHAR two[0x184 + 16];
        memcpy(two, nvda, 0x184);
        memcpy(two + 0x178, two_waits, sizeof(two_waits));
        memcpy(two + 0x184, entries, sizeof(entries));
        DXGKARG_SUBMITCOMMANDVIRTUAL multiple = bad;
        multiple.pDmaBufferPrivateData = two;
        multiple.DmaBufferPrivateDataSize = sizeof(two);
        multiple.DmaBufferUmdPrivateDataSize = sizeof(two);
        refused(multiple, OSVGPU_VIRTUAL_REFUSE_NVUMD_CONNECTIONS, 127);
        CHECK(adapter.gpuva_nvumd_parsed_entries == 2 &&
              adapter.gpuva_nvumd_multi_refusals == multi + 1u &&
              adapter.gpuva_virtual_submits == submits);
        /* A list offset past the end parses nothing. */
        memcpy(nvda + 0x184, entries, 8);
        const ULONG past = sizeof(nvda) + 8u;
        memcpy(nvda + 12, &past, 4);
        refused(bad, OSVGPU_VIRTUAL_REFUSE_RANGE, 128);
        CHECK(adapter.gpuva_nvumd_parsed_entries == 0);
        /* A UMD size over the buffer size is not read as NVDA; Commands = 1
         * is then a misaligned address. */
        memcpy(nvda + 12, header + 3, 4);
        bad.DmaBufferUmdPrivateDataSize = sizeof(nvda) + 1u;
        adapter.gpuva_nvumd_parsed_entries = 99;
        refused(bad, OSVGPU_VIRTUAL_REFUSE_RANGE, 129);
        CHECK(adapter.gpuva_nvumd_parsed_entries == 99);
        adapter.gpuva_nvumd_parsed_entries = 0;
    }
#else
    /* Card #601 Part A: the same NVDA path with OSVGPU_INTERNAL_NVUMD_SUBMIT=1.
     * A single-connection list is range- and mapping-checked, its entry goes
     * onto the process channel after the channel's compute bind (#600), then
     * our fence. Every refusal writes nothing. */
    {
        UCHAR nvda[0x184 + 8];
        const ULONG two_waits[] = { 1, 1, 8 };
        const ULONG entries[] = {
            (ULONG)(VIRTUAL_VA + 0x10),
            (8u << 10) | 0x200u | (ULONG)((VIRTUAL_VA >> 32) & 0xffu),
            (ULONG)(VIRTUAL_VA + 0x1000), 4u << 10,
        };
        const ULONG header[] = { 0x4e564441u, 0x00010004u, 0, 0x184 };
        memset(nvda, 0, sizeof(nvda));
        memcpy(nvda, header, sizeof(header));
        memcpy(nvda + 0x184, entries, 8);
        bad = virtual_args(context_a, 1, sizeof(nvda), 125);
        bad.pDmaBufferPrivateData = nvda;
        bad.DmaBufferPrivateDataSize = sizeof(nvda);
        bad.DmaBufferUmdPrivateDataSize = sizeof(nvda);
        const ULONG submits = adapter.gpuva_virtual_submits;
        const ULONG multi = adapter.gpuva_nvumd_multi_refusals;
        const ULONG *ring = (const ULONG *)a->virtual_channel.gpfifo_page;
        ULONG put = gp_put_of(&a->virtual_channel);
#if OSVGPU_INTERNAL_COMPUTE_BIND
        /* The bind segment is the channel's first entry, written when the
         * channel was made, so it is ahead of any packet. */
        const ULONGLONG bind_at = ring[0] | ((ULONGLONG)(ring[1] & 0xffu) << 32);
        CHECK(a->virtual_channel.compute_bind == OSVGPU_VIRTUAL_COMPUTE_BOUND &&
              put >= BIND_ENTRIES &&
              bind_at == a->virtual_channel.push_gpu_va +
                  OSVGPU_VIRTUAL_COMPUTE_PUSH_OFFSET &&
              (ring[1] >> OSVGPU_GPFIFO_LENGTH_SHIFT) == BIND_DWORDS);
        const UINT binds = compute_binds;
#endif
        printf("nvumd switch-on: single-connection packet\n");
        write_commands(0x10, 8, 0xc0de0600u);
        adapter.gpuva_nvumd_parsed_entries = 99;
        CHECK(submit_args(&bad) == STATUS_SUCCESS);
        CHECK(adapter.gpuva_nvumd_parsed_entries == 1 &&
              adapter.gpuva_nvumd_multi_refusals == multi &&
              adapter.gpuva_virtual_submits == submits + 1u &&
              gp_put_of(&a->virtual_channel) ==
                  (put + 2u) % OSVGPU_CHANNEL_ENTRIES);
        /* The library's entry as it gave it (LEVEL kept), then our fence. */
        const ULONG user = put, fence = (put + 1u) % OSVGPU_CHANNEL_ENTRIES;
        const ULONGLONG fence_va = a->virtual_channel.push_gpu_va +
            OSVGPU_WDDM_VIRTUAL_FENCE_PUSH_OFFSET;
        CHECK(ring[user * 2] == entries[0] && ring[user * 2 + 1] == entries[1]);
        CHECK(ring[fence * 2] == (ULONG)fence_va &&
              ring[fence * 2 + 1] ==
                  ((OSVGPU_HOST_SEMA_DWORDS << OSVGPU_GPFIFO_LENGTH_SHIFT) |
                   (ULONG)((fence_va >> 32) & 0xffu)));
#if OSVGPU_INTERNAL_COMPUTE_BIND
        CHECK(compute_binds == binds);
#endif
        gpu_run(&a->virtual_channel);
        ran(8, 0xc0de0600u);
        tick();
        fences_are(125, 125);

        /* An entry that runs past the process's mapping. */
        put = gp_put_of(&a->virtual_channel);
        const ULONG past_end = (ULONG)(VIRTUAL_VA + 2u * PAGE_SIZE - 16);
        memcpy(nvda + 0x184, &past_end, 4);
        refused(bad, OSVGPU_VIRTUAL_REFUSE_UNMAPPED, 126);
        CHECK(adapter.gpuva_nvumd_parsed_entries == 1 &&
              gp_put_of(&a->virtual_channel) == put);
        memcpy(nvda + 0x184, entries, 8);
        /* Two connections, both entries mapped. */
        UCHAR two[0x184 + 16];
        memcpy(two, nvda, 0x184);
        memcpy(two + 0x178, two_waits, sizeof(two_waits));
        memcpy(two + 0x184, entries, sizeof(entries));
        DXGKARG_SUBMITCOMMANDVIRTUAL multiple = bad;
        multiple.pDmaBufferPrivateData = two;
        multiple.DmaBufferPrivateDataSize = sizeof(two);
        multiple.DmaBufferUmdPrivateDataSize = sizeof(two);
        refused(multiple, OSVGPU_VIRTUAL_REFUSE_NVUMD_CONNECTIONS, 127);
        CHECK(adapter.gpuva_nvumd_parsed_entries == 2 &&
              adapter.gpuva_nvumd_multi_refusals == multi + 1u &&
              gp_put_of(&a->virtual_channel) == put);
        /* A zero-length entry. */
        const ULONG empty = 0x200u;
        memcpy(nvda + 0x188, &empty, 4);
        refused(bad, OSVGPU_VIRTUAL_REFUSE_RANGE, 128);
        CHECK(adapter.gpuva_nvumd_parsed_entries == 0 &&
              gp_put_of(&a->virtual_channel) == put);
        memcpy(nvda + 0x188, entries + 1, 4);
#if OSVGPU_INTERNAL_COMPUTE_BIND
        /* Before the compute object is bound the channel takes no packet. */
        const ULONG kept_bind = a->virtual_channel.compute_bind;
        a->virtual_channel.compute_bind = 0;
        refused(bad, OSVGPU_VIRTUAL_REFUSE_CHANNEL, 129);
        a->virtual_channel.compute_bind = kept_bind;
#else
        /* A length over OSVGPU_GPFIFO_MAX_DWORDS. */
        const ULONG huge = (0x100000u << 10) | 0x200u;
        memcpy(nvda + 0x188, &huge, 4);
        refused(bad, OSVGPU_VIRTUAL_REFUSE_RANGE, 129);
        memcpy(nvda + 0x188, entries + 1, 4);
#endif
        CHECK(gp_put_of(&a->virtual_channel) == put &&
              adapter.gpuva_virtual_submits == submits + 1u);
        adapter.gpuva_nvumd_parsed_entries = 0;
        write_commands(0x10, 8, 0xc0de0100u); /* the words later cases run */
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
        binding_caller = (PEPROCESS)(ULONG_PTR)2;
        device_a->guard_caller = binding_caller;
        device_b->guard_caller = (PEPROCESS)(ULONG_PTR)3;
        ULONG signature = OSVGPU_NVUMD_SIGNATURE;
        DXGK_ALLOCATIONINFO info = {0};
        info.pPrivateDriverData = &signature;
        info.PrivateDriverDataSize = sizeof(signature);
        DXGKARG_CREATEALLOCATION create = {0};
        create.NumAllocations = 1;
        create.pAllocationInfo = &info;
        create.Flags.Resource = 1;
#ifdef OSVGPU_TEST_ALLOC_SCOPE
        UCHAR descriptor[OSVGPU_NVUMD_ALLOC_DESC_BYTES] = {0};
        const ULONG allocation_header[] = {OSVGPU_NVUMD_SIGNATURE, OSVGPU_NVUMD_ALLOC_VERSION,
            sizeof(descriptor), OSVGPU_NVUMD_REQUEST_TAG, OSVGPU_NVUMD_ALLOC_KIND_DEVICE};
        memcpy(descriptor, allocation_header, sizeof(allocation_header));
        info.pPrivateDriverData = descriptor;
        info.PrivateDriverDataSize = sizeof(descriptor);
        ULONGLONG bytes = 2ull << 30;
        memcpy(descriptor + OSVGPU_NVUMD_ALLOC_SIZE_OFFSET, &bytes, sizeof(bytes));
        CHECK(osvgpu_wddm_create_allocation(&adapter, &create) == STATUS_INVALID_PARAMETER);
        CHECK(!device_a->allocation_refused);
        bytes = 64ull << 20;
        memcpy(descriptor + OSVGPU_NVUMD_ALLOC_SIZE_OFFSET, &bytes, sizeof(bytes));
        static ULONG indices[4];
        adapter.send_page = indices;
        host_add(HOST_VAS, OSVGPU_VAS_H_OBJECT, 0);
        CHECK(osvgpu_wddm_create_allocation(&adapter, &create) == STATUS_SUCCESS &&
              info.Size == bytes && info.hAllocation);
        CHECK(submit_args(&bad) == STATUS_SUCCESS);
        gpu_run(&a->virtual_channel);
        ran(8, 0xc0de0100u);
        tick();
        put = gp_put_of(&a->virtual_channel);
        create.hResource = NULL;
        host_refuse_function = OSVGPU_FN_ALLOC_VIRTMEM;
        CHECK(!NT_SUCCESS(osvgpu_wddm_create_allocation(&adapter, &create)));
        puts("alloc scope: 2 GiB refused, 64 MiB created, NVDA submit executed");
#else
        CHECK(osvgpu_wddm_create_allocation(&adapter, &create) == STATUS_INVALID_PARAMETER);
#endif
#if OSVGPU_INTERNAL_ALLOC_FAIL_SCOPED && !defined(OSVGPU_TEST_ALLOC_SCOPE)
        CHECK(!device_a->allocation_refused && !device_b->allocation_refused);
#else
        CHECK(device_a->allocation_refused && !device_b->allocation_refused);
        const ULONG calls_before_guard = host_calls;
        CHECK(submit_args(&bad) == STATUS_INVALID_PARAMETER &&
              adapter.gpuva_virtual_refusal == OSVGPU_VIRTUAL_REFUSE_GUARD &&
              context_a->device->nvumd_guard_refusals == 1 &&
              gp_put_of(&a->virtual_channel) == put &&
              host_calls == calls_before_guard);
        printf("NVUMD refused allocation: matching device blocked, host calls and GP_PUT unchanged\n");
#ifdef OSVGPU_TEST_ALLOC_SCOPE
        puts("alloc scope PASS: partial publication still blocks the caller");
        ExitProcess(0);
#endif
#endif
#endif
        printf("nvumd switch-on cases passed\n");
    }
#endif

    /* No commands: the fence alone, also for NullRendering. */
    ULONG put = gp_put_of(&a->virtual_channel);
    CHECK(submit(context_a, 0, 0, 130) == STATUS_SUCCESS);
    CHECK(gp_put_of(&a->virtual_channel) == (put + 1) %
          OSVGPU_CHANNEL_ENTRIES);
    gpu_run(&a->virtual_channel);
    ran(0, 0);
    tick();
    fences_are(130, 130);
    bad = good;
    bad.Flags.NullRendering = 1;
    bad.SubmissionFenceId = 131;
    CHECK(submit_args(&bad) == STATUS_SUCCESS);
    gpu_run(&a->virtual_channel);
    ran(0, 0);
    tick();
    fences_are(131, 131);

    /* The two entries wrap around the end of the ring. */
    *a_get = *(ULONG *)((PUCHAR)a->virtual_channel.userd_page +
        OSVGPU_USERD_GPPUT_OFF) = OSVGPU_CHANNEL_ENTRIES - 1u;
    CHECK(submit(context_a, VIRTUAL_VA + 0x10, 32, 132) == STATUS_SUCCESS &&
          gp_put_of(&a->virtual_channel) == 1);
    gpu_run(&a->virtual_channel);
    ran(8, 0xc0de0100u);
    tick();
    fences_are(132, 132);

    /* An ordinary packet takes its turn in the same queue, on the graphics
     * channel, and a refused fence waits behind it. A slot's old refused
     * fence is not carried over. */
    for (ULONG i = 0; i < OSVGPU_WDDM_SUBMIT_QUEUE_SIZE; ++i)
        adapter.graphics_queue[i].skipped_fence = 999;
    adapter.graphics_queue_head = 0;
    CHECK(submit(context_a, VIRTUAL_VA + 0x10, 32, 140) == STATUS_SUCCESS);
    static osvgpu_wddm_dma_private dma;
    memset(&dma, 0, sizeof(dma));
    dma.magic = OSVGPU_WDDM_DMA_PRIVATE_MAGIC;
    dma.size = sizeof(dma);
    dma.dma_bytes = 2 * sizeof(ULONG);
    dma.dma_buffer = dma.buffer_copy_dma;
    DXGKARG_SUBMITCOMMAND legacy = {
        .hContext = &context, .DmaBufferSize = 8,
        .DmaBufferSubmissionEndOffset = 8, .pDmaBufferPrivateData = &dma,
        .DmaBufferPrivateDataSize = sizeof(dma),
        .DmaBufferPrivateDataSubmissionEndOffset = sizeof(dma),
        .SubmissionFenceId = 141,
    };
    CHECK(osvgpu_wddm_submit_command(&adapter, &legacy) == STATUS_SUCCESS);
    CHECK(submit(context_a, VIRTUAL_VA + 0x10, 32, 142) == STATUS_SUCCESS);
    gpu_run(&a->virtual_channel);
    ran(8, 0xc0de0100u);
    rung = doorbells;
    tick();
    fences_are(140, 140);
    CHECK(doorbells == rung + 1 && rung_token == 1);
    sema = (ULONG *)((PUCHAR)push + OSVGPU_GRAPHICS_SEMA_CPU_OFF + 0x20);
    *sema = OSVGPU_HOST_SEMA_C;
    *gpget = *gpput;
    tick();
    fences_are(141, 141);
    CHECK(rung_token == a->virtual_channel.work_token);
    gpu_run(&a->virtual_channel);
    ran(8, 0xc0de0100u);
    tick();
    fences_are(142, 142);
    CHECK(!adapter.graphics_queue_count && fault_notifications == faults &&
          timeouts == engine_timeouts);

    /* An engine reset takes the hung packet's channel. Its process is refused
     * until a new context has the channel made again. */
    CHECK(submit(context_a, VIRTUAL_VA + 0x10, 32, 150) == STATUS_SUCCESS);
    const ULONG old_channel = a->virtual_channel.channel_handle;
    DXGKARG_RESETENGINE reset = {0};
    CHECK(osvgpu_wddm_reset_engine(&adapter, &reset) == STATUS_SUCCESS);
    CHECK(reset.LastAbortedFenceId == 150 &&
          host_find(old_channel) == HOST_OBJECTS &&
          a->virtual_channel.stage == 5 &&
          b->virtual_channel.stage == OSVGPU_WDDM_VIRTUAL_CHANNEL_STAGE &&
          !adapter.graphics_queue_count);
    CHECK(host_maps_in(a->virtual_channel.vas_handle) == 3);
    CHECK(submit(context_a, VIRTUAL_VA + 0x10, 32, 151) ==
              STATUS_INVALID_PARAMETER &&
          adapter.gpuva_virtual_refusal == (OSVGPU_TEST_EXPECT_VIRTUAL_FAULTS ?
              OSVGPU_VIRTUAL_REFUSE_LOST : OSVGPU_VIRTUAL_REFUSE_CHANNEL));
    CHECK(submit(context_b, VIRTUAL_VA + 0x10, 32, 152) == STATUS_SUCCESS);
    gpu_run(&b->virtual_channel);
    ran(8, 0xc0de0200u);
    tick();
    fences_are(152, 152);
    CHECK(open_context(device_a, TRUE, &other) == STATUS_SUCCESS &&
          a->virtual_channel.stage == OSVGPU_WDDM_VIRTUAL_CHANNEL_STAGE);
#if OSVGPU_TEST_EXPECT_VIRTUAL_FAULTS
    /* Card #604: the context whose channel the reset took stays lost; the
     * new one runs on the channel made again. */
    CHECK(submit(context_a, VIRTUAL_VA + 0x10, 32, 153) ==
              STATUS_INVALID_PARAMETER &&
          adapter.gpuva_virtual_refusal == OSVGPU_VIRTUAL_REFUSE_LOST);
    osvgpu_wddm_context *const lost = context_a;
    context_a = other; /* A's cases below go on with the new context */
    other = lost;
    CHECK(submit(context_a, VIRTUAL_VA + 0x10, 32, 153) == STATUS_SUCCESS);
#else
    CHECK(submit(context_a, VIRTUAL_VA + 0x10, 32, 153) == STATUS_SUCCESS);
#endif
    gpu_run(&a->virtual_channel);
    ran(8, 0xc0de0100u);
    tick();
    fences_are(153, 153);

    /* B's space fails: what it held is dropped, nothing more is accepted from
     * it, and it gets no new context. A goes on. */
    vidmm_maps(b, VIRTUAL_VA + 0x10000, 4, 1, TRUE);
    CHECK(b->gpuva.failure == STATUS_NOT_SUPPORTED);
    bad = good;
    bad.hContext = context_b;
    refused(bad, OSVGPU_VIRTUAL_REFUSE_SPACE, 160);
    bad.DmaBufferSize = 0;
    refused(bad, OSVGPU_VIRTUAL_REFUSE_SPACE, 161);
    CHECK(open_context(device_b, TRUE, &context_s) == STATUS_NO_MEMORY);
    CHECK(traced_value(L"GpuVaVirtualContextStatusTrace") ==
          (ULONG)STATUS_NOT_SUPPORTED);
    CHECK(submit(context_a, VIRTUAL_VA + 0x10, 32, 162) == STATUS_SUCCESS);
    gpu_run(&a->virtual_channel);
    tick();
    fences_are(162, 162);

    /* A refused address space fails CreateContext, and is asked for once. */
    osvgpu_wddm_process *c = new_process(0x800, FALSE);
    osvgpu_wddm_device *device_c = new_device(c);
    host_refuse_function = OSVGPU_FN_ALLOC_OBJECT;
    osvgpu_wddm_context *none;
    CHECK(open_context(device_c, TRUE, &none) == STATUS_NO_MEMORY);
    const ULONG asked = host_calls;
    CHECK(open_context(device_c, TRUE, &none) == STATUS_NO_MEMORY &&
          host_calls == asked);

    /* The counts reach the registry when a virtual context goes. */
    CHECK(osvgpu_wddm_destroy_context(other) == STATUS_SUCCESS);
    CHECK(traced_value(L"GpuVaVirtualSubmitTrace") ==
              adapter.gpuva_virtual_submits &&
          traced_value(L"GpuVaVirtualRefusedTrace") ==
              adapter.gpuva_virtual_refusals &&
          traced_value(L"GpuVaVirtualRefusalTrace") ==
              OSVGPU_VIRTUAL_REFUSE_SPACE &&
          traced_value(L"GpuVaNvumdParsedEntriesTrace") ==
              adapter.gpuva_nvumd_parsed_entries &&
          traced_value(L"GpuVaNvumdMultiConnectionTrace") ==
              adapter.gpuva_nvumd_multi_refusals &&
          adapter.gpuva_virtual_submits ==
              (OSVGPU_TEST_EXPECT_NVUMD_SUBMIT ? 15u : 14u) +
              (OSVGPU_INTERNAL_D3D12 ? 1u : 0u) &&
          adapter.gpuva_virtual_refusals ==
              (OSVGPU_TEST_EXPECT_NVUMD_SUBMIT ? 24u : 25u) +
              (OSVGPU_TEST_EXPECT_VIRTUAL_FAULTS ? 1u : 0u) +
              (OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD && !OSVGPU_INTERNAL_ALLOC_FAIL_SCOPED ? 1u : 0u));

    /* A channel with queued work is not torn down. */
    CHECK(submit(context_a, VIRTUAL_VA + 0x10, 32, 170) == STATUS_SUCCESS);
    const ULONG before_busy = host_calls;
    ExAcquireFastMutex(&adapter.escape_mutex);
    CHECK(osvgpu_wddm_destroy_virtual_channel(a) == STATUS_DEVICE_BUSY);
    ExReleaseFastMutex(&adapter.escape_mutex);
    CHECK(host_calls == before_busy);
    gpu_run(&a->virtual_channel);
    tick();
    fences_are(170, 170);

    /* The last reference takes the channel first, then what VidMm had mapped,
     * then the channel's own pages and its address space. */
    const ULONG teardown_start = host_calls;
    const ULONG a_vas = a->virtual_channel.vas_handle;
    const ULONG a_channel = a->virtual_channel.channel_handle;
    const ULONG a_range = a->gpuva_virtual;
    CHECK(host_objects[host_expect(a_range, HOST_RANGE)].vas == a_vas);
#if OSVGPU_INTERNAL_NVUMD_SUBMIT
    const ULONG old_maps = mapping_exports, old_fences = fence_exports;
    expected_export_adapter = &adapter;
    const ULONG old_watched = watched_exports, old_bindings = binding_exports;
#endif
    CHECK(osvgpu_wddm_destroy_context(context_a) == STATUS_SUCCESS);
#if OSVGPU_INTERNAL_NVUMD_SUBMIT
    CHECK(mapping_exports == old_maps + 1 && fence_exports == old_fences + 1);
    expected_export_adapter = NULL;
    CHECK(watched_exports == old_watched + 1 && binding_exports == old_bindings + 1);
    CHECK(host_calls == teardown_start + (OSVGPU_INTERNAL_CTX_RECREATE ? 1u : 0u));
#endif
    CHECK(osvgpu_wddm_destroy_context(ordinary_a) == STATUS_SUCCESS);
    osvgpu_wddm_release_process(device_a->process); /* DestroyDevice */
    const ULONG start = teardown_start;
    CHECK(host_maps_in(a_vas) == 3);
    CHECK(osvgpu_wddm_destroy_process(&adapter, a) == STATUS_SUCCESS);
    CHECK(host_log[start].function == OSVGPU_FN_FREE &&
          host_log[start].handle == a_channel);
    CHECK(host_log[start + 1].function == OSVGPU_FN_UNMAP_MEMORY_DMA &&
          host_log[start + 1].handle >= 0xc1d30000u &&
          host_log[start + 1].handle < 0xc1d40000u);
    CHECK(host_log[host_calls - 1].function == OSVGPU_FN_FREE &&
          host_log[host_calls - 1].handle == a_vas);
    /* The virtual memory object goes after the last map made through it. */
    ULONG range_freed = 0, last_unmap = 0;
    for (ULONG i = start; i < host_calls; ++i) {
        if (host_log[i].function == OSVGPU_FN_UNMAP_MEMORY_DMA &&
            host_log[i].handle >= 0xc1d30000u && host_log[i].handle < 0xc1d40000u)
            last_unmap = i;
        if (host_log[i].function == OSVGPU_FN_FREE && host_log[i].handle == a_range)
            range_freed = i;
    }
    CHECK(last_unmap && range_freed > last_unmap && range_freed < host_calls - 1);
    CHECK(host_find(a_vas) == HOST_OBJECTS && !host_maps_in(a_vas) &&
          traced_value(L"GpuVaDestroyStatusTrace") == 0);

    CHECK(traced_value(L"GpuVaRefusedFunctionTrace") == OSVGPU_FN_ALLOC_OBJECT);

    /* A host that refuses to free a channel keeps its pages: the process
     * record stays, and the teardown says which call failed. */
    adapter.gpuva_refused_function = 0;
    osvgpu_wddm_process *e = new_process(0xa00, FALSE);
    osvgpu_wddm_device *device_e = new_device(e);
    osvgpu_wddm_context *context_e;
    CHECK(open_context(device_e, TRUE, &context_e) == STATUS_SUCCESS);
#if OSVGPU_INTERNAL_CTX_RECREATE
    /* Keep the channel alive for the process-teardown refusal below. */
    host_refuse_function = OSVGPU_FN_FREE;
#endif
    CHECK(osvgpu_wddm_destroy_context(context_e) == STATUS_SUCCESS);
    osvgpu_wddm_release_process(device_e->process);
    const UINT freed = frees;
    host_refuse_function = OSVGPU_FN_FREE;
    CHECK(osvgpu_wddm_destroy_process(&adapter, e) == STATUS_SUCCESS);
    CHECK(frees == freed && !e->gpuva_listed &&
          e->virtual_channel.stage == OSVGPU_WDDM_VIRTUAL_CHANNEL_STAGE &&
          traced_value(L"GpuVaDestroyStatusTrace") ==
              (ULONG)STATUS_UNSUCCESSFUL &&
          traced_value(L"GpuVaRefusedFunctionTrace") == OSVGPU_FN_FREE);
    /* The record is released once the host agrees, for the checks below. */
    e->references = 1;
    osvgpu_wddm_release_process(e);
    CHECK(frees == freed + 1 &&
          traced_value(L"GpuVaDestroyStatusTrace") == 0);

    /* A process with a space and no context. */
    osvgpu_wddm_process *d = new_process(0x900, FALSE);
    vidmm_maps(d, VIRTUAL_VA, 5, 1, FALSE);
    const ULONG d_vas = d->virtual_channel.vas_handle;
    CHECK(host_maps_in(d_vas) == 1);
    CHECK(osvgpu_wddm_destroy_process(&adapter, d) == STATUS_SUCCESS &&
          host_find(d_vas) == HOST_OBJECTS);

    /* DestroyProcess ahead of the last device: no later update is taken, and
     * the space goes with the device. */
    CHECK(osvgpu_wddm_destroy_context(context_b) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_destroy_process(&adapter, b) == STATUS_SUCCESS &&
          !b->gpuva_listed && b->virtual_channel.object_stage);
    const ULONG quiet = host_calls;
    vidmm_maps(b, VIRTUAL_VA + 0x20000, 6, 1, FALSE);
    CHECK(host_calls == quiet);
    osvgpu_wddm_release_process(device_b->process);
    CHECK(osvgpu_wddm_destroy_process(&adapter, c) == STATUS_SUCCESS);
    osvgpu_wddm_release_process(device_c->process);

    /* Nothing is left at the host, and no page or handle is held. */
    for (ULONG kind = HOST_VAS; kind <= HOST_CLASS; ++kind)
        CHECK(!host_count(kind));
    for (ULONG i = 0; i < HOST_PAGES; ++i)
        CHECK(!host_page_used[i]);
    CHECK(!adapter.gpuva_handles && !mutex_depth && !locks);
    puts("WDDM virtual submission: VidMm addresses reach each process's own "
         "channel and pages, one queue, refusals that complete their fence, "
         "reset, and teardown order passed");

    virtual_queued_recheck(FALSE);
    virtual_queued_recheck(TRUE);
    for (UINT i = 0; i < 4; ++i)
        virtual_refused_unmap_teardown((i & 1u) != 0, (i & 2u) != 0);
    puts("WDDM virtual submission: a queued packet does not start once its "
         "space has failed or a reply is lost; it is reported faulted");
    puts("WDDM virtual submission: the wait before a free on a held head: none "
         "for the held packet alone; with a packet behind it, 2 s and a give-up, "
         "and a give-up at once on the terminal queue");
    puts("WDDM virtual submission: after a refused unmap the mapping, its "
         "virtual memory object and its space stay at the host; the process "
         "record stays only with a virtual channel");

#if OSVGPU_INTERNAL_NVUMD_SUBMIT
    virtual_watched_mapping_boundaries();
#endif
    virtual_running_counts();
#if OSVGPU_INTERNAL_GPUVA_OVERLAP_PROBE
    virtual_overlap_probe();
#endif
    virtual_copy();
#if OSVGPU_INTERNAL_COMPUTE_BIND
    virtual_copy_engine();
#endif
    virtual_faults();
    virtual_provisional_escapes();
#if OSVGPU_TEST_EXPECT_NVUMD_CONNECTIONS
    virtual_connections();
#endif
    virtual_host = FALSE;
    puts("WDDM virtual submission: a running virtual packet still counts for "
         "the free wait passed");
}
