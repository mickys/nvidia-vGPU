/* SPDX-License-Identifier: MIT */
/* Virtual submission (D3D12 step 2c, card #100), under OSVGPU_INTERNAL_GPUMMU.
 *
 * A context made for virtual addressing runs on its process's own channel, in
 * the host address space that holds what VidMm mapped for that process
 * (osvgpu_wddm_gpuva_host.inc). The command buffer is not copied or read: its
 * VidMm address goes into the GPFIFO as it is, followed by the driver's fence.
 * The packet then takes the ordinary graphics queue, so completion,
 * preemption, timeout and reset are those of any other packet.
 *
 * SubmitCommandVirtual may fail only with STATUS_INVALID_PARAMETER; any other
 * error is a bugcheck. The OS then puts the calling device in error and takes
 * the fence as completed once the packets before it are, and the driver's last
 * completed fence has to follow (osvgpu_wddm_virtual_skip). So every refusal
 * takes that one path, and none of them stops the adapter.
 *
 * wddm.c includes this ahead of osvgpu_wddm_start_graphics_packet, which
 * calls osvgpu_wddm_virtual_start. */

/* In the process channel's push page, which its address space maps. The
 * channel runs one packet at a time. */
#define OSVGPU_WDDM_VIRTUAL_FENCE_PUSH_OFFSET 0u
#define OSVGPU_WDDM_VIRTUAL_FENCE_VALUE_OFFSET 0x100u

#include "osvgpu/nvumd_submit.h"

/* The observed 539.72 packet has one entry per CUDA connection, 8 by
 * default (CUDA_DEVICE_MAX_CONNECTIONS). */
#define OSVGPU_WDDM_NVUMD_MAX_ENTRIES 8u

_Static_assert(OSVGPU_WDDM_NVUMD_MAX_ENTRIES *
    sizeof(osvgpu_nvumd_submit_entry) <= OSVGPU_GRAPHICS_SEMA_CPU_OFF,
    "virtual entries must fit in the queued DMA storage");

/* Why a submission was refused (GpuVaVirtualRefusalTrace). */
enum {
    OSVGPU_VIRTUAL_REFUSE_CONTEXT = 1, /* not a context with a channel */
    OSVGPU_VIRTUAL_REFUSE_FLAGS,       /* paging or presentation */
    OSVGPU_VIRTUAL_REFUSE_CLOSED,      /* stopping, reset or terminal */
    OSVGPU_VIRTUAL_REFUSE_CHANNEL,     /* a reset took the channel */
    OSVGPU_VIRTUAL_REFUSE_SPACE,       /* the host may not match VidMm */
    OSVGPU_VIRTUAL_REFUSE_RANGE,       /* a malformed command range */
    OSVGPU_VIRTUAL_REFUSE_UNMAPPED,    /* commands the host has not mapped */
    OSVGPU_VIRTUAL_REFUSE_FULL,        /* no queue entry */
    OSVGPU_VIRTUAL_REFUSE_START,       /* the channel took nothing */
    OSVGPU_VIRTUAL_REFUSE_NVUMD_DISABLED, /* NVDA list, switch off (#597) */
    OSVGPU_VIRTUAL_REFUSE_NVUMD_CONNECTIONS, /* NVDA, several connections */
    OSVGPU_VIRTUAL_REFUSE_LOST,        /* a reset took its channel (#604) */
    OSVGPU_VIRTUAL_REFUSE_GUARD,
};

static LONG64 osvgpu_wddm_packet_breadcrumb(
    const osvgpu_wddm_submit_packet *packet);
static ULONGLONG osvgpu_wddm_head_time(void);
static VOID osvgpu_wddm_begin_graphics_head(osvgpu_wddm_adapter *adapter);
static NTSTATUS osvgpu_wddm_start_graphics_packet(
    osvgpu_wddm_adapter *adapter, const osvgpu_wddm_submit_packet *packet);

/* A channel that once had its copy object (card #264) is ready only while it
 * has it: the process's D3D12 lists may name FERMI_TWOD_A, and a SET_OBJECT
 * of a class the channel lacks is a channel error. After a reset the channel
 * is made again before the object is asked for, and the host may refuse it. */
static BOOLEAN osvgpu_wddm_virtual_channel_ready(
    const osvgpu_wddm_compute_channel *state)
{
    return state->graphics_handle != 0 &&
        state->stage == OSVGPU_WDDM_VIRTUAL_CHANNEL_STAGE &&
        state->work_token != 0 && state->userd_page != NULL &&
        state->gpfifo_page != NULL && state->push_page != NULL &&
        (!state->copy_wanted ||
         state->copy_state == OSVGPU_VIRTUAL_COPY_BOUND)
#if OSVGPU_INTERNAL_COMPUTE_BIND
        && state->compute_bind == OSVGPU_VIRTUAL_COMPUTE_BOUND
#endif
        ;
}

#if OSVGPU_INTERNAL_VIRTUAL_FAULTS
/* Card #604: every channel we make names our one notifier page as its
 * hObjectError, and on a channel error the host's RM writes an NvNotification
 * at index 0 (NV_CHANNELGPFIFO_NOTIFICATION_TYPE_ERROR): time stamp, info32 =
 * the RC type (the Xid), info16, then a nonzero status (open-gpu-kernel-modules
 * nvgputypes.h, nvos.h, nverror.h). The page is shared, but one packet runs at
 * a time, so a write while a virtual packet is the head is that packet's. Not
 * yet seen on this host: the last fault's bytes are traced so a run that hits
 * an error anyway shows whether the host writes them. Holds
 * graphics_submit_lock. */
static BOOLEAN osvgpu_wddm_virtual_error_written(osvgpu_wddm_adapter *adapter)
{
    UCHAR seen[sizeof(adapter->gpuva_error_snapshot)];
    BOOLEAN changed = FALSE;
    if (adapter->system_memory_page == NULL)
        return FALSE;
    KeMemoryBarrier();
    RtlCopyMemory(seen, adapter->system_memory_page, sizeof(seen));
    for (ULONG i = 0; i < sizeof(seen); ++i)
        changed |= seen[i] != adapter->gpuva_error_snapshot[i];
    const ULONG info32 = (ULONG)seen[8] | ((ULONG)seen[9] << 8) |
        ((ULONG)seen[10] << 16) | ((ULONG)seen[11] << 24);
    const USHORT info16 = (USHORT)(seen[12] | (seen[13] << 8));
    const USHORT status = (USHORT)(seen[14] | (seen[15] << 8));
    adapter->gpuva_error_seen = info32 | ((ULONGLONG)info16 << 32) |
        ((ULONGLONG)status << 48);
    return changed && status != 0 && info32 != 0 && info32 <= 0xffu;
}
#endif

/* Whether the host's space can still be taken to match VidMm's. A failed
 * space does not, and after a lost reply the layer makes no more host calls, so
 * an invalidation since then has not reached the host. */
static BOOLEAN osvgpu_wddm_virtual_space_follows(
    const osvgpu_wddm_adapter *adapter, const osvgpu_wddm_process *process)
{
    return !adapter->rpc_poisoned && process->gpuva.ops != NULL &&
        NT_SUCCESS(process->gpuva.failure);
}

/* A virtual packet's part of osvgpu_wddm_start_graphics_packet: its GPFIFO
 * entries and fence. The caller publishes `next_put`. Holds
 * graphics_submit_lock. */
static NTSTATUS osvgpu_wddm_virtual_start(osvgpu_wddm_adapter *adapter,
    const osvgpu_wddm_submit_packet *packet, PUCHAR *userd_out,
    ULONG *token_out, uint32_t *next_out)
{
    const osvgpu_wddm_compute_channel *state = packet->compute_channel;
    osvgpu_nvumd_submit_entry commands[OSVGPU_WDDM_NVUMD_MAX_ENTRIES];
    const ULONG count = packet->dma_bytes / sizeof(commands[0]);
    uint32_t fence_push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t command_entries[OSVGPU_WDDM_NVUMD_MAX_ENTRIES][2], fence_entry[2];
    uint32_t next_put;

    if (count == 0 || count > OSVGPU_WDDM_NVUMD_MAX_ENTRIES ||
        packet->dma_bytes != count * sizeof(commands[0]))
        return STATUS_INVALID_PARAMETER;
    if (state == NULL || !osvgpu_wddm_virtual_channel_ready(state))
        return STATUS_DEVICE_NOT_READY;
    /* Entries 1.. of a routed packet go to the context's other channels,
     * one each; channel 0 takes entry 0 and the fence (card #603). */
    ULONG others = 0;
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
    osvgpu_wddm_nvumd_connections *block = packet->connections;
    uint32_t other_fence[OSVGPU_NVUMD_CONTEXT_MAX_OTHERS][2];
    uint32_t other_put[OSVGPU_NVUMD_CONTEXT_MAX_OTHERS];
    if (block != NULL) {
        if (count != 1u + block->count || block->count != block->others)
            return STATUS_INVALID_PARAMETER;
        others = block->count;
    }
    for (ULONG k = 0; k < others; ++k)
        if (!osvgpu_wddm_virtual_channel_ready(&block->extra[k]))
            return STATUS_DEVICE_NOT_READY;
#endif
    /* A queued packet was checked when it was accepted, and the space may have
     * stopped following VidMm since. It must not run then. SubmitCommandVirtual
     * has returned for it, so this takes the queued-fault path, not the
     * refusal's. */
    if (!osvgpu_wddm_virtual_space_follows(adapter,
            CONTAINING_RECORD(state, osvgpu_wddm_process, virtual_channel)))
        return STATUS_DEVICE_NOT_READY;
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
    if (packet->nvumd_packet && (adapter->nvumd_pending_releases ||
            CONTAINING_RECORD(state, osvgpu_wddm_process,
                              virtual_channel)->nvumd_mapping_changing))
        return STATUS_DEVICE_NOT_READY;
    if (packet->nvumd_packet) {
        const osvgpu_wddm_device *d = adapter->nvumd_devices;
        while (d && d->trace_id != packet->nvumd_device_id)
            d = d->guard_next;
        if (!d || d->allocation_refused)
            return STATUS_DEVICE_NOT_READY;
    }
#endif
    RtlCopyMemory(commands, packet->dma, packet->dma_bytes);
    const ULONGLONG value_va =
        state->push_gpu_va + OSVGPU_WDDM_VIRTUAL_FENCE_VALUE_OFFSET;
    if (osvgpu_encode_graphics_fence(fence_push, fence_entry) != OSVGPU_OK ||
        (value_va >> 32) > 0xffu ||
        osvgpu_encode_gpfifo_entry(
            state->push_gpu_va + OSVGPU_WDDM_VIRTUAL_FENCE_PUSH_OFFSET,
            OSVGPU_HOST_SEMA_DWORDS, fence_entry) != OSVGPU_OK)
        return STATUS_DEVICE_PROTOCOL_ERROR;
    /* The release waits for the engine to be idle first (graphics_fence). */
    fence_push[1] = (ULONG)(value_va >> 32);
    fence_push[2] = (ULONG)value_va;
    const ULONG entry_count = commands[0].bytes != 0 ? count : 0;
    if (others != 0 && entry_count == 0)
        return STATUS_INVALID_PARAMETER;
    for (ULONG i = 0; i < entry_count; ++i) {
        if (osvgpu_encode_gpfifo_entry(commands[i].address,
                commands[i].bytes / sizeof(ULONG), command_entries[i]) != OSVGPU_OK)
            return STATUS_INVALID_PARAMETER;
        command_entries[i][1] |= commands[i].high_flags;
    }
    PUCHAR userd = state->userd_page;
    const ULONG gp_get = *(volatile ULONG *)(userd + OSVGPU_USERD_GPGET_OFF);
    ULONG gp_put = *(volatile ULONG *)(userd + OSVGPU_USERD_GPPUT_OFF);
    if (osvgpu_gpfifo_ring_reserve(gp_put, gp_get, OSVGPU_CHANNEL_ENTRIES,
            entry_count - others + 1u, &next_put) != OSVGPU_OK)
        return STATUS_DEVICE_BUSY;
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
    /* Room on every channel before any of them is written. */
    for (ULONG k = 0; k < others; ++k) {
        const osvgpu_wddm_compute_channel *other = &block->extra[k];
        const PUCHAR other_userd = other->userd_page;
        if (((other->push_gpu_va + OSVGPU_WDDM_VIRTUAL_FENCE_VALUE_OFFSET) >> 32) > 0xffu ||
            osvgpu_encode_gpfifo_entry(other->push_gpu_va + OSVGPU_WDDM_VIRTUAL_FENCE_PUSH_OFFSET,
                OSVGPU_HOST_SEMA_DWORDS, other_fence[k]) != OSVGPU_OK)
            return STATUS_DEVICE_PROTOCOL_ERROR;
        if (osvgpu_gpfifo_ring_reserve(
                *(volatile ULONG *)(other_userd + OSVGPU_USERD_GPPUT_OFF),
                *(volatile ULONG *)(other_userd + OSVGPU_USERD_GPGET_OFF),
                OSVGPU_CHANNEL_ENTRIES, 2u, &other_put[k]) != OSVGPU_OK)
            return STATUS_DEVICE_BUSY;
    }
    /* Append an independent engine-idle release on every routed channel. */
    for (ULONG k = 0; k < others; ++k) {
        osvgpu_wddm_compute_channel *other = &block->extra[k];
        PUCHAR other_userd = other->userd_page;
        const ULONG put =
            *(volatile ULONG *)(other_userd + OSVGPU_USERD_GPPUT_OFF);
        RtlCopyMemory((PUCHAR)other->gpfifo_page +
            (SIZE_T)put * sizeof(ULONGLONG), command_entries[1u + k],
            sizeof(command_entries[0]));
        const ULONGLONG other_va = other->push_gpu_va + OSVGPU_WDDM_VIRTUAL_FENCE_VALUE_OFFSET;
        uint32_t release[OSVGPU_HOST_SEMA_DWORDS];
        RtlCopyMemory(release, fence_push, sizeof(release));
        release[1] = (ULONG)(other_va >> 32);
        release[2] = (ULONG)other_va;
        PUCHAR other_push = other->push_page;
        *(volatile ULONG *)(other_push + OSVGPU_WDDM_VIRTUAL_FENCE_VALUE_OFFSET) = 0;
        RtlCopyMemory(other_push + OSVGPU_WDDM_VIRTUAL_FENCE_PUSH_OFFSET, release, sizeof(release));
        RtlCopyMemory((PUCHAR)other->gpfifo_page +
            (SIZE_T)((put + 1u) % OSVGPU_CHANNEL_ENTRIES) * sizeof(ULONGLONG),
            other_fence[k], sizeof(other_fence[k]));
        block->expected_get[k] = other_put[k];
        KeMemoryBarrier();
        *(volatile ULONG *)(other_userd + OSVGPU_USERD_GPPUT_OFF) = other_put[k];
        KeMemoryBarrier();
        WRITE_REGISTER_ULONG((PULONG)((PUCHAR)adapter->bar0 +
            OSVGPU_USERMODE_DOORBELL), other->work_token);
    }
#endif
    PUCHAR push = state->push_page;
    *(volatile ULONG *)(push + OSVGPU_WDDM_VIRTUAL_FENCE_VALUE_OFFSET) = 0;
    RtlCopyMemory(push + OSVGPU_WDDM_VIRTUAL_FENCE_PUSH_OFFSET, fence_push,
        sizeof(fence_push));
    PUCHAR ring = state->gpfifo_page;
    for (ULONG i = 0; i < entry_count - others; ++i) {
        RtlCopyMemory(ring + (SIZE_T)gp_put * sizeof(ULONGLONG),
            command_entries[i], sizeof(command_entries[i]));
        gp_put = (gp_put + 1u) % OSVGPU_CHANNEL_ENTRIES;
    }
    RtlCopyMemory(ring + (SIZE_T)gp_put * sizeof(ULONGLONG), fence_entry,
        sizeof(fence_entry));
    InterlockedExchange64(&adapter->graphics_last_submit_gpu_va,
        (LONG64)commands[0].address);
    InterlockedExchange(&adapter->graphics_last_submit_dwords,
        (LONG)(commands[0].bytes / sizeof(ULONG)));
#if OSVGPU_INTERNAL_VIRTUAL_FAULTS
    /* What the notifier holds before this packet can fault (card #604). */
    adapter->gpuva_head_channel_error = FALSE;
    if (adapter->system_memory_page != NULL)
        RtlCopyMemory(adapter->gpuva_error_snapshot,
            adapter->system_memory_page, sizeof(adapter->gpuva_error_snapshot));
#endif
#if OSVGPU_INTERNAL_NVUMD_SUBMIT
    osvgpu_submit_history *history = &adapter->submit_history;
    const ULONGLONG ordinal = history->count++;
    history->records[ordinal % RTL_NUMBER_OF(history->records)] =
        (osvgpu_submit_trace){
            .ordinal = ordinal + 1, .fence_address = value_va,
            .fence_id = packet->fence_id, .fence_value = fence_push[3],
            .vas = state->vas_handle, .channel = state->channel_handle,
            .work_token = state->work_token,
#if OSVGPU_INTERNAL_VIRTUAL_CE
            .ce_object = state->ce_handle, .ce_instance = state->ce_instance,
            .ce_state = state->ce_state,
#endif
        };
    /* Card #607: when it reached the host. */
    if (packet->timing_ordinal - 1u < OSVGPU_PACKET_TIMING_RECORDS) {
        osvgpu_packet_timing *timing =
            &adapter->packet_timings.records[packet->timing_ordinal - 1u];
        if (timing->start_time == 0) {
            timing->start_time = osvgpu_wddm_head_time();
            timing->start_ordinal = (ULONG)(ordinal + 1);
        }
    }
#endif
    *userd_out = userd;
    *token_out = state->work_token;
    *next_out = next_put;
    return STATUS_SUCCESS;
}

/* A refused fence whose earlier packets are all complete. Where an earlier
 * completion is still to be reported, the next notification carries this one,
 * which covers it; otherwise there is nothing to notify. Holds
 * graphics_submit_lock. */
static VOID osvgpu_wddm_virtual_complete_skipped(osvgpu_wddm_adapter *adapter,
    UINT fence)
{
    const BOOLEAN owed =
        InterlockedCompareExchange64(&adapter->graphics_completed_fence_id,
            0, 0) !=
        InterlockedCompareExchange64(&adapter->graphics_last_reported_fence_id,
            0, 0);
    InterlockedExchange64(&adapter->graphics_completed_fence_id, fence);
    if (!owed)
        InterlockedExchange64(&adapter->graphics_last_reported_fence_id, fence);
}

/* The fence of a refused submission: completed now if nothing is queued, else
 * when the last queued packet retires. Holds graphics_submit_lock. */
static VOID osvgpu_wddm_virtual_skip(osvgpu_wddm_adapter *adapter, UINT fence)
{
    /* A reset reports the last fence the OS handed over. */
    adapter->graphics_last_submitted_fence = fence;
    if (adapter->graphics_queue_count == 0)
        osvgpu_wddm_virtual_complete_skipped(adapter, fence);
    else
        adapter->graphics_queue[(adapter->graphics_queue_head +
            adapter->graphics_queue_count - 1u) %
            OSVGPU_WDDM_SUBMIT_QUEUE_SIZE].skipped_fence = fence;
}

/* Queues the submission, or says why not. Holds graphics_submit_lock, under
 * which a region of the mapping record is not freed. */
static ULONG osvgpu_wddm_virtual_accept(osvgpu_wddm_adapter *adapter,
    const DXGKARG_SUBMITCOMMANDVIRTUAL *args)
{
    const osvgpu_wddm_context *context =
        (const osvgpu_wddm_context *)args->hContext;
    if (context == NULL || context->magic != OSVGPU_WDDM_CONTEXT_MAGIC ||
        context->device == NULL ||
        context->device->magic != OSVGPU_WDDM_DEVICE_MAGIC ||
        context->device->adapter != adapter ||
        context->virtual_process == NULL || args->NodeOrdinal != 0 ||
        args->EngineOrdinal != 0)
        return OSVGPU_VIRTUAL_REFUSE_CONTEXT;
    BOOLEAN redirected = FALSE;
#if OSVGPU_INTERNAL_D3D12
    redirected = osvgpu_wddm_is_redirected_virtual_submit(args);
#endif
    if (args->Flags.Paging || (!redirected && (args->Flags.Present ||
        args->Flags.RedirectedPresent || args->Flags.Flip || args->Flags.FlipWithNoWait)))
        return OSVGPU_VIRTUAL_REFUSE_FLAGS;
    if (!adapter->graphics_accepting_submissions)
        return OSVGPU_VIRTUAL_REFUSE_CLOSED;
    osvgpu_wddm_process *process = context->virtual_process;
#if OSVGPU_INTERNAL_VIRTUAL_FAULTS
    /* Its GR context went with the channel: the library has to make a new
     * context (card #604). */
    if (context->virtual_generation != process->virtual_generation)
        return OSVGPU_VIRTUAL_REFUSE_LOST;
#endif
    if (!osvgpu_wddm_virtual_channel_ready(&process->virtual_channel))
        return OSVGPU_VIRTUAL_REFUSE_CHANNEL;
    if (!osvgpu_wddm_virtual_space_follows(adapter, process))
        return OSVGPU_VIRTUAL_REFUSE_SPACE;
    osvgpu_nvumd_submit_entry commands[OSVGPU_WDDM_NVUMD_MAX_ENTRIES] = {{
        .address = args->DmaBufferVirtualAddress,
        .bytes = (redirected || args->Flags.NullRendering) ? 0 : args->DmaBufferSize,
    }};
    ULONG count = 1;
    BOOLEAN nvumd = FALSE;
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
    osvgpu_wddm_nvumd_connections *routed = NULL;
#endif
    /* NVIDIA's user-mode library (card #597) passes Commands = 1 and its
     * GPFIFO entry list in the private data, which starts with NVDA. */
    const UINT private_size = args->DmaBufferUmdPrivateDataSize;
    if (args->pDmaBufferPrivateData != NULL &&
        private_size <= args->DmaBufferPrivateDataSize &&
        osvgpu_nvumd_submit_has_magic(args->pDmaBufferPrivateData,
            private_size)) {
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
        if (context->device->allocation_refused ||
                process->nvumd_mapping_changing || adapter->nvumd_pending_releases) {
            ++context->device->nvumd_guard_refusals;
            return OSVGPU_VIRTUAL_REFUSE_GUARD;
        }
#endif
        nvumd = TRUE;
        uint32_t connections;
        count = (ULONG)osvgpu_nvumd_submit_parse(args->pDmaBufferPrivateData,
            private_size, OSVGPU_GPUVA_LIMIT, commands,
            OSVGPU_WDDM_NVUMD_MAX_ENTRIES, &connections);
        adapter->gpuva_nvumd_parsed_entries = count;
        if (count == 0)
            return OSVGPU_VIRTUAL_REFUSE_RANGE;
        /* Entry 0 waits for semaphores the other connections' entries
         * release; on one channel that never completes. With the context's
         * other channels (card #603) entry k runs on channel k. */
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
        const osvgpu_wddm_nvumd_connections *block = context->connections;
        if (connections != 1 && (block == NULL ||
                block->count != block->others ||
                connections != 1u + block->others)) {
            ++adapter->gpuva_nvumd_multi_refusals;
            return OSVGPU_VIRTUAL_REFUSE_NVUMD_CONNECTIONS;
        }
        for (ULONG k = 0; connections != 1 && k < block->count; ++k)
            if (!osvgpu_wddm_virtual_channel_ready(&block->extra[k]))
                return OSVGPU_VIRTUAL_REFUSE_CHANNEL;
        if (connections != 1 && !args->Flags.NullRendering)
            routed = context->connections;
#else
        if (connections != 1) {
            ++adapter->gpuva_nvumd_multi_refusals;
            return OSVGPU_VIRTUAL_REFUSE_NVUMD_CONNECTIONS;
        }
#endif
        if (args->Flags.NullRendering) {
            commands[0].bytes = 0;
            count = 1;
        }
    }
    for (ULONG i = 0; i < count; ++i) {
        const osvgpu_nvumd_submit_entry command = commands[i];
        if (command.bytes == 0)
            continue;
        if ((command.address % sizeof(ULONG)) != 0 ||
            (command.bytes % sizeof(ULONG)) != 0 ||
            command.bytes / sizeof(ULONG) > OSVGPU_GPFIFO_MAX_DWORDS ||
            command.address >= OSVGPU_GPUVA_LIMIT ||
            command.bytes > OSVGPU_GPUVA_LIMIT - command.address)
            return OSVGPU_VIRTUAL_REFUSE_RANGE;
        /* A fetch from an unmapped address would fault the channel, and the
         * recovery from that is an adapter reset. */
        if (!osvgpu_gpuva_is_mapped(&process->gpuva, command.address,
                command.bytes))
            return OSVGPU_VIRTUAL_REFUSE_UNMAPPED;
    }
    /* NVIDIA's stream needs engine objects our channel does not have yet
     * (card #598); on the host that is a channel error. */
    if (nvumd && !OSVGPU_INTERNAL_NVUMD_SUBMIT)
        return OSVGPU_VIRTUAL_REFUSE_NVUMD_DISABLED;
    if (adapter->graphics_queue_count == OSVGPU_WDDM_SUBMIT_QUEUE_SIZE)
        return OSVGPU_VIRTUAL_REFUSE_FULL;
    osvgpu_wddm_submit_packet *packet = &adapter->graphics_queue[
        (adapter->graphics_queue_head + adapter->graphics_queue_count) %
        OSVGPU_WDDM_SUBMIT_QUEUE_SIZE];
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
    packet->nvumd_packet = nvumd;
    packet->nvumd_device_id = context->device->trace_id;
#endif
    packet->compute_channel = &process->virtual_channel;
    packet->deadline = osvgpu_wddm_head_time() + OSVGPU_HEAD_TIMEOUT_100NS;
    packet->fence_id = args->SubmissionFenceId;
    packet->dma_bytes = count * sizeof(commands[0]);
    packet->has_textures = 0;
    packet->diagnostic_kind = OSVGPU_WDDM_VIRTUAL_KIND;
    packet->dma_epoch = 0; /* no allocation list: a free waits for it */
    packet->skipped_fence = 0;
    packet->frame = (osvgpu_wddm_post_frame){0};
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
    packet->connections = routed;
#endif
    RtlCopyMemory(packet->dma, commands, packet->dma_bytes);
#if OSVGPU_INTERNAL_NVUMD_SUBMIT
    /* Card #607: the accept time and how far the mapping history was. */
    osvgpu_packet_timings *timings = &adapter->packet_timings;
    packet->timing_ordinal = (ULONG)++timings->count;
    if (packet->timing_ordinal <= OSVGPU_PACKET_TIMING_RECORDS)
        timings->records[packet->timing_ordinal - 1u] = (osvgpu_packet_timing){
            .accept_time = osvgpu_wddm_head_time(),
            .mapping_ordinal = adapter->mapping_history.count,
            .ordinal = packet->timing_ordinal, .fence_id = packet->fence_id,
        };
#endif
    ++adapter->graphics_queue_count;
    if (adapter->graphics_queue_count > adapter->graphics_queue_high_water)
        adapter->graphics_queue_high_water = adapter->graphics_queue_count;
    if (adapter->graphics_queue_count == 1) {
        osvgpu_wddm_begin_graphics_head(adapter);
        if (!NT_SUCCESS(osvgpu_wddm_start_graphics_packet(adapter, packet))) {
            --adapter->graphics_queue_count;
#if OSVGPU_INTERNAL_NVUMD_SUBMIT
            if (packet->timing_ordinal <= OSVGPU_PACKET_TIMING_RECORDS)
                timings->records[packet->timing_ordinal - 1u].flags |=
                    OsPacketStartRefused;
#endif
            return OSVGPU_VIRTUAL_REFUSE_START;
        }
    }
    adapter->graphics_last_submitted_fence = packet->fence_id;
    InterlockedExchange64(&adapter->graphics_last_accepted_packet,
                          osvgpu_wddm_packet_breadcrumb(packet));
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
    if (routed != NULL)
        ++adapter->gpuva_nvumd_routed;
#endif
    return 0;
}

static NTSTATUS APIENTRY osvgpu_wddm_submit_command_virtual(
    HANDLE adapter_handle, IN_CONST_PDXGKARG_SUBMITCOMMANDVIRTUAL args)
{
    osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)adapter_handle;
    KIRQL old_irql;

    if (adapter == NULL || args == NULL)
        return STATUS_INVALID_PARAMETER;
    InterlockedIncrement(&adapter->graphics_submit_count);
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
    const ULONG refusal = osvgpu_wddm_virtual_accept(adapter, args);
    if (refusal != 0) {
        osvgpu_wddm_virtual_skip(adapter, args->SubmissionFenceId);
        ++adapter->gpuva_virtual_refusals;
        adapter->gpuva_virtual_refusal = refusal;
    } else {
        ++adapter->gpuva_virtual_submits;
    }
    KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
    return refusal != 0 ? STATUS_INVALID_PARAMETER : STATUS_SUCCESS;
}
