/* CopyBufferRegion on a direct command list (card #264), compiled with
 * OSVGPU_INTERNAL_D3D12; included by osvgpu_umd_d3d12_queue.inc.
 *
 * The copy runs on the process's own virtual channel, the one every queue of
 * the process submits to, with FERMI_TWOD_A on subchannel 3: the class and the
 * one-row Y8 byte copy (osvgpu_encode_twod_bytes) that the shared graphics
 * channel uses for Vulkan's buffer copies, which matched byte for byte on a
 * guest (trials 2026.11.28.13002/13007). Here the class is a child of the
 * process's channel, and both addresses are those VidMm gave the process; that
 * the host accepts the class there and that the engine then translates through
 * the process's space are assumed, not yet measured (assumptions 1 and 2 in
 * notes/d3d12-process-copy-20261203.md). A copy
 * is recorded only once the miniport has said that the channel has that object
 * (osvgpu_d3d12_bind_copy); before that, or after a refusal, the copy fails its
 * list and nothing else: the device is not removed.
 *
 * Order and visibility: the copy's words precede, in the same submission, the
 * release of the submission's number, and the miniport's fence follows that
 * submission on the same channel. Both are host semaphore releases that wait
 * for the engine to be idle (SEMAPHORED bit 20 clear), the same release that
 * ends the shared channel's copies, after which the Vulkan runner read the
 * copied bytes on the CPU. So the bytes are taken to be in memory when either
 * value is: the slot's reuse and the runtime's fence then follow the copy.
 * That is the measured sequence of the shared channel, not yet of this one.
 *
 * A copy that reads what an earlier copy in the list wrote needs a barrier in
 * D3D12, and ResourceBarrier still fails its list; within a list the copies
 * are not ordered against each other by anything here. */

struct osvgpu_d3d12_span {
    UINT64 address; /* the buffer's GPU virtual address */
    UINT64 bytes;   /* its size */
    UINT64 mapped;  /* bytes mapped from `address` on, at least `bytes` */
};

/* A buffer resource of this driver's, else FALSE. Card #29's resources define
 * it; without them the device file's fallback answers FALSE. */
static BOOL osvgpu_d3d12_buffer_span(struct osvgpu_d3d12_device *device,
    D3D12DDI_HRESOURCE resource, struct osvgpu_d3d12_span *span);

/* One rectangle of osvgpu_encode_twod_bytes per piece. */
#define OSVGPU_D3D12_COPY_PIECE OSVGPU_TWOD_BYTE_RECT_MAX

/* The encoder's view of a buffer: 128-byte aligned base and size. The size is
 * rounded up inside what is mapped, so a surface the engine addresses never
 * passes the mapping; the copy itself stays within `bytes`. */
static BOOL osvgpu_d3d12_copy_view(const struct osvgpu_d3d12_span *span,
    osvgpu_twod_buffer *view)
{
    const UINT64 align = OSVGPU_TWOD_BYTE_PITCH_ALIGNMENT - 1u;
    if (!span->address || (span->address & align) || !span->bytes ||
        span->mapped < span->bytes || span->bytes > ~align)
        return FALSE;
    const UINT64 rounded = (span->bytes + align) & ~align;
    if (rounded > (span->mapped & ~align))
        return FALSE;
    view->gpu_va = span->address;
    view->allocation_bytes = rounded;
    return TRUE;
}

static void APIENTRY osvgpu_d3d12_copy_buffer_region(D3D12DDI_HCOMMANDLIST handle,
    D3D12DDIARG_BUFFER_PLACEMENT dst, D3D12DDIARG_BUFFER_PLACEMENT src, UINT64 bytes)
{
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(handle);
    if (!list || FAILED(list->recording_error))
        return;
    if (!list->recording) {
        osvgpu_d3d12_fail_list(list, E_INVALIDARG);
        return;
    }
    if (bytes && (list->predication || list->protected_session)) {
        osvgpu_d3d12_unsupported_command(handle,
            offsetof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0062, pfnCopyBufferRegion));
        return;
    }
    struct osvgpu_d3d12_device *device = list->device;
    struct osvgpu_d3d12_span from, to;
    osvgpu_twod_buffer source, destination;
    const UINT64 src_offset = src.BaseAddress.UMD.Offset;
    const UINT64 dst_offset = dst.BaseAddress.UMD.Offset;
    if (!osvgpu_d3d12_buffer_span(device, src.BaseAddress.UMD.hResource, &from) ||
        !osvgpu_d3d12_buffer_span(device, dst.BaseAddress.UMD.hResource, &to) ||
        !osvgpu_d3d12_copy_view(&from, &source) ||
        !osvgpu_d3d12_copy_view(&to, &destination) ||
        src_offset > from.bytes || bytes > from.bytes - src_offset ||
        dst_offset > to.bytes || bytes > to.bytes - dst_offset) {
        osvgpu_d3d12_fail_list(list, E_INVALIDARG);
        return;
    }
    /* A valid copy of nothing records nothing, with or without the object. */
    if (!bytes)
        return;
    /* Overlapping ranges are not a defined copy. This covers the whole range;
     * the encoder checks each piece only. */
    const UINT64 a = from.address + src_offset, b = to.address + dst_offset;
    if (a < b + bytes && b < a + bytes) {
        osvgpu_d3d12_fail_list(list, E_INVALIDARG);
        return;
    }
    /* Without the copy object a SET_OBJECT would be a channel error. */
    if (InterlockedCompareExchange(&device->copy, 0, 0) != OSVGPU_D3D12_COPY_BOUND) {
        osvgpu_d3d12_fail_list(list, E_OUTOFMEMORY);
        return;
    }
    const UINT64 pieces = (bytes + OSVGPU_D3D12_COPY_PIECE - 1u) / OSVGPU_D3D12_COPY_PIECE;
    if (pieces > (OSVGPU_D3D12_LIST_DWORDS - list->count) / OSVGPU_TWOD_COPY_DWORDS) {
        osvgpu_d3d12_fail_list(list, E_OUTOFMEMORY);
        return;
    }
    UINT count = list->count;
    for (UINT64 done = 0; done < bytes; done += OSVGPU_D3D12_COPY_PIECE) {
        const UINT32 piece = (UINT32)(bytes - done < OSVGPU_D3D12_COPY_PIECE ?
            bytes - done : OSVGPU_D3D12_COPY_PIECE);
        size_t written = 0;
        if (osvgpu_encode_twod_bytes(&source, &destination, src_offset + done,
                dst_offset + done, piece, list->words + count,
                OSVGPU_D3D12_LIST_DWORDS - count, &written) != OSVGPU_OK ||
            written != OSVGPU_TWOD_COPY_DWORDS) {
            osvgpu_d3d12_fail_list(list, E_INVALIDARG);
            return;
        }
        count += (UINT)written;
    }
    list->count = count;
}
