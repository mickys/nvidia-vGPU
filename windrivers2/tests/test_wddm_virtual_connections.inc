/* SPDX-License-Identifier: MIT */
/* Card #603 Part A: a CUDA context with more than one connection, on the
 * virtual submission replay (test_wddm_virtual_cases.inc) built with
 * OSVGPU_INTERNAL_NVUMD_CONNECTIONS: make test-wddm-virtual-connections.
 *
 * The context's 0xDC1 blob lists its other connections; each gets a channel
 * in the TSG of the process's channel. An NVDA packet's entry k goes to
 * channel k, entry 0 and the fence to the process's channel. The stand-in GPU
 * runs each channel's ring through its own address space. The blobs are built
 * here from the values measured on 539.72 (cards #597, #598); no NVIDIA
 * binary or dump is used, and nothing here shows what the real host does.
 *
 * The revert control (make test-wddm-virtual-connections-revert) builds the
 * kernel with the switch off and these cases on; it must fail at the first
 * case that needs another channel. */

#ifndef OSVGPU_TEST_EXPECT_NVUMD_CONNECTIONS
#define OSVGPU_TEST_EXPECT_NVUMD_CONNECTIONS OSVGPU_INTERNAL_NVUMD_CONNECTIONS
#endif

#if OSVGPU_TEST_EXPECT_NVUMD_CONNECTIONS
#include "osvgpu/nvumd_context.h"

/* The NVDA list offset: after the wait table for 7 other connections. */
#define CONNECTIONS_LIST 0x1b4u
#define CONNECTIONS_VALUE 0xc0de3000u

static UCHAR connections_context_blob[OSVGPU_NVUMD_CONTEXT_BYTES];
static UCHAR connections_packet[CONNECTIONS_LIST + 8u * 8u];

static void connections_blob(ULONG others)
{
    const ULONG header[] = {
        OSVGPU_NVUMD_MAGIC, OSVGPU_NVUMD_CONTEXT_VERSION,
        OSVGPU_NVUMD_CONTEXT_BYTES, OSVGPU_NVUMD_REQUEST_TAG,
        OSVGPU_NVUMD_CONTEXT_TYPE_CUDA,
    };
    const ULONG entry[] = {
        OSVGPU_NVUMD_CONTEXT_ENTRY_LOW, OSVGPU_NVUMD_CONTEXT_ENTRY_HIGH,
    };
    memset(connections_context_blob, 0, sizeof(connections_context_blob));
    memcpy(connections_context_blob, header, sizeof(header));
    for (ULONG k = 0; k < others; ++k)
        memcpy(connections_context_blob + OSVGPU_NVUMD_CONTEXT_OFF_LIST + 8u * k,
            entry, sizeof(entry));
}

static NTSTATUS open_connections_context(osvgpu_wddm_device *d,
    osvgpu_wddm_context **result)
{
    DXGKARG_CREATECONTEXT args;
    memset(&args, 0, sizeof(args));
    args.Flags.VirtualAddressing = TRUE;
    args.pPrivateDriverData = connections_context_blob;
    args.PrivateDriverDataSize = sizeof(connections_context_blob);
    const NTSTATUS status = osvgpu_wddm_create_context(d, &args);
    *result = NT_SUCCESS(status) ? args.hContext : NULL;
    CHECK(!mutex_depth && !locks);
    return status;
}

/* An NVDA packet of `n` connections: entry k runs 4 words at
 * VIRTUAL_VA + 0x100 * k. */
static DXGKARG_SUBMITCOMMANDVIRTUAL connections_args(osvgpu_wddm_context *c,
    ULONG n, UINT fence)
{
    const ULONG header[] = { 0x4e564441u, 0x00010004u, 0, CONNECTIONS_LIST };
    const ULONG waits = n - 1u;
    memset(connections_packet, 0, sizeof(connections_packet));
    memcpy(connections_packet, header, sizeof(header));
    memcpy(connections_packet + 0x178, &waits, sizeof(waits));
    for (ULONG k = 1; k < n; ++k) {
        const ULONG pair[] = { 1, 8u * k };
        memcpy(connections_packet + 0x17c + 8u * (k - 1u), pair, sizeof(pair));
    }
    for (ULONG k = 0; k < n; ++k) {
        const ULONG entry[] = { (ULONG)(VIRTUAL_VA + 0x100u * k), 4u << 10 };
        memcpy(connections_packet + CONNECTIONS_LIST + 8u * k, entry,
            sizeof(entry));
    }
    DXGKARG_SUBMITCOMMANDVIRTUAL args = virtual_args(c, 1, 0, fence);
    const UINT size = CONNECTIONS_LIST + 8u * n;
    args.DmaBufferSize = size;
    args.pDmaBufferPrivateData = connections_packet;
    args.DmaBufferPrivateDataSize = size;
    args.DmaBufferUmdPrivateDataSize = size;
    return args;
}

/* The kernel's own records, which only the switched-on kernel has. */
static osvgpu_wddm_compute_channel *other_channel(osvgpu_wddm_context *c,
    ULONG k)
{
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
    CHECK(c->connections != NULL && k < c->connections->count);
    return &c->connections->extra[k];
#else
    (void)c;
    (void)k;
    CHECK(!"the kernel has no other channels");
    return NULL;
#endif
}

static ULONG routed_count(void)
{
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
    return adapter.gpuva_nvumd_routed;
#else
    return 0;
#endif
}

static ULONG pages_used(void)
{
    ULONG used = 0;
    for (ULONG i = 0; i < HOST_PAGES; ++i)
        used += host_page_used[i] ? 1u : 0u;
    return used;
}

static ULONG objects_live(void)
{
    ULONG live = 0;
    for (ULONG i = 0; i < HOST_OBJECTS; ++i)
        live += host_objects[i].kind != HOST_NONE ? 1u : 0u;
    return live;
}

/* Submits `n` connections on `c` and runs them: entry k on the context's
 * channel k (doorbells for the others first), entry 0 and the fence on the
 * process's channel. */
static void connections_route(osvgpu_wddm_process *p, osvgpu_wddm_context *c,
    ULONG n, UINT fence)
{
    osvgpu_wddm_compute_channel *zero = &p->virtual_channel;
    ULONG put[OSVGPU_NVUMD_CONTEXT_MAX_OTHERS];
    const ULONG put0 = gp_put_of(zero);
    const UINT rung = doorbells;
    const ULONG routed = routed_count();
    for (ULONG k = 0; k + 1u < n; ++k)
        put[k] = gp_put_of(other_channel(c, k));
    const DXGKARG_SUBMITCOMMANDVIRTUAL args = connections_args(c, n, fence);
    CHECK(submit_args(&args) == STATUS_SUCCESS);
    CHECK(adapter.gpuva_nvumd_parsed_entries == n &&
          routed_count() == routed + (n > 1u ? 1u : 0u) &&
          doorbells == rung + n &&
          rung_log[(rung + n - 1u) % RTL_NUMBER_OF(rung_log)] ==
              zero->work_token &&
          gp_put_of(zero) == (put0 + 2u) % OSVGPU_CHANNEL_ENTRIES);
    const ULONG *ring = (const ULONG *)zero->gpfifo_page;
    CHECK(ring[put0 * 2] == (ULONG)VIRTUAL_VA &&
          ring[put0 * 2 + 1] == (4u << 10));
    gpu_run(zero);
    ran(4, CONNECTIONS_VALUE);
    for (ULONG k = 0; k + 1u < n; ++k) {
        osvgpu_wddm_compute_channel *other = other_channel(c, k);
        const ULONG *other_ring = (const ULONG *)other->gpfifo_page;
        CHECK(other->work_token != zero->work_token &&
              rung_log[(rung + k) % RTL_NUMBER_OF(rung_log)] ==
                  other->work_token &&
              gp_put_of(other) == (put[k] + 2u) % OSVGPU_CHANNEL_ENTRIES &&
              other_ring[put[k] * 2] ==
                  (ULONG)(VIRTUAL_VA + 0x100u * (k + 1u)) &&
              other_ring[put[k] * 2 + 1] == (4u << 10));
        /* Channel zero and every earlier channel have already finished. */
        tick();
        CHECK(adapter.graphics_completed_fence_id != fence &&
              !adapter.graphics_publication.matched);
        gpu_run(other);
        ran(4, CONNECTIONS_VALUE + 0x10u * (k + 1u));
        if (k + 2u == n) {
            /* The last channel needs both an idle release and its final GET. */
            ULONG *release = (ULONG *)((PUCHAR)other->push_page + OSVGPU_WDDM_VIRTUAL_FENCE_VALUE_OFFSET);
            ULONG *get = (ULONG *)((PUCHAR)other->userd_page + OSVGPU_USERD_GPGET_OFF);
            const ULONG done = *get;
            CHECK(*release == OSVGPU_HOST_SEMA_C);
            *release = 0;
            tick();
            CHECK(adapter.graphics_completed_fence_id != fence && !adapter.graphics_publication.matched);
            *release = OSVGPU_HOST_SEMA_C;
            *get = put[k];
            tick();
            CHECK(adapter.graphics_completed_fence_id != fence && !adapter.graphics_publication.matched);
            *get = done;
        }
    }
    tick();
    fences_are(fence, fence);
}

static void virtual_connections(void)
{
    virtual_adapter();
    virtual_device_count = 0;
    executed.count = 0;
    const UINT binds = compute_binds;
    osvgpu_wddm_process *p = new_process(0xc00, FALSE);
    osvgpu_wddm_device *device = new_device(p);
    vidmm_maps(p, VIRTUAL_VA, 0, 2, FALSE);
    for (ULONG k = 0; k < 8; ++k)
        write_commands(0x100u * k, 4, CONNECTIONS_VALUE + 0x10u * k);

    /* One connection: an empty list, the process's channel alone. */
    osvgpu_wddm_context *one, *two, *eight, *spare;
    connections_blob(0);
    CHECK(open_connections_context(device, &one) == STATUS_SUCCESS);
    CHECK(host_count(HOST_CHANNEL) == 1 && compute_binds == binds + 1u);
    connections_route(p, one, 1, 10);

    printf("nvumd connections: two-connection context\n");
    connections_blob(1);
    CHECK(open_connections_context(device, &two) == STATUS_SUCCESS);
    CHECK(host_count(HOST_CHANNEL) == 2 && compute_binds == binds + 2u &&
          traced_value(L"GpuVaNvumdConnectionsTrace") == (1ull << 32));
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS && OSVGPU_INTERNAL_NVUMD_SUBMIT
    CHECK(adapter.channel_bindings.count == 2);
    CHECK(adapter.channel_bindings.records[1].channel == other_channel(two, 0)->channel_handle &&
          adapter.channel_bindings.records[1].vas == p->virtual_channel.vas_handle);
#endif
    connections_route(p, two, 2, 11);

    /* The default eight: seven more channels, all in the process's TSG. */
    connections_blob(7);
    CHECK(open_connections_context(device, &eight) == STATUS_SUCCESS);
    CHECK(host_count(HOST_CHANNEL) == 9 && compute_binds == binds + 9u &&
          host_count(HOST_TSG) == 1 &&
          traced_value(L"GpuVaNvumdConnectionsTrace") == (7ull << 32));
    for (ULONG k = 0; k < 7; ++k) {
        const osvgpu_wddm_compute_channel *other = other_channel(eight, k);
        CHECK(host_objects[host_expect(other->channel_handle, HOST_CHANNEL)]
                  .parent == p->virtual_channel.tsg_handle &&
              other->vas_handle == p->virtual_channel.vas_handle);
        for (ULONG j = 0; j < k; ++j)
            CHECK(other_channel(eight, j)->work_token != other->work_token);
#if OSVGPU_TEST_EXPECT_VIRTUAL_CE
        /* Card #606: each channel has its own copy object, bound with its
         * compute object. */
        CHECK(ce_objects_on(other) == 1);
#endif
    }
    connections_route(p, eight, 8, 12);
    CHECK(routed_count() == 2);
    puts("nvumd connections: 1, 2 and 8 connections routed, one channel each");

    /* A packet whose count is not its context's is refused, and writes
     * nothing. */
    const ULONG multi = adapter.gpuva_nvumd_multi_refusals;
    refused(connections_args(two, 8, 0),
        OSVGPU_VIRTUAL_REFUSE_NVUMD_CONNECTIONS, 13);
    refused(connections_args(eight, 2, 0),
        OSVGPU_VIRTUAL_REFUSE_NVUMD_CONNECTIONS, 14);
    refused(connections_args(one, 2, 0),
        OSVGPU_VIRTUAL_REFUSE_NVUMD_CONNECTIONS, 15);
    CHECK(adapter.gpuva_nvumd_multi_refusals == multi + 3u);
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
    /* Another channel that is not ready takes no packet. */
    osvgpu_wddm_compute_channel *other = other_channel(two, 0);
    other->compute_bind = 0;
    refused(connections_args(two, 2, 0), OSVGPU_VIRTUAL_REFUSE_CHANNEL, 16);
    other->compute_bind = OSVGPU_VIRTUAL_COMPUTE_BOUND;

    /* A reset of a routed packet frees its other channels too, not another
     * context's; they are not made again, so the context's packets are
     * refused, while the process's channel is made again with the next
     * context. */
    osvgpu_wddm_submit_packet reset_packet;
    memset(&reset_packet, 0, sizeof(reset_packet));
    reset_packet.compute_channel = &p->virtual_channel;
    reset_packet.diagnostic_kind = OSVGPU_WDDM_VIRTUAL_KIND;
    reset_packet.connections = two->connections;
    const ULONG other_handle = other->channel_handle;
    CHECK(osvgpu_wddm_quiesce_scheduled_channel(&adapter, &reset_packet) ==
          STATUS_SUCCESS);
    CHECK(host_find(other_handle) == HOST_OBJECTS && other->stage == 5 &&
          !other->work_token && host_count(HOST_CHANNEL) == 7 &&
          other_channel(eight, 0)->stage == OSVGPU_WDDM_VIRTUAL_CHANNEL_STAGE);
    connections_blob(0);
    CHECK(open_connections_context(device, &spare) == STATUS_SUCCESS);
    CHECK(host_count(HOST_CHANNEL) == 8);
#if OSVGPU_INTERNAL_VIRTUAL_FAULTS
    /* Reset invalidated the process channel shared by both contexts. */
    refused(connections_args(two, 2, 0), OSVGPU_VIRTUAL_REFUSE_LOST, 17);
    CHECK(osvgpu_wddm_destroy_context(eight) == STATUS_SUCCESS);
    connections_blob(7);
    CHECK(open_connections_context(device, &eight) == STATUS_SUCCESS);
#else
    refused(connections_args(two, 2, 0), OSVGPU_VIRTUAL_REFUSE_CHANNEL, 17);
#endif
    connections_route(p, eight, 8, 18);
    puts("nvumd connections: a reset takes the packet's other channels; "
         "they are not made again");
#else
    spare = NULL;
#endif

    /* Teardown with the channels live: a context's channels go with it, the
     * process's stays. */
    CHECK(osvgpu_wddm_destroy_context(two) == STATUS_SUCCESS);
    CHECK(traced_value(L"GpuVaNvumdConnectionsCloseTrace") == 0 &&
          host_count(HOST_CHANNEL) == 8);
    /* With a packet of its own queued it keeps them; the process frees them
     * before the TSG's own channel. */
    const DXGKARG_SUBMITCOMMANDVIRTUAL queued = connections_args(eight, 8, 19);
    CHECK(submit_args(&queued) == STATUS_SUCCESS);
    osvgpu_wddm_compute_channel *left[OSVGPU_NVUMD_CONTEXT_MAX_OTHERS];
    ULONG handles[OSVGPU_NVUMD_CONTEXT_MAX_OTHERS];
    for (ULONG k = 0; k < 7; ++k) {
        left[k] = other_channel(eight, k);
        handles[k] = left[k]->channel_handle;
    }
    CHECK(osvgpu_wddm_destroy_context(eight) == STATUS_SUCCESS);
    CHECK(traced_value(L"GpuVaNvumdConnectionsCloseTrace") ==
              (ULONG)STATUS_DEVICE_BUSY &&
          traced_value(L"GpuVaNvumdRoutedTrace") == routed_count() &&
          host_count(HOST_CHANNEL) == 8);
    for (ULONG k = 0; k < 7; ++k) {
        gpu_run(left[k]);
        ran(4, CONNECTIONS_VALUE + 0x10u * (k + 1u));
    }
    gpu_run(&p->virtual_channel);
    ran(4, CONNECTIONS_VALUE);
    tick();
    fences_are(19, 19);
    CHECK(osvgpu_wddm_destroy_context(one) == STATUS_SUCCESS);
    if (spare != NULL)
        CHECK(osvgpu_wddm_destroy_context(spare) == STATUS_SUCCESS);
    osvgpu_wddm_release_process(device->process); /* DestroyDevice */
    const ULONG zero_channel = p->virtual_channel.channel_handle;
    const ULONG start = host_calls;
    CHECK(osvgpu_wddm_destroy_process(&adapter, p) == STATUS_SUCCESS);
    /* Last made first, each before the process's channel. */
    ULONG at[OSVGPU_NVUMD_CONTEXT_MAX_OTHERS] = {0}, zero_at = 0;
    for (ULONG i = start; i < host_calls; ++i) {
        if (host_log[i].function != OSVGPU_FN_FREE)
            continue;
        for (ULONG k = 0; k < 7; ++k)
            if (host_log[i].handle == handles[k])
                at[k] = i;
        if (host_log[i].handle == zero_channel)
            zero_at = i;
    }
    for (ULONG k = 0; k < 7; ++k)
        CHECK(at[k] != 0 && at[k] < zero_at && (k == 0 || at[k] < at[k - 1]));
    CHECK(objects_live() == 0 && pages_used() == 0 && !adapter.gpuva_handles &&
          !mutex_depth && !locks);
    puts("nvumd connections: a context's channels go with it, or with the "
         "process before its own channel when a packet held them");

    /* A channel the host refuses midway: the ones made before it go again,
     * and the process's channel still takes contexts. */
    virtual_adapter();
    virtual_device_count = 0;
    p = new_process(0xd00, FALSE);
    device = new_device(p);
    vidmm_maps(p, VIRTUAL_VA, 0, 2, FALSE);
    for (ULONG k = 0; k < 8; ++k)
        write_commands(0x100u * k, 4, CONNECTIONS_VALUE + 0x10u * k);
    connections_blob(0);
    CHECK(open_connections_context(device, &one) == STATUS_SUCCESS);
    const ULONG pages = pages_used(), objects = objects_live();
    const ULONG handles_held = adapter.gpuva_handles;
    osvgpu_wddm_context *failed = (osvgpu_wddm_context *)1;
    /* The guest owns the first control page before host registration. */
    connections_blob(1);
    host_refuse_function = OSVGPU_FN_ALLOC_MEMORY;
    CHECK(open_connections_context(device, &failed) == STATUS_NO_MEMORY &&
          failed == NULL && host_refuse_function == 0);
    CHECK(pages_used() == pages && objects_live() == objects);
    connections_blob(7);
    host_refuse_function = OSVGPU_FN_ALLOC_CHANNEL_DMA;
    host_refuse_skip = 3;
    const ULONG before = host_calls;
    CHECK(open_connections_context(device, &failed) == STATUS_NO_MEMORY &&
          failed == NULL && host_refuse_function == 0);
    ULONG channel_allocs = 0;
    for (ULONG i = before; i < host_calls; ++i)
        channel_allocs += host_log[i].function == OSVGPU_FN_ALLOC_CHANNEL_DMA;
    CHECK(channel_allocs == 4 && host_count(HOST_CHANNEL) == 1 &&
          pages_used() == pages && objects_live() == objects &&
          adapter.gpuva_handles == handles_held &&
          (traced_value(L"GpuVaNvumdConnectionsTrace") >> 32) == 7u &&
          (ULONG)traced_value(L"GpuVaNvumdConnectionsTrace") != 0);
    connections_blob(1);
    CHECK(open_connections_context(device, &two) == STATUS_SUCCESS);
    connections_route(p, two, 2, 30);
    puts("nvumd connections: a refused channel midway frees the ones before "
         "it");

    /* A 0xDC1 blob that does not check gets no context, and no host call. */
    const ULONG quiet = host_calls;
    connections_blob(1);
    connections_context_blob[OSVGPU_NVUMD_CONTEXT_OFF_TYPE] = 6;
    CHECK(open_connections_context(device, &failed) ==
              STATUS_INVALID_PARAMETER && failed == NULL);
    connections_blob(7);
    memcpy(connections_context_blob + OSVGPU_NVUMD_CONTEXT_OFF_LIST + 8u * 7u,
        connections_context_blob + OSVGPU_NVUMD_CONTEXT_OFF_LIST, 8);
    CHECK(open_connections_context(device, &failed) ==
              STATUS_INVALID_PARAMETER && failed == NULL);
    CHECK(host_calls == quiet && host_count(HOST_CHANNEL) == 2);

    CHECK(osvgpu_wddm_destroy_context(two) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_destroy_context(one) == STATUS_SUCCESS);
#if OSVGPU_INTERNAL_CTX_RECREATE
    CHECK(host_count(HOST_CHANNEL) == 0);
    connections_blob(0);
    CHECK(open_connections_context(device, &one) == STATUS_SUCCESS);
    CHECK(host_count(HOST_CHANNEL) == 1);
    connections_route(p, one, 1, 31);
    CHECK(osvgpu_wddm_destroy_context(one) == STATUS_SUCCESS);
#endif
    osvgpu_wddm_release_process(device->process);
    CHECK(osvgpu_wddm_destroy_process(&adapter, p) == STATUS_SUCCESS);
    CHECK(objects_live() == 0 && pages_used() == 0 && !adapter.gpuva_handles);
#if OSVGPU_INTERNAL_CTX_RECREATE
    virtual_adapter();
    virtual_device_count = 0;
    p = new_process(0xd01, FALSE);
    device = new_device(p);
    connections_blob(0);
    CHECK(open_connections_context(device, &one) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_destroy_context(one) == STATUS_SUCCESS);
    CHECK(objects_live() == 0 && pages_used() == 0 && !adapter.gpuva_handles);
    CHECK(open_connections_context(device, &two) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_destroy_context(two) == STATUS_SUCCESS);
    osvgpu_wddm_release_process(device->process);
    CHECK(osvgpu_wddm_destroy_process(&adapter, p) == STATUS_SUCCESS);
    CHECK(objects_live() == 0 && pages_used() == 0 && !adapter.gpuva_handles);
#endif
    printf("nvumd connections cases passed\n");
}
#endif
