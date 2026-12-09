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

typedef struct osvgpu_wddm_virtual_command {
    ULONGLONG address; /* VidMm's */
    ULONG bytes;       /* 0: the fence alone */
} osvgpu_wddm_virtual_command;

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
    osvgpu_wddm_virtual_command command;
    uint32_t fence_push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t command_entry[2], fence_entry[2];
    uint32_t next_put;

    if (state == NULL || !osvgpu_wddm_virtual_channel_ready(state))
        return STATUS_DEVICE_NOT_READY;
    /* A queued packet was checked when it was accepted, and the space may have
     * stopped following VidMm since. It must not run then. SubmitCommandVirtual
     * has returned for it, so this takes the queued-fault path, not the
     * refusal's. */
    if (!osvgpu_wddm_virtual_space_follows(adapter,
            CONTAINING_RECORD(state, osvgpu_wddm_process, virtual_channel)))
        return STATUS_DEVICE_NOT_READY;
    RtlCopyMemory(&command, packet->dma, sizeof(command));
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
    if (command.bytes != 0 &&
        osvgpu_encode_gpfifo_entry(command.address,
            command.bytes / sizeof(ULONG), command_entry) != OSVGPU_OK)
        return STATUS_INVALID_PARAMETER;
    PUCHAR userd = state->userd_page;
    const ULONG gp_get = *(volatile ULONG *)(userd + OSVGPU_USERD_GPGET_OFF);
    ULONG gp_put = *(volatile ULONG *)(userd + OSVGPU_USERD_GPPUT_OFF);
    if (osvgpu_gpfifo_ring_reserve(gp_put, gp_get, OSVGPU_CHANNEL_ENTRIES,
            command.bytes != 0 ? 2u : 1u, &next_put) != OSVGPU_OK)
        return STATUS_DEVICE_BUSY;
    PUCHAR push = state->push_page;
    *(volatile ULONG *)(push + OSVGPU_WDDM_VIRTUAL_FENCE_VALUE_OFFSET) = 0;
    RtlCopyMemory(push + OSVGPU_WDDM_VIRTUAL_FENCE_PUSH_OFFSET, fence_push,
        sizeof(fence_push));
    PUCHAR ring = state->gpfifo_page;
    if (command.bytes != 0) {
        RtlCopyMemory(ring + (SIZE_T)gp_put * sizeof(ULONGLONG),
            command_entry, sizeof(command_entry));
        gp_put = (gp_put + 1u) % OSVGPU_CHANNEL_ENTRIES;
    }
    RtlCopyMemory(ring + (SIZE_T)gp_put * sizeof(ULONGLONG), fence_entry,
        sizeof(fence_entry));
    InterlockedExchange64(&adapter->graphics_last_submit_gpu_va,
        (LONG64)command.address);
    InterlockedExchange(&adapter->graphics_last_submit_dwords,
        (LONG)(command.bytes / sizeof(ULONG)));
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
    if (args->Flags.Paging || args->Flags.Present ||
        args->Flags.RedirectedPresent || args->Flags.Flip ||
        args->Flags.FlipWithNoWait)
        return OSVGPU_VIRTUAL_REFUSE_FLAGS;
    if (!adapter->graphics_accepting_submissions)
        return OSVGPU_VIRTUAL_REFUSE_CLOSED;
    osvgpu_wddm_process *process = context->virtual_process;
    if (!osvgpu_wddm_virtual_channel_ready(&process->virtual_channel))
        return OSVGPU_VIRTUAL_REFUSE_CHANNEL;
    if (!osvgpu_wddm_virtual_space_follows(adapter, process))
        return OSVGPU_VIRTUAL_REFUSE_SPACE;
    const osvgpu_wddm_virtual_command command = {
        .address = args->DmaBufferVirtualAddress,
        .bytes = args->Flags.NullRendering ? 0 : args->DmaBufferSize,
    };
    if (command.bytes != 0) {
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
    if (adapter->graphics_queue_count == OSVGPU_WDDM_SUBMIT_QUEUE_SIZE)
        return OSVGPU_VIRTUAL_REFUSE_FULL;
    osvgpu_wddm_submit_packet *packet = &adapter->graphics_queue[
        (adapter->graphics_queue_head + adapter->graphics_queue_count) %
        OSVGPU_WDDM_SUBMIT_QUEUE_SIZE];
    packet->compute_channel = &process->virtual_channel;
    packet->deadline = osvgpu_wddm_head_time() + OSVGPU_HEAD_TIMEOUT_100NS;
    packet->fence_id = args->SubmissionFenceId;
    packet->dma_bytes = sizeof(command);
    packet->has_textures = 0;
    packet->diagnostic_kind = OSVGPU_WDDM_VIRTUAL_KIND;
    packet->dma_epoch = 0; /* no allocation list: a free waits for it */
    packet->skipped_fence = 0;
    packet->frame = (osvgpu_wddm_post_frame){0};
    RtlCopyMemory(packet->dma, &command, sizeof(command));
    ++adapter->graphics_queue_count;
    if (adapter->graphics_queue_count > adapter->graphics_queue_high_water)
        adapter->graphics_queue_high_water = adapter->graphics_queue_count;
    if (adapter->graphics_queue_count == 1) {
        osvgpu_wddm_begin_graphics_head(adapter);
        if (!NT_SUCCESS(osvgpu_wddm_start_graphics_packet(adapter, packet))) {
            --adapter->graphics_queue_count;
            return OSVGPU_VIRTUAL_REFUSE_START;
        }
    }
    adapter->graphics_last_submitted_fence = packet->fence_id;
    InterlockedExchange64(&adapter->graphics_last_accepted_packet,
                          osvgpu_wddm_packet_breadcrumb(packet));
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
