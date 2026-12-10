/* The runtime validates pairing and completion of queries. This fallback
 * keeps heap metadata only and records zero results into the GPU command list. */
struct osvgpu_d3d12_query_heap {
    struct osvgpu_d3d12_device *device;
    D3D12DDI_QUERY_HEAP_TYPE type;
    UINT count;
};

static SIZE_T APIENTRY osvgpu_d3d12_query_size(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATE_QUERY_HEAP_0001 *args)
{
    (void)device;
    (void)args;
    return sizeof(struct osvgpu_d3d12_query_heap);
}

static HRESULT APIENTRY osvgpu_d3d12_query_create(D3D12DDI_HDEVICE handle,
    const D3D12DDIARG_CREATE_QUERY_HEAP_0001 *args, D3D12DDI_HQUERYHEAP out)
{
    struct osvgpu_d3d12_device *device = osvgpu_d3d12_device_from(handle);
    struct osvgpu_d3d12_query_heap *heap = out.pDrvPrivate;
    if (!device || !heap || !args || !args->Count || args->NodeMask > 1)
        return E_INVALIDARG;
    switch (args->Type) {
    case D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION:
    case D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP:
    case D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS:
    case D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS:
        *heap = (struct osvgpu_d3d12_query_heap){device, args->Type, args->Count};
        return S_OK;
    case D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS:
    case D3D12DDI_QUERY_HEAP_TYPE_0032_COPY_QUEUE_TIMESTAMP:
    case D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1:
        return E_NOTIMPL;
    default:
        return E_INVALIDARG;
    }
}

static void APIENTRY osvgpu_d3d12_query_destroy(D3D12DDI_HDEVICE handle,
    D3D12DDI_HQUERYHEAP query_heap)
{
    struct osvgpu_d3d12_query_heap *heap = query_heap.pDrvPrivate;
    if (heap && heap->device == osvgpu_d3d12_device_from(handle))
        memset(heap, 0, sizeof(*heap));
}

static UINT osvgpu_d3d12_query_stride(const struct osvgpu_d3d12_list *list,
    D3D12DDI_HQUERYHEAP query_heap, D3D12DDI_QUERY_TYPE type, UINT start, UINT count)
{
    const struct osvgpu_d3d12_query_heap *heap = query_heap.pDrvPrivate;
    if (!list->recording || !heap || heap->device != list->device ||
        start > heap->count || count > heap->count - start)
        return 0;
    switch (type) {
    case D3D12DDI_QUERY_TYPE_OCCLUSION:
    case D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION:
        return heap->type == D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION ? sizeof(UINT64) : 0;
    case D3D12DDI_QUERY_TYPE_TIMESTAMP:
        return heap->type == D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP ? sizeof(UINT64) : 0;
    case D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS:
        return heap->type == D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS ?
            sizeof(D3D12DDI_QUERY_DATA_PIPELINE_STATISTICS) : 0;
    case D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM0:
    case D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM1:
    case D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM2:
    case D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM3:
        return heap->type == D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS ?
            sizeof(D3D12DDI_QUERY_DATA_SO_STATISTICS) : 0;
    default:
        return 0;
    }
}

static void APIENTRY osvgpu_d3d12_query_end(D3D12DDI_HCOMMANDLIST command,
    D3D12DDI_HQUERYHEAP heap, D3D12DDI_QUERY_TYPE type, UINT index)
{
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(command);
    if (!list || FAILED(list->recording_error))
        return;
    if (!osvgpu_d3d12_query_stride(list, heap, type, index, 1))
        osvgpu_d3d12_fail_list(list, E_INVALIDARG);
    else if (list->protected_session)
        osvgpu_d3d12_fail_list(list, E_NOTIMPL);
}

static void APIENTRY osvgpu_d3d12_query_begin(D3D12DDI_HCOMMANDLIST command,
    D3D12DDI_HQUERYHEAP heap, D3D12DDI_QUERY_TYPE type, UINT index)
{
    if (type == D3D12DDI_QUERY_TYPE_TIMESTAMP) {
        struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(command);
        if (list)
            osvgpu_d3d12_fail_list(list, E_INVALIDARG);
        return;
    }
    osvgpu_d3d12_query_end(command, heap, type, index);
}

static void APIENTRY osvgpu_d3d12_query_resolve(D3D12DDI_HCOMMANDLIST command,
    D3D12DDI_HQUERYHEAP heap, D3D12DDI_QUERY_TYPE type, UINT start, UINT count,
    D3D12DDI_HRESOURCE destination, UINT64 offset)
{
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(command);
    if (!list || FAILED(list->recording_error))
        return;
    const UINT stride = osvgpu_d3d12_query_stride(list, heap, type, start, count);
    UINT64 remaining = (UINT64)stride * count;
    struct osvgpu_d3d12_span span;
    if (!stride || (offset & 7) || !osvgpu_d3d12_buffer_span(list->device, destination, &span) ||
        offset > span.bytes || remaining > span.bytes - offset) {
        osvgpu_d3d12_fail_list(list, E_INVALIDARG);
        return;
    }
    if (list->protected_session) {
        osvgpu_d3d12_fail_list(list, E_NOTIMPL);
        return;
    }

    /* Use pitch-linear rows when the process has a 2D object. The aligned
     * prefix describes the surface but stays out of the rectangle. */
    const BOOL use_fill =
        InterlockedCompareExchange(&list->device->copy, 0, 0) == OSVGPU_D3D12_COPY_BOUND;
    UINT recorded = list->count;
    while (remaining) {
        const UINT64 base = offset & ~(UINT64)255;
        const UINT prefix = (UINT)(offset - base);
        const UINT bytes = (UINT)min(remaining, 16384u - prefix);
        const UINT pitch = (prefix + bytes + 255u) & ~255u;
        if (use_fill && base <= span.mapped && pitch <= span.mapped - base) {
            const osvgpu_twod_surface row = {
                .gpu_va = span.address + base, .pitch = pitch, .width = (prefix + bytes) / 4,
                .height = 1, .backing_bytes = pitch,
            };
            size_t used;
            if (OSVGPU_D3D12_LIST_DWORDS - recorded < OSVGPU_TWOD_FILL_DWORDS)
                goto capacity;
            if (osvgpu_encode_twod_rect(NULL, &row, 0, 0, prefix / 4, 0, bytes / 4, 1, 0,
                    list->words + recorded, OSVGPU_D3D12_LIST_DWORDS - recorded, &used) != OSVGPU_OK) {
                osvgpu_d3d12_fail_list(list, E_UNEXPECTED);
                return;
            }
            recorded += (UINT)used;
            remaining -= bytes;
            offset += bytes;
        } else {
            /* Releases use the same ordering as WriteBufferImmediate and do
             * not need a 2D object or row padding. */
            if (OSVGPU_D3D12_LIST_DWORDS - recorded < OSVGPU_HOST_SEMA_DWORDS)
                goto capacity;
            osvgpu_d3d12_encode_release(list->words + recorded, span.address + offset, 0);
            recorded += OSVGPU_HOST_SEMA_DWORDS;
            remaining -= sizeof(UINT32);
            offset += sizeof(UINT32);
        }
    }
    list->count = recorded;
    return;

capacity:
    osvgpu_d3d12_fail_list(list, E_NOTIMPL);
}
