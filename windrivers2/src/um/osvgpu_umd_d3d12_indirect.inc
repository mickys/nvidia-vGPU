struct osvgpu_d3d12_command_signature {
    struct osvgpu_d3d12_device *device;
    UINT stride;
    UINT argument_bytes;
    D3D12DDI_INDIRECT_ARGUMENT_TYPE type;
};

static SIZE_T APIENTRY osvgpu_d3d12_command_signature_size(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 *args)
{
    (void)device;
    (void)args;
    return sizeof(struct osvgpu_d3d12_command_signature);
}

static HRESULT APIENTRY osvgpu_d3d12_create_command_signature(D3D12DDI_HDEVICE handle,
    const D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 *args, D3D12DDI_HCOMMANDSIGNATURE output)
{
    struct osvgpu_d3d12_device *device = osvgpu_d3d12_device_from(handle);
    struct osvgpu_d3d12_command_signature *signature = output.pDrvPrivate;
    if (!device || !args || !signature || !args->NumArgumentDescs || !args->pArgumentDescs ||
        args->NodeMask > 1 || (args->ByteStride & 3))
        return E_INVALIDARG;
    if (args->NumArgumentDescs != 1)
        return E_NOTIMPL;
    const D3D12DDI_INDIRECT_ARGUMENT_TYPE type = args->pArgumentDescs[0].Type;
    UINT bytes;
    switch (type) {
    case D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW: bytes = 4 * sizeof(UINT); break;
    case D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED: bytes = 5 * sizeof(UINT); break;
    case D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH: bytes = 3 * sizeof(UINT); break;
    default: return E_NOTIMPL;
    }
    if (args->ByteStride < bytes || args->hRootSignature.pDrvPrivate)
        return E_INVALIDARG;
    *signature = (struct osvgpu_d3d12_command_signature){device, args->ByteStride, bytes, type};
    return S_OK;
}

static void APIENTRY osvgpu_d3d12_destroy_command_signature(D3D12DDI_HDEVICE handle,
    D3D12DDI_HCOMMANDSIGNATURE signature_handle)
{
    struct osvgpu_d3d12_command_signature *signature = signature_handle.pDrvPrivate;
    if (signature && signature->device == osvgpu_d3d12_device_from(handle))
        memset(signature, 0, sizeof(*signature));
}

static BOOL osvgpu_d3d12_indirect_span(const struct osvgpu_d3d12_list *list,
    D3D12DDIARG_BUFFER_PLACEMENT placement, UINT64 bytes)
{
    const UINT64 offset = placement.BaseAddress.UMD.Offset;
    struct osvgpu_d3d12_span span;
    return !(offset & 3) &&
        osvgpu_d3d12_buffer_span(list->device, placement.BaseAddress.UMD.hResource, &span) &&
        offset <= span.bytes && bytes <= span.bytes - offset;
}

static void APIENTRY osvgpu_d3d12_execute_indirect(D3D12DDI_HCOMMANDLIST command,
    D3D12DDI_HCOMMANDSIGNATURE signature_handle, UINT count,
    D3D12DDIARG_BUFFER_PLACEMENT arguments, D3D12DDIARG_BUFFER_PLACEMENT count_buffer)
{
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(command);
    if (!list || FAILED(list->recording_error))
        return;
    const struct osvgpu_d3d12_command_signature *signature = signature_handle.pDrvPrivate;
    if (!list->recording || !signature || signature->device != list->device ||
        list->queue_class == D3D12DDI_COMMAND_QUEUE_FLAG_COPY ||
        (list->queue_class != D3D12DDI_COMMAND_QUEUE_FLAG_3D &&
         signature->type != D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH)) {
        osvgpu_d3d12_fail_list(list, E_INVALIDARG);
        return;
    }
    const UINT64 bytes = count ? (UINT64)(count - 1) * signature->stride + signature->argument_bytes : 0;
    if (!osvgpu_d3d12_indirect_span(list, arguments, bytes) ||
        (count_buffer.BaseAddress.UMD.hResource.pDrvPrivate &&
         !osvgpu_d3d12_indirect_span(list, count_buffer, sizeof(UINT)))) {
        osvgpu_d3d12_fail_list(list, E_INVALIDARG);
        return;
    }
    /* GPU-produced arguments must be fetched at execution time. This
     * submission path has no GPU indirect draw or dispatch encoder. */
    if (count)
        osvgpu_d3d12_unsupported_command(command,
            offsetof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0062, pfnExecuteIndirect));
}
