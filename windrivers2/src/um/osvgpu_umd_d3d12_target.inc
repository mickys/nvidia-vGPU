/* Descriptor storage and pitch-linear RGBA8 target commands for CORE_0062. */
struct osvgpu_d3d12_descriptor_heap {
    void *cpu;
    UINT count;
    D3D12DDI_DESCRIPTOR_HEAP_TYPE type;
    struct osvgpu_d3d12_heap_backing *backing;
};

static SIZE_T APIENTRY osvgpu_d3d12_descriptor_heap_size(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *args)
{
    (void)device;
    (void)args;
    return sizeof(struct osvgpu_d3d12_descriptor_heap);
}

static HRESULT APIENTRY osvgpu_d3d12_create_descriptor_heap(D3D12DDI_HDEVICE device_handle,
    const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *args, D3D12DDI_HDESCRIPTORHEAP handle)
{
    struct osvgpu_d3d12_device *device = osvgpu_d3d12_device_from(device_handle);
    struct osvgpu_d3d12_descriptor_heap *heap = handle.pDrvPrivate;
    if (!device || !args || !heap || !args->NumDescriptors ||
        args->NumDescriptors > OSVGPU_RESOURCE_MAX_BYTES / 32u || args->NodeMask > 1 ||
        (UINT)args->Type >= D3D12DDI_DESCRIPTOR_HEAP_TYPE_NUM_TYPES)
        return E_INVALIDARG;
    *heap = (struct osvgpu_d3d12_descriptor_heap){0};
    heap->count = args->NumDescriptors;
    heap->type = args->Type;
    const UINT bytes = args->NumDescriptors * 32u;
    if (args->Flags & D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) {
        if (args->Type >= D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV)
            return E_INVALIDARG;
        const D3D12DDIARG_CREATEHEAP_0001 props = {
            .CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE,
        };
        HRESULT hr = osvgpu_d3d12_new_backing(device, &props, bytes, &heap->backing);
        if (FAILED(hr))
            return hr;
        heap->cpu = heap->backing->memory;
    } else {
        heap->cpu = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, bytes);
    }
    return heap->cpu ? S_OK : E_OUTOFMEMORY;
}

static void APIENTRY osvgpu_d3d12_destroy_descriptor_heap(D3D12DDI_HDEVICE device,
    D3D12DDI_HDESCRIPTORHEAP handle)
{
    (void)device;
    struct osvgpu_d3d12_descriptor_heap *heap = handle.pDrvPrivate;
    if (!heap) return;
    if (heap->backing)
        osvgpu_d3d12_release_backing(heap->backing);
    else if (heap->cpu)
        HeapFree(GetProcessHeap(), 0, heap->cpu);
    *heap = (struct osvgpu_d3d12_descriptor_heap){0};
}

static D3D12DDI_CPU_DESCRIPTOR_HANDLE APIENTRY osvgpu_d3d12_cpu_start(D3D12DDI_HDEVICE device,
    D3D12DDI_HDESCRIPTORHEAP handle)
{
    (void)device;
    const struct osvgpu_d3d12_descriptor_heap *heap = handle.pDrvPrivate;
    return (D3D12DDI_CPU_DESCRIPTOR_HANDLE){heap ? (SIZE_T)heap->cpu : 0};
}

static D3D12DDI_GPU_DESCRIPTOR_HANDLE APIENTRY osvgpu_d3d12_gpu_start(D3D12DDI_HDEVICE device,
    D3D12DDI_HDESCRIPTORHEAP handle)
{
    (void)device;
    const struct osvgpu_d3d12_descriptor_heap *heap = handle.pDrvPrivate;
    return (D3D12DDI_GPU_DESCRIPTOR_HANDLE){heap && heap->backing ? heap->backing->address : 0};
}

static void APIENTRY osvgpu_d3d12_create_rtv(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 *args, D3D12DDI_CPU_DESCRIPTOR_HANDLE dest)
{
    D3D12DDI_HRESOURCE *slot = (void *)dest.ptr;
    if (!slot) return;
    *slot = (D3D12DDI_HRESOURCE){0};
    if (!args || !osvgpu_d3d12_color_format(args->Format) ||
        args->ResourceDimension != D3D12DDI_RD_TEXTURE2D || args->Tex2D.MipSlice ||
        args->Tex2D.FirstArraySlice || args->Tex2D.PlaneSlice || args->Tex2D.ArraySize != 1)
        return;
    const struct osvgpu_d3d12_resource *r =
        osvgpu_d3d12_resource_from(osvgpu_d3d12_device_from(device), args->hDrvResource);
    if (r && r->type == D3D12DDI_RT_TEXTURE2D && r->format == args->Format)
        *slot = args->hDrvResource;
}

static void APIENTRY osvgpu_d3d12_set_targets(D3D12DDI_HCOMMANDLIST handle, UINT count,
    const D3D12DDI_CPU_DESCRIPTOR_HANDLE *targets, BOOL contiguous,
    const D3D12DDI_CPU_DESCRIPTOR_HANDLE *depth)
{
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(handle);
    if (!list || !list->recording) return;
    if (count > 2 || (count && (!targets || !targets->ptr)) ||
        (count == 2 && !contiguous && !targets[1].ptr)) {
        osvgpu_d3d12_fail_list(list, E_INVALIDARG);
        return;
    }
    list->second_target = (D3D12DDI_HRESOURCE){0};
    if (count == 2) {
        SIZE_T ptr = contiguous ? targets[0].ptr + 32 : targets[1].ptr;
        list->second_target = *(const D3D12DDI_HRESOURCE *)ptr;
    }
    list->depth_target = depth && depth->ptr ? *(const D3D12DDI_HRESOURCE *)depth->ptr : (D3D12DDI_HRESOURCE){0};
    list->render_target = count ? *(const D3D12DDI_HRESOURCE *)targets->ptr : (D3D12DDI_HRESOURCE){0};
}

static osvgpu_twod_surface osvgpu_d3d12_surface(const struct osvgpu_d3d12_resource *r)
{
    return (osvgpu_twod_surface){.gpu_va = r->backing->address + r->offset,
        .pitch = r->pitch, .width = r->width, .height = r->height,
        .rgba_order = r->format == DXGI_FORMAT_R8G8B8A8_UNORM, .tiled = !!(r->gpu_flags & OSVGPU_UMD_RESOURCE_TILED_MIPS), .backing_bytes = r->bytes};
}

static BOOL osvgpu_d3d12_target_ready(struct osvgpu_d3d12_list *list)
{
    return list && list->recording && SUCCEEDED(list->recording_error) &&
        !list->predication && !list->protected_session &&
        InterlockedCompareExchange(&list->device->copy, 0, 0) == OSVGPU_D3D12_COPY_BOUND;
}

static void APIENTRY osvgpu_d3d12_clear_rtv(D3D12DDI_HCOMMANDLIST handle,
    D3D12DDI_CPU_DESCRIPTOR_HANDLE view, const FLOAT color[4], UINT count, const D3D12DDI_RECT *rects)
{
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(handle);
    if (!list) return;
    if (!osvgpu_d3d12_target_ready(list) || !view.ptr || !color || (count && !rects))
        goto unsupported;
    const struct osvgpu_d3d12_resource *r =
        osvgpu_d3d12_resource_from(list->device, *(const D3D12DDI_HRESOURCE *)view.ptr);
    if (!r || r->type != D3D12DDI_RT_TEXTURE2D) goto unsupported;
    const osvgpu_twod_surface surface = osvgpu_d3d12_surface(r);
    UINT rgba[4];
    for (UINT c = 0; c < 4; ++c)
        rgba[c] = !(color[c] > 0) ? 0 : color[c] >= 1 ? 255 : (UINT)(color[c] * 255 + 0.5f);
    const UINT argb = (rgba[3] << 24) | (rgba[0] << 16) | (rgba[1] << 8) | rgba[2];
    const D3D12DDI_RECT full = {0, 0, (LONG)r->width, (LONG)r->height};
    if (!count) { count = 1; rects = &full; }
    for (UINT i = 0; i < count; ++i) {
        const D3D12DDI_RECT rect = rects[i];
        if (rect.left < 0 || rect.top < 0 || rect.right > full.right || rect.bottom > full.bottom)
            goto unsupported;
        if (rect.right <= rect.left || rect.bottom <= rect.top) continue;
        size_t used;
        if (!OSVGPU_ESCAPE_FORMAT_IS_RGBA8(r->format)) {
            UINT bits[4];
            INT32 bounds[4] = {rect.left, rect.top, rect.right, rect.bottom};
            memcpy(bits, color, sizeof(bits));
            if (osvgpu_encode_c997_tiled_color_clear_rect(surface.gpu_va, r->pitch, r->width,
                    r->height, r->bytes, osvgpu_d3d12_storage_format(r->format), bounds, bits,
                    list->words + list->count, OSVGPU_D3D12_LIST_DWORDS-list->count, &used))
                goto unsupported;
        } else if (osvgpu_encode_twod_rect(NULL, &surface, 0, 0, rect.left, rect.top,
                rect.right - rect.left, rect.bottom - rect.top, argb, list->words + list->count,
                OSVGPU_D3D12_LIST_DWORDS - list->count, &used) != OSVGPU_OK)
            goto unsupported;
        list->count += (UINT)used;
    }
    return;
unsupported:
    osvgpu_d3d12_unsupported_command(handle,
        offsetof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0062, pfnClearRenderTargetView));
}

/* The DDI describes the buffer footprint in physical or virtual texels.
 * This path supports the one-plane, single-mip RGBA8 allocation layout. */
static BOOL osvgpu_d3d12_footprint(D3D12DDIARG_PLACED_RESOURCE placement,
    osvgpu_twod_surface *surface, DXGI_FORMAT expected)
{
    if (!placement.pLayout) return FALSE;
    DXGI_FORMAT format;
    UINT depth;
    if (placement.Layout == D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED) {
        const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT *p = placement.pLayout;
        format = p->Format; depth = p->PhysicalDepth;
        surface->width = p->PhysicalWidth; surface->height = p->PhysicalHeight;
        surface->pitch = p->Pitch;
    } else if (placement.Layout == D3D12DDI_RL_PLACED_VIRTUAL_SUBRESOURCE_PITCHED) {
        const D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT *p = placement.pLayout;
        format = p->Format; depth = p->VirtualDepth;
        surface->width = p->VirtualWidth; surface->height = p->VirtualHeight;
        surface->pitch = p->Pitch;
    } else return FALSE;
    return format == expected && depth == 1 && surface->width &&
        surface->height && (UINT64)surface->width * 4 <= surface->pitch;
}

static void APIENTRY osvgpu_d3d12_copy_texture(D3D12DDI_HCOMMANDLIST handle,
    const D3D12DDIARG_BUFFER_PLACEMENT *dst, D3D12DDIARG_PLACED_RESOURCE dst_layout,
    UINT x, UINT y, UINT z, const D3D12DDIARG_BUFFER_PLACEMENT *src,
    D3D12DDIARG_PLACED_RESOURCE src_layout, const D3D12DDI_BOX *box)
{
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(handle);
    if (!list) return;
    if (!osvgpu_d3d12_target_ready(list) || !src || !dst || z)
        goto unsupported;
    const struct osvgpu_d3d12_resource *source =
        osvgpu_d3d12_resource_from(list->device, src->BaseAddress.UMD.hResource);
    if (!source) goto unsupported;
    const BOOL upload = source->type == D3D12DDI_RT_BUFFER;
    const D3D12DDIARG_BUFFER_PLACEMENT *tex = upload ? dst : src, *buf = upload ? src : dst;
    const D3D12DDIARG_PLACED_RESOURCE tl = upload ? dst_layout : src_layout;
    const struct osvgpu_d3d12_resource *r = osvgpu_d3d12_resource_from(list->device, tex->BaseAddress.UMD.hResource);
    struct osvgpu_d3d12_span span;
    if (!r || r->type != D3D12DDI_RT_TEXTURE2D || !osvgpu_d3d12_color_format(r->format) ||
         !osvgpu_d3d12_buffer_span(list->device, buf->BaseAddress.UMD.hResource, &span))
        goto unsupported;
    osvgpu_twod_surface texture = osvgpu_d3d12_surface(r), buffer = {.rgba_order = 1};
    struct osvgpu_mip_level level;
    UINT64 sub = tex->BaseAddress.UMD.Offset;
    if ((sub && tl.Layout != D3D12DDI_RL_SELECT_SUBRESOURCE) || !osvgpu_d3d12_mip(r, sub, &level))
        goto unsupported;
    texture.gpu_va += level.offset;
    texture.width = level.width; texture.height = level.height;
    texture.pitch = level.row_bytes; texture.backing_bytes = level.bytes;
    if (tl.Layout != D3D12DDI_RL_SELECT_SUBRESOURCE) {
        osvgpu_twod_surface expected = {0};
        if (!osvgpu_d3d12_footprint(tl, &expected, r->format) || expected.pitch != texture.pitch ||
            expected.width != texture.width || expected.height != texture.height)
            goto unsupported;
    }
    const UINT64 offset = buf->BaseAddress.UMD.Offset;
    const UINT lanes = r->format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 2 : 1;
    if (!osvgpu_d3d12_footprint(upload ? src_layout : dst_layout, &buffer, r->format) || offset > span.bytes ||
        (UINT64)(buffer.height - 1) * buffer.pitch + (UINT64)buffer.width * 4 * lanes > span.bytes - offset ||
        (UINT64)buffer.height * buffer.pitch > span.mapped - offset)
        goto unsupported;
    buffer.rgba_order = texture.rgba_order;
    buffer.gpu_va = span.address + offset;
    buffer.backing_bytes = (UINT)(span.mapped - offset);
    osvgpu_twod_surface from = upload ? buffer : texture, to = upload ? texture : buffer;
    UINT sx = 0, sy = 0, width = from.width, height = from.height;
    if (box) {
        if (box->Front || box->Back != 1 || box->Right < box->Left || box->Bottom < box->Top)
            goto unsupported;
        sx = box->Left; sy = box->Top;
        width = box->Right - sx; height = box->Bottom - sy;
        if (!width || !height) return;
    }
    if ((UINT64)sx + width > from.width || (UINT64)x + width > to.width ||
        from.width > UINT_MAX / lanes || to.width > UINT_MAX / lanes) goto unsupported;
    from.width *= lanes; to.width *= lanes; sx *= lanes; x *= lanes; width *= lanes;
    size_t used;
    if (osvgpu_encode_twod_rect(&from, &to, sx, sy, x, y, width, height, 0,
            list->words + list->count, OSVGPU_D3D12_LIST_DWORDS - list->count, &used) != OSVGPU_OK)
        goto unsupported;
    list->count += (UINT)used;
    return;
unsupported:
    osvgpu_d3d12_unsupported_command(handle,
        offsetof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0062, pfnCopyTextureRegion));
}

/* For software scheduling the runtime issues the present on the returned
 * context after executing this list. The display side uses the same primary
 * descriptor and allocation handle as a D3D11 flip. */
static void APIENTRY osvgpu_d3d12_present(D3D12DDI_HCOMMANDLIST command,
    D3D12DDI_HCOMMANDQUEUE queue_handle, const D3D12DDIARG_PRESENT_0001 *args,
    D3D12DDI_PRESENT_0051 *out, D3D12DDI_PRESENT_CONTEXTS_0051 *contexts,
    D3D12DDI_PRESENT_HWQUEUES_0051 *hardware)
{
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(command);
    struct osvgpu_d3d12_queue *queue = osvgpu_d3d12_queue_from(queue_handle);
    if (out) memset(out, 0, sizeof(*out));
    if (contexts) memset(contexts, 0, sizeof(*contexts));
    if (hardware) memset(hardware, 0, sizeof(*hardware));
    if (!list || FAILED(list->recording_error)) return;
    if (!list->recording || list->queue_class != D3D12DDI_COMMAND_QUEUE_FLAG_3D ||
        !queue || queue->device != list->device || !args || !out || !contexts ||
        (args->SurfacesToPresent && !args->phSurfacesToPresent)) {
        osvgpu_d3d12_fail_list(list, E_INVALIDARG);
        return;
    }
    if (list->predication || list->protected_session || !queue->context ||
        queue->queue_class != D3D12DDI_COMMAND_QUEUE_FLAG_3D || args->SurfacesToPresent != 1 ||
        args->phSurfacesToPresent[0].SubResourceIndex || args->DstSubResourceIndex ||
        (args->VidPnSourceID != 0 && args->VidPnSourceID != UINT_MAX))
        goto unsupported;
    const struct osvgpu_d3d12_resource *r = osvgpu_d3d12_resource_from(list->device,
        args->phSurfacesToPresent[0].hSurface);
    if (!r || !r->scanout) goto unsupported;
    const struct osvgpu_d3d12_resource *dst = osvgpu_d3d12_resource_from(list->device,
        args->hDstResource);
    if (args->hDstResource.pDrvPrivate && (!dst || !dst->scanout)) goto unsupported;
    const osvgpu_twod_surface src = osvgpu_d3d12_surface(r);
    const osvgpu_twod_surface primary = {.gpu_va = r->scanout->address,
        .pitch = (UINT)osvgpu_d3d12_align_bytes(r->width * 4, 256), .width = r->width,
        .height = r->height, .backing_bytes = r->scanout->mapped_bytes};
    size_t written = 0;
    if (r->scanout != r->backing &&
        (!osvgpu_d3d12_target_ready(list) ||
         osvgpu_encode_twod_rect(&src, &primary, 0, 0, 0, 0, r->width, r->height, 0,
             list->words + list->count, OSVGPU_D3D12_LIST_DWORDS - list->count, &written)))
        goto unsupported;
    list->count += (UINT)written;
    out->BroadcastSrcAllocation[0] = r->scanout->allocation;
    out->BroadcastDstAllocation[0] = dst ? dst->scanout->allocation : 0;
    out->AddedGpuWork = written != 0;
    out->BackBufferMultiplicity = 1;
    contexts->hContext = queue->context;
    return;
unsupported:
    osvgpu_d3d12_unsupported_command(command, offsetof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0062, pfnPresent));
}
