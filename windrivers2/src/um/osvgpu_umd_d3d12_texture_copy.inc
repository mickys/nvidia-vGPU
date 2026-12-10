/* Give FERMI_TWOD_A byte-width surfaces, including for block-compressed
 * formats. Y8 copies preserve the bit pattern and do not touch row padding. */
struct osvgpu_d3d12_texture_copy_view {
    osvgpu_twod_surface surface;
    DXGI_FORMAT format;
    UINT bytes_per_block;
    UINT block_extent;
};

static BOOL osvgpu_d3d12_texture_copy_view(struct osvgpu_d3d12_device *device,
    const D3D12DDIARG_BUFFER_PLACEMENT *placement, D3D12DDIARG_PLACED_RESOURCE layout,
    struct osvgpu_d3d12_texture_copy_view *view)
{
    const D3D12DDI_HRESOURCE handle = placement->BaseAddress.UMD.hResource;
    const UINT64 offset = placement->BaseAddress.UMD.Offset;
    UINT width, height, pitch;
    UINT64 address, logical_bytes, mapped_bytes;
    UINT block_extent, bytes_per_block;
    DXGI_FORMAT format;
    if (layout.Layout == D3D12DDI_RL_SELECT_SUBRESOURCE) {
        const struct osvgpu_d3d12_resource *resource = osvgpu_d3d12_resource_from(device, handle);
        if (!resource || resource->type != D3D12DDI_RT_TEXTURE2D || offset ||
            resource->offset > resource->backing->mapped_bytes)
            return FALSE;
        format = resource->format;
        bytes_per_block = osvgpu_d3d12_format_bytes(format, &block_extent);
        width = osvgpu_d3d12_blocks(resource->width, block_extent);
        height = osvgpu_d3d12_blocks(resource->height, block_extent);
        pitch = resource->pitch;
        address = resource->backing->address + resource->offset;
        logical_bytes = resource->bytes;
        mapped_bytes = resource->backing->mapped_bytes - resource->offset;
    } else {
        struct osvgpu_d3d12_span buffer;
        if (!layout.pLayout || (offset & 511u) ||
            !osvgpu_d3d12_buffer_span(device, handle, &buffer) || offset > buffer.bytes)
            return FALSE;
        UINT depth;
        if (layout.Layout == D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED) {
            const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT *desc = layout.pLayout;
            format = desc->Format;
            width = desc->PhysicalWidth;
            height = desc->PhysicalHeight;
            depth = desc->PhysicalDepth;
            pitch = desc->Pitch;
        } else if (layout.Layout == D3D12DDI_RL_PLACED_VIRTUAL_SUBRESOURCE_PITCHED) {
            const D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT *desc = layout.pLayout;
            format = desc->Format;
            width = desc->PhysicalWidth;
            height = desc->PhysicalHeight;
            depth = desc->PhysicalDepth;
            pitch = desc->Pitch;
            if (desc->VirtualDepth != 1)
                return FALSE;
        } else {
            return FALSE;
        }
        if (depth != 1)
            return FALSE;
        bytes_per_block = osvgpu_d3d12_format_bytes(format, &block_extent);
        address = buffer.address + offset;
        logical_bytes = buffer.bytes - offset;
        mapped_bytes = buffer.mapped - offset;
    }

    const UINT64 row_bytes = (UINT64)width * bytes_per_block;
    if (!width || !height || !bytes_per_block || row_bytes > pitch ||
        pitch % OSVGPU_D3D12_ROW_ALIGNMENT || (UINT64)pitch * height > mapped_bytes ||
        (UINT64)pitch * (height - 1) + row_bytes > logical_bytes)
        return FALSE;
    *view = (struct osvgpu_d3d12_texture_copy_view){
        .surface = {.gpu_va = address, .width = (UINT)row_bytes, .height = height,
                    .pitch = pitch, .backing_bytes = mapped_bytes},
        .format = format, .bytes_per_block = bytes_per_block, .block_extent = block_extent,
    };
    return TRUE;
}

static void APIENTRY osvgpu_d3d12_copy_texture_region(D3D12DDI_HCOMMANDLIST command,
    const D3D12DDIARG_BUFFER_PLACEMENT *destination, D3D12DDIARG_PLACED_RESOURCE destination_layout,
    UINT x, UINT y, UINT z, const D3D12DDIARG_BUFFER_PLACEMENT *source,
    D3D12DDIARG_PLACED_RESOURCE source_layout, const D3D12DDI_BOX *box)
{
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(command);
    if (!list || FAILED(list->recording_error))
        return;
    if (!list->recording || !source || !destination || z)
        goto invalid;
    if (list->predication || list->protected_session ||
        InterlockedCompareExchange(&list->device->copy, 0, 0) != OSVGPU_D3D12_COPY_BOUND)
        goto unsupported;

    const struct osvgpu_d3d12_resource *sr = osvgpu_d3d12_resource_from(list->device, source->BaseAddress.UMD.hResource);
    const struct osvgpu_d3d12_resource *dr = osvgpu_d3d12_resource_from(list->device, destination->BaseAddress.UMD.hResource);
    if ((sr && sr->gpu_flags) || (dr && dr->gpu_flags)) {
        osvgpu_d3d12_copy_texture(command, destination, destination_layout, x, y, z, source, source_layout, box);
        return;
    }
    struct osvgpu_d3d12_texture_copy_view src, dst;
    if (!osvgpu_d3d12_texture_copy_view(list->device, source, source_layout, &src) ||
        !osvgpu_d3d12_texture_copy_view(list->device, destination, destination_layout, &dst))
        goto invalid;
    if (src.format != dst.format)
        goto unsupported;
    if (src.block_extent != 1 && (box || x || y))
        goto unsupported; /* Whole block-compressed subresources only. */

    UINT sx = 0, sy = 0, width = src.surface.width, height = src.surface.height;
    if (box) {
        if (box->Front || box->Back != 1 || box->Left < 0 || box->Top < 0 ||
            box->Left > box->Right || box->Top > box->Bottom ||
            (UINT)box->Right > src.surface.width / src.bytes_per_block ||
            (UINT)box->Bottom > src.surface.height)
            goto invalid;
        sx = box->Left * src.bytes_per_block;
        sy = box->Top;
        width = (box->Right - box->Left) * src.bytes_per_block;
        height = box->Bottom - box->Top;
    }
    const UINT64 dx = (UINT64)x * dst.bytes_per_block;
    if (dx > dst.surface.width || width > dst.surface.width - dx ||
        y > dst.surface.height || height > dst.surface.height - y)
        goto invalid;
    if (!width || !height)
        return;

    const UINT64 src_end = src.surface.gpu_va + (UINT64)src.surface.pitch * src.surface.height;
    const UINT64 dst_end = dst.surface.gpu_va + (UINT64)dst.surface.pitch * dst.surface.height;
    if (src.surface.gpu_va < dst_end && dst.surface.gpu_va < src_end)
        goto invalid;
    if (OSVGPU_D3D12_LIST_DWORDS - list->count < OSVGPU_TWOD_COPY_DWORDS)
        goto unsupported;
    size_t written;
    if (osvgpu_encode_twod_rect_y8(&src.surface, &dst.surface, sx, sy, (UINT)dx, y, width, height,
            list->words + list->count, OSVGPU_D3D12_LIST_DWORDS - list->count, &written) != OSVGPU_OK)
        goto unsupported;
    list->count += (UINT)written;
    return;

invalid:
    osvgpu_d3d12_fail_list(list, E_INVALIDARG);
    return;
unsupported:
    osvgpu_d3d12_unsupported_command(command,
        offsetof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0062, pfnCopyTextureRegion));
}
