/* Pipeline state retained for command construction. No draw is implied by a
 * successful state update; the eventual draw path must validate all bindings. */
#define OSVGPU_LAYOUT_MAGIC 0x4c47564fu
struct osvgpu_umd_layout {
    UINT magic;
    osvgpu_umd_device *device;
    UINT count;
    D3D10DDIARG_INPUT_ELEMENT_DESC elements[32];
};
static SIZE_T APIENTRY osvgpu_calc_layout(D3D10DDI_HDEVICE handle,
    CONST D3D10DDIARG_CREATEELEMENTLAYOUT *args)
{
    if (!osvgpu_device_from_handle(handle) || !args || args->NumElements > 32 ||
        (args->NumElements && !args->pVertexElements)) return OSVGPU_REFUSED_SIZE;
    for (UINT i = 0; i < args->NumElements; ++i) {
        const D3D10DDIARG_INPUT_ELEMENT_DESC *e = &args->pVertexElements[i];
        if (e->InputSlot >= 32 || e->InputRegister >= 32 ||
            (e->InputSlotClass != D3D10_DDI_INPUT_PER_VERTEX_DATA &&
             e->InputSlotClass != D3D10_DDI_INPUT_PER_INSTANCE_DATA) ||
            e->Format == DXGI_FORMAT_UNKNOWN) return OSVGPU_REFUSED_SIZE;
    }
    return sizeof(osvgpu_umd_layout);
}
static void APIENTRY osvgpu_create_layout(D3D10DDI_HDEVICE handle,
    CONST D3D10DDIARG_CREATEELEMENTLAYOUT *args, D3D10DDI_HELEMENTLAYOUT layout,
    D3D10DDI_HRTELEMENTLAYOUT runtime)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    osvgpu_umd_layout *state = layout.pDrvPrivate;
    (void)runtime;
    if (!state || osvgpu_calc_layout(handle,args) == (SIZE_T)-1) {
        osvgpu_shader_error(device); return;
    }
    memset(state,0,sizeof(*state)); state->magic = OSVGPU_LAYOUT_MAGIC;
    state->device = device; state->count = args->NumElements;
    if (state->count) memcpy(state->elements,args->pVertexElements,state->count*sizeof(state->elements[0]));
}
static void APIENTRY osvgpu_bind_layout(D3D10DDI_HDEVICE handle,D3D10DDI_HELEMENTLAYOUT layout)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    osvgpu_umd_layout *state = layout.pDrvPrivate;
    if (!device) return;
    if (state && (state->magic != OSVGPU_LAYOUT_MAGIC || state->device != device)) {
        osvgpu_shader_error(device); return;
    }
    device->input_layout = state;
}
static void APIENTRY osvgpu_destroy_layout(D3D10DDI_HDEVICE handle,D3D10DDI_HELEMENTLAYOUT layout)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    osvgpu_umd_layout *state = layout.pDrvPrivate;
    if (!device || !state || state->magic != OSVGPU_LAYOUT_MAGIC || state->device != device) return;
    if (device->input_layout == state) device->input_layout = NULL;
    memset(state,0,sizeof(*state));
}
static void APIENTRY osvgpu_vertex_buffers(D3D10DDI_HDEVICE handle,UINT first,UINT count,
    CONST D3D10DDI_HRESOURCE *buffers,CONST UINT *strides,CONST UINT *offsets)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    osvgpu_umd_resource *resolved[32];
    if (!device) return;
    if (first > 32 || count > 32-first || (count && (!buffers || !strides || !offsets))) {
        osvgpu_shader_error(device); return;
    }
    for (UINT i=0;i<count;++i) {
        resolved[i] = osvgpu_resource_from_handle(buffers[i]);
        if ((buffers[i].pDrvPrivate && !resolved[i]) || (resolved[i] &&
            (resolved[i]->device != device || !resolved[i]->allocated ||
             resolved[i]->desc.flags != OSVGPU_UMD_RESOURCE_BUFFER ||
             !(resolved[i]->bind_flags & D3D10_DDI_BIND_VERTEX_BUFFER) ||
             offsets[i] > resolved[i]->desc.width || strides[i] > 2048))) {
            osvgpu_shader_error(device); return;
        }
    }
    for (UINT i=0;i<count;++i) {
        device->vertex_buffers[first+i] = resolved[i];
        device->vertex_strides[first+i] = resolved[i] ? strides[i] : 0;
        device->vertex_offsets[first+i] = resolved[i] ? offsets[i] : 0;
    }
}
static void APIENTRY osvgpu_index_buffer(D3D10DDI_HDEVICE handle,
    D3D10DDI_HRESOURCE buffer, DXGI_FORMAT format, UINT offset)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    osvgpu_umd_resource *resource = osvgpu_resource_from_handle(buffer);
    if (!device) return;
    UINT element_bytes = format == DXGI_FORMAT_R16_UINT ? 2u :
        format == DXGI_FORMAT_R32_UINT ? 4u : 0u;
    if ((buffer.pDrvPrivate && !resource) || (resource &&
        (resource->device != device || !resource->allocated ||
         resource->desc.flags != OSVGPU_UMD_RESOURCE_BUFFER ||
         !(resource->bind_flags & D3D10_DDI_BIND_INDEX_BUFFER) ||
         !element_bytes || offset % element_bytes || offset > resource->desc.width))) {
        osvgpu_shader_error(device);
        return;
    }
    device->index_buffer = resource;
    device->index_format = resource ? format : DXGI_FORMAT_UNKNOWN;
    device->index_offset = resource ? offset : 0;
}
static void APIENTRY osvgpu_topology(D3D10DDI_HDEVICE handle,D3D10_DDI_PRIMITIVE_TOPOLOGY topology)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (device) device->topology = topology;
}
static BOOL osvgpu_finite(FLOAT value)
{
    UINT bits; memcpy(&bits,&value,sizeof(bits));
    return (bits & 0x7f800000u) != 0x7f800000u;
}
static void APIENTRY osvgpu_viewports(D3D10DDI_HDEVICE handle,UINT count,UINT clear,
    CONST D3D10_DDI_VIEWPORT *viewports)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device) return;
    if (count > 16 || clear > 16-count || (count && !viewports)) {
        osvgpu_shader_error(device); return;
    }
    for (UINT i=0;i<count;++i) {
        const D3D10_DDI_VIEWPORT *v=&viewports[i];
        if (!osvgpu_finite(v->TopLeftX) || !osvgpu_finite(v->TopLeftY) ||
            !osvgpu_finite(v->Width) || !osvgpu_finite(v->Height) ||
            !osvgpu_finite(v->MinDepth) || !osvgpu_finite(v->MaxDepth) ||
            v->Width < 0 || v->Height < 0 || v->MinDepth < 0 ||
            v->MaxDepth > 1 || v->MinDepth > v->MaxDepth) {
            osvgpu_shader_error(device); return;
        }
    }
    if (count) memcpy(device->viewports,viewports,count*sizeof(*viewports));
    if (clear) memset(device->viewports+count,0,clear*sizeof(*viewports));
    device->viewport_count = count;
}
static void APIENTRY osvgpu_scissors(D3D10DDI_HDEVICE handle,UINT count,UINT clear,
    CONST D3D10_DDI_RECT *rects)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device) return;
    if (count > 16 || clear > 16-count || (count && !rects)) {
        osvgpu_shader_error(device); return;
    }
    if (count) memcpy(device->scissors,rects,count*sizeof(*rects));
    if (clear) memset(device->scissors+count,0,clear*sizeof(*rects));
    device->scissor_count = count;
}

static void osvgpu_set_cbufs(D3D10DDI_HDEVICE handle,UINT stage,UINT first,UINT count,
    CONST D3D10DDI_HRESOURCE *buffers)
{
    osvgpu_umd_device *device=osvgpu_device_from_handle(handle);
    osvgpu_umd_resource *resolved[OSVGPU_DRAW_CBUF_SLOTS];
    if(!device)return;
    if(stage>=ARRAYSIZE(device->constant_buffers) || first>OSVGPU_DRAW_CBUF_SLOTS || count>OSVGPU_DRAW_CBUF_SLOTS-first ||
        (count && !buffers)){osvgpu_shader_error(device);return;}
    for(UINT i=0;i<count;i++){
        resolved[i]=osvgpu_resource_from_handle(buffers[i]);
        osvgpu_umd_resource *r=resolved[i];
        if((buffers[i].pDrvPrivate && !r) || (r && (r->device!=device || !r->allocated ||
            r->desc.flags!=OSVGPU_UMD_RESOURCE_BUFFER ||
            !(r->bind_flags&D3D10_DDI_BIND_CONSTANT_BUFFER) || !r->desc.width ||
            r->desc.width>65536 || r->desc.width%16))){osvgpu_shader_error(device);return;}
    }
    for(UINT i=0;i<count;i++)device->constant_buffers[stage][first+i]=resolved[i];
}
static void APIENTRY osvgpu_vs_cbufs(D3D10DDI_HDEVICE h,UINT first,UINT count,CONST D3D10DDI_HRESOURCE *buffers)
{osvgpu_set_cbufs(h,0,first,count,buffers);}
static void APIENTRY osvgpu_ps_cbufs(D3D10DDI_HDEVICE h,UINT first,UINT count,CONST D3D10DDI_HRESOURCE *buffers)
{osvgpu_set_cbufs(h,1,first,count,buffers);}
static void APIENTRY osvgpu_gs_cbufs(D3D10DDI_HDEVICE h,UINT first,UINT count,CONST D3D10DDI_HRESOURCE *buffers)
{osvgpu_set_cbufs(h,2,first,count,buffers);}

#if OSVGPU_INTERNAL_D3D11_DDI
static void APIENTRY osvgpu_cs_cbufs(D3D10DDI_HDEVICE h, UINT first, UINT count,
    CONST D3D10DDI_HRESOURCE *buffers)
{
    osvgpu_set_cbufs(h, OSVGPU_SHADER_COMPUTE, first, count, buffers);
}
static void APIENTRY osvgpu_hs_cbufs(D3D10DDI_HDEVICE h, UINT first, UINT count,
    CONST D3D10DDI_HRESOURCE *buffers)
{
    osvgpu_set_cbufs(h, OSVGPU_UMD_STAGE_HULL, first, count, buffers);
}

static void APIENTRY osvgpu_ds_cbufs(D3D10DDI_HDEVICE h, UINT first, UINT count,
    CONST D3D10DDI_HRESOURCE *buffers)
{
    osvgpu_set_cbufs(h, OSVGPU_UMD_STAGE_DOMAIN, first, count, buffers);
}
#endif

/* Publish all validated bindings together. An explicit offset restarts capture. */
static void APIENTRY osvgpu_so_targets(D3D10DDI_HDEVICE handle,UINT count,
    UINT clear,CONST D3D10DDI_HRESOURCE *buffers,CONST UINT *offsets)
{
    osvgpu_umd_device *device=osvgpu_device_from_handle(handle);
    osvgpu_umd_resource *resolved[4]={0};UINT positions[4]={0};
    if(!device)return;
    if(count>4 || clear>4-count || (count && (!buffers || !offsets))){
        osvgpu_shader_error(device);return;
    }
    for(UINT i=0;i<count;i++){
        osvgpu_umd_resource *r=osvgpu_resource_from_handle(buffers[i]);
        if((buffers[i].pDrvPrivate && !r) || (r && (r->device!=device ||
            !r->allocated || r->desc.flags!=OSVGPU_UMD_RESOURCE_BUFFER ||
            !(r->bind_flags&D3D10_DDI_BIND_STREAM_OUTPUT) ||
            (offsets[i]!=UINT_MAX && (offsets[i]%4 || offsets[i]>r->desc.width))))){
            osvgpu_shader_error(device);return;
        }
#if OSVGPU_INTERNAL_STREAM_OUTPUT
        for (UINT j = 0; r && j < i; ++j) {
            if (resolved[j] == r) {
                osvgpu_shader_error(device);
                return;
            }
        }
#endif
        resolved[i]=r;positions[i]=r?offsets[i]:0;
    }
    for (UINT i = 0; i < count; ++i)
        if (resolved[i] && positions[i] != UINT_MAX) {
            resolved[i]->so_end = positions[i];
            resolved[i]->so_vertices = 0;
        }
#if OSVGPU_INTERNAL_STREAM_OUTPUT
    for (UINT i = 0; i < count; ++i)
        if (resolved[i] && offsets[i] != UINT_MAX) resolved[i]->so_filled = offsets[i];
#endif
    memcpy(device->stream_outputs,resolved,sizeof(resolved));
    memcpy(device->stream_output_offsets,positions,sizeof(positions));
}

static void APIENTRY osvgpu_set_predication(D3D10DDI_HDEVICE handle,
    D3D10DDI_HQUERY query, BOOL value)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device) return;
    if (!query.pDrvPrivate) {
        device->predicate_skip = FALSE;
        return;
    }
    const osvgpu_umd_event_query *event = query.pDrvPrivate;
    if (event->owner != device || (event->type != D3D10DDI_QUERY_OCCLUSIONPREDICATE && !osvgpu_query_is_overflow(event->type)) || event->failed || !event->completion) {
        osvgpu_report_query_status(device, D3DDDIERR_DEVICEREMOVED);
        return;
    }
    /* Every counted draw preceding End has already been read under a lock.
     * The latched BOOL is therefore available even while GetData is pending. */
    device->predicate_skip = (event->samples != 0) == (value != FALSE);
}

static void APIENTRY osvgpu_set_text_filter_size(D3D10DDI_HDEVICE handle, UINT width, UINT height)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device) return;
    device->text_filter_width = max(1u, min(width, 7u));
    device->text_filter_height = max(1u, min(height, 7u));
}

/* Validate the entire update before publishing any stage binding. */
static void osvgpu_bind_resources(D3D10DDI_HDEVICE handle,UINT stage,
    UINT first,UINT count,CONST D3D10DDI_HSHADERRESOURCEVIEW *views)
{
    osvgpu_umd_device *d=osvgpu_device_from_handle(handle);
    osvgpu_umd_srv *resolved[128];
    if(!d)return;
    if(stage>=ARRAYSIZE(d->shader_resources) || first>128 || count>128-first || (count && !views)){
        osvgpu_shader_error(d);return;
    }
    for(UINT i=0;i<count;i++){
        resolved[i]=NULL;
        if(!views[i].pDrvPrivate)continue;
        for(osvgpu_umd_srv *v=d->srv_list;v;v=v->next)
            if(v==views[i].pDrvPrivate){resolved[i]=v;break;}
        if(!resolved[i] || !resolved[i]->resource ||
           !resolved[i]->resource->allocated){osvgpu_shader_error(d);return;}
    }
    for(UINT i=0;i<count;i++)d->shader_resources[stage][first+i]=resolved[i];
}
static void APIENTRY osvgpu_set_resources(D3D10DDI_HDEVICE h,UINT f,UINT n,CONST D3D10DDI_HSHADERRESOURCEVIEW *v)
{osvgpu_bind_resources(h,1,f,n,v);}
static void APIENTRY osvgpu_vs_resources(D3D10DDI_HDEVICE h,UINT f,UINT n,CONST D3D10DDI_HSHADERRESOURCEVIEW *v)
{osvgpu_bind_resources(h,0,f,n,v);}
static void APIENTRY osvgpu_gs_resources(D3D10DDI_HDEVICE h,UINT f,UINT n,CONST D3D10DDI_HSHADERRESOURCEVIEW *v)
{osvgpu_bind_resources(h,2,f,n,v);}

#if OSVGPU_INTERNAL_D3D11_DDI
static void APIENTRY osvgpu_cs_resources(D3D10DDI_HDEVICE h, UINT first, UINT count,
    CONST D3D10DDI_HSHADERRESOURCEVIEW *views)
{
    osvgpu_bind_resources(h, OSVGPU_SHADER_COMPUTE, first, count, views);
}
static void APIENTRY osvgpu_hs_resources(D3D10DDI_HDEVICE h, UINT first, UINT count,
    CONST D3D10DDI_HSHADERRESOURCEVIEW *views)
{
    osvgpu_bind_resources(h, OSVGPU_UMD_STAGE_HULL, first, count, views);
}

static void APIENTRY osvgpu_ds_resources(D3D10DDI_HDEVICE h, UINT first, UINT count,
    CONST D3D10DDI_HSHADERRESOURCEVIEW *views)
{
    osvgpu_bind_resources(h, OSVGPU_UMD_STAGE_DOMAIN, first, count, views);
}
#endif

/* Size valid array views even when Create must report unsupported. */
static HRESULT osvgpu_array_srv_status(const osvgpu_umd_resource *r,
    CONST D3D10DDIARG_CREATESHADERRESOURCEVIEW *a)
{
    UINT layers = r->linear_array_size, mips = r->linear_mip_count;
    if (r->desc.flags & OSVGPU_UMD_RESOURCE_TILED_ARRAY) {
        layers = osvgpu_umd_layer_count(r->desc.flags);
        mips = osvgpu_umd_mip_count(r->desc.flags);
    }
    if (a->ResourceDimension != D3D10DDIRESOURCE_TEXTURE2D ||
        !(r->bind_flags & D3D10_DDI_BIND_SHADER_RESOURCE) ||
        !osvgpu_color_view_compatible(r, a->Format, FALSE) ||
        !a->Tex2D.ArraySize || a->Tex2D.FirstArraySlice >= layers ||
        a->Tex2D.ArraySize > layers - a->Tex2D.FirstArraySlice ||
        !a->Tex2D.MipLevels || a->Tex2D.MostDetailedMip >= mips ||
        a->Tex2D.MipLevels > mips - a->Tex2D.MostDetailedMip)
        return E_INVALIDARG;
    if (!(r->desc.flags & OSVGPU_UMD_RESOURCE_TILED_ARRAY) ||
        !osvgpu_array_sample_capable(r->device))
        return DXGI_ERROR_UNSUPPORTED;
    struct osvgpu_mip_layout layout;
    return (a->Format == DXGI_FORMAT_R8G8B8A8_UNORM ||
        (a->Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB &&
         osvgpu_bgra_srgb_array_capable(r->device)) ||
        (a->Format == DXGI_FORMAT_R32G32_FLOAT &&
         (r->device->adapter->adapter_info.features & OSVGPU_UMD_FEATURE_RG32_ARRAY_STORAGE))) &&
        !osvgpu_array_layout_from_resource(&r->desc, &layout) ?
        S_OK : DXGI_ERROR_UNSUPPORTED;
}

static BOOL osvgpu_bc3_srv_supported(const osvgpu_umd_resource *r,
    DXGI_FORMAT format, UINT first_mip, UINT mip_count, UINT first_layer, UINT layer_count)
{
    struct osvgpu_mip_layout layout;
    if (r->bind_flags != D3D10_DDI_BIND_SHADER_RESOURCE ||
        r->desc.format != (UINT)format || first_layer || layer_count != 1)
        return FALSE;
#if OSVGPU_INTERNAL_BC3_SRGB_SRV
    if (format == DXGI_FORMAT_BC3_UNORM_SRGB)
        return r->device->adapter &&
            (r->device->adapter->adapter_info.features & OSVGPU_UMD_FEATURE_BC3_SRGB_STORAGE) &&
            !first_mip && mip_count == 1 &&
            r->desc.flags == (OSVGPU_UMD_RESOURCE_LINEAR_BC3 |
                             (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT)) &&
            !osvgpu_bc_layout_from_resource(&r->desc, &layout);
#endif
    if (format != DXGI_FORMAT_BC3_UNORM)
        return FALSE;
    if (r->desc.flags & OSVGPU_UMD_RESOURCE_TILED_BC3)
        return osvgpu_bc3_mip_sample_capable(r->device) &&
            !osvgpu_bc3_layout_from_resource(&r->desc, &layout) &&
            mip_count && first_mip < layout.count && mip_count <= layout.count - first_mip;
    return osvgpu_bc3_sample_capable(r->device) && !first_mip && mip_count == 1 &&
        r->desc.flags == (OSVGPU_UMD_RESOURCE_LINEAR_BC3 |
                         (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT)) &&
        !osvgpu_bc3_layout_from_resource(&r->desc, &layout);
}

static BOOL osvgpu_bc1_srgb_srv_supported(const osvgpu_umd_resource *r,
    DXGI_FORMAT format, UINT first_mip, UINT mip_count, UINT first_layer, UINT layer_count)
{
    struct osvgpu_mip_layout layout;
    if (!osvgpu_bc1_srgb_sample_capable(r->device) ||
        r->bind_flags != D3D10_DDI_BIND_SHADER_RESOURCE ||
        (format != DXGI_FORMAT_BC1_UNORM_SRGB && format != DXGI_FORMAT_BC1_UNORM) ||
        r->desc.format != (UINT)format ||
        first_layer || layer_count != 1 ||
        osvgpu_bc_layout_from_resource(&r->desc, &layout))
        return FALSE;
    if (layout.count == 1)
        return !first_mip && mip_count == 1;
    const BOOL tiled = (r->desc.flags & OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB) != 0;
    return (tiled ? osvgpu_bc1_mip_sample_capable(r->device) :
                    OSVGPU_INTERNAL_BC1_SRGB_MIP_SRV) &&
        mip_count && first_mip < layout.count && mip_count <= layout.count - first_mip;
}

/* Intrusive ownership keeps unbound views safe across resource destruction. */
static SIZE_T osvgpu_calc_srv_impl(D3D10DDI_HDEVICE h,
    CONST D3D10DDIARG_CREATESHADERRESOURCEVIEW *a, BOOL require_array_backing)
{
    osvgpu_umd_device *d=osvgpu_device_from_handle(h);
    if(!d || !a)return OSVGPU_REFUSED_SIZE;
    osvgpu_umd_resource *r=osvgpu_resource_from_handle(a->hDrvResource);
    if(!r || r->device!=d || !r->allocated ||
       !(r->bind_flags&D3D10_DDI_BIND_SHADER_RESOURCE))return OSVGPU_REFUSED_SIZE;
#if OSVGPU_INTERNAL_PLANE_VIEWS
    if (r->plane_storage && osvgpu_planar(r->format)) {
        struct osvgpu_plane_span plane;
        return a->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D &&
            !a->Tex2D.MostDetailedMip && a->Tex2D.MipLevels == 1 &&
            !a->Tex2D.FirstArraySlice && a->Tex2D.ArraySize == 1 &&
            osvgpu_plane_span(r->format, a->Format, r->desc.width, r->desc.height, &plane) &&
            r->desc.pitch == plane.pitch && r->desc.allocation_bytes == plane.total ?
            sizeof(osvgpu_umd_srv) : OSVGPU_REFUSED_SIZE;
    }
#endif
    if (r->texture_1d)
        return a->ResourceDimension == D3D10DDIRESOURCE_TEXTURE1D &&
            osvgpu_color_view_compatible(r, a->Format, FALSE) &&
            !a->Tex1D.MostDetailedMip && a->Tex1D.MipLevels == 1 &&
            !a->Tex1D.FirstArraySlice && a->Tex1D.ArraySize == 1 ?
            sizeof(osvgpu_umd_srv) : OSVGPU_REFUSED_SIZE;
    if (r->desc.flags & OSVGPU_UMD_RESOURCE_TILED_BC) {
        const UINT levels = osvgpu_umd_mip_count(r->desc.flags);
        return a->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D &&
            a->Format == r->desc.format && !a->Tex2D.FirstArraySlice && a->Tex2D.ArraySize == 1 &&
            a->Tex2D.MipLevels && a->Tex2D.MostDetailedMip < levels &&
            a->Tex2D.MipLevels <= levels - a->Tex2D.MostDetailedMip ?
            sizeof(osvgpu_umd_srv) : OSVGPU_REFUSED_SIZE;
    }
    if (r->desc.flags & (OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB | OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB))
        return a->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D &&
            osvgpu_bc1_srgb_srv_supported(r, a->Format, a->Tex2D.MostDetailedMip,
                a->Tex2D.MipLevels, a->Tex2D.FirstArraySlice, a->Tex2D.ArraySize) ?
            sizeof(osvgpu_umd_srv) : OSVGPU_REFUSED_SIZE;
    if (r->desc.flags & (OSVGPU_UMD_RESOURCE_LINEAR_BC3 | OSVGPU_UMD_RESOURCE_TILED_BC3))
        return a->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D &&
            osvgpu_bc3_srv_supported(r, a->Format, a->Tex2D.MostDetailedMip,
                a->Tex2D.MipLevels, a->Tex2D.FirstArraySlice, a->Tex2D.ArraySize) ?
            sizeof(osvgpu_umd_srv) : OSVGPU_REFUSED_SIZE;
    if ((r->desc.flags & OSVGPU_UMD_RESOURCE_TILED_ARRAY) &&
        (r->desc.format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT ||
         a->ResourceDimension == D3D10DDIRESOURCE_TEXTURECUBE)) {
        const BOOL rgba8 = r->desc.format == DXGI_FORMAT_R8G8B8A8_UNORM;
        struct osvgpu_mip_layout layout;
        return a->ResourceDimension == D3D10DDIRESOURCE_TEXTURECUBE &&
            a->Format == r->desc.format && (rgba8 || a->Format == DXGI_FORMAT_R16G16B16A16_FLOAT) &&
            r->desc.width == r->desc.height && osvgpu_umd_layer_count(r->desc.flags) == 6 &&
            r->bind_flags == D3D10_DDI_BIND_SHADER_RESOURCE &&
            d->adapter &&
            (d->adapter->adapter_info.features & (rgba8 ? OSVGPU_UMD_FEATURE_TILED_ARRAY : OSVGPU_UMD_FEATURE_FP16_CUBE_STORAGE)) &&
            !osvgpu_array_layout_from_resource(&r->desc, &layout) &&
            a->TexCube.MipLevels && a->TexCube.MostDetailedMip < layout.count &&
            a->TexCube.MipLevels <= layout.count - a->TexCube.MostDetailedMip ?
            sizeof(osvgpu_umd_srv) : OSVGPU_REFUSED_SIZE;
    }
    if (r->linear_mip_count || (r->desc.flags & OSVGPU_UMD_RESOURCE_TILED_ARRAY)) {
        HRESULT status = osvgpu_array_srv_status(r, a);
        return (require_array_backing ? SUCCEEDED(status) : status != E_INVALIDARG) ?
            sizeof(osvgpu_umd_srv) : OSVGPU_REFUSED_SIZE;
    }
    if(r->desc.flags==OSVGPU_UMD_RESOURCE_BUFFER){
        if(a->ResourceDimension!=D3D10DDIRESOURCE_BUFFER)return OSVGPU_REFUSED_SIZE;
        UINT element_bytes=osvgpu_buffer_format_bytes(a->Format);
        UINT64 end=((UINT64)a->Buffer.FirstElement+a->Buffer.NumElements)*element_bytes;
        if(!element_bytes || !a->Buffer.NumElements ||
           end>r->desc.width || end>r->desc.allocation_bytes)return OSVGPU_REFUSED_SIZE;
        return sizeof(osvgpu_umd_srv);
    }
    /* The depth view of a typeless depth buffer: only that buffer has both
     * depth storage and the shader-resource flag. */
    if(r->desc.flags==OSVGPU_UMD_RESOURCE_DEPTH &&
       r->desc.format==DXGI_FORMAT_D24_UNORM_S8_UINT)
        return a->ResourceDimension==D3D10DDIRESOURCE_TEXTURE2D &&
            a->Format==DXGI_FORMAT_R24_UNORM_X8_TYPELESS &&
            !a->Tex2D.MostDetailedMip && a->Tex2D.MipLevels==1 &&
            !a->Tex2D.FirstArraySlice && a->Tex2D.ArraySize==1 ?
            sizeof(osvgpu_umd_srv) : OSVGPU_REFUSED_SIZE;
    if(a->ResourceDimension!=D3D10DDIRESOURCE_TEXTURE2D ||
       !osvgpu_color_view_compatible(r,a->Format,FALSE) ||
       a->Tex2D.FirstArraySlice || a->Tex2D.ArraySize!=1)
        return OSVGPU_REFUSED_SIZE;
    UINT levels=1;
    if(r->desc.flags & OSVGPU_UMD_RESOURCE_TILED_MIPS) {
        struct osvgpu_mip_layout layout;
        if(osvgpu_mip_layout_from_resource(r->desc.format,r->desc.width,r->desc.height,
            r->desc.pitch,r->desc.allocation_bytes,r->desc.flags,&layout))return OSVGPU_REFUSED_SIZE;
        levels=layout.count;
    } else if(r->desc.flags) return OSVGPU_REFUSED_SIZE;
    if(!a->Tex2D.MipLevels || a->Tex2D.MostDetailedMip>=levels ||
       a->Tex2D.MipLevels>levels-a->Tex2D.MostDetailedMip)return OSVGPU_REFUSED_SIZE;
    return sizeof(osvgpu_umd_srv);
}
/* Failure-only scalar diagnostics: no callback or validation changes. */
static SIZE_T APIENTRY osvgpu_calc_srv(D3D10DDI_HDEVICE h,
    CONST D3D10DDIARG_CREATESHADERRESOURCEVIEW *a)
{
    SIZE_T size=osvgpu_calc_srv_impl(h,a,FALSE);
#if OSVGPU_DDI_TRACE
    /* resource format, view format, dimension, first mip, mip count (2D
     * only), accepted */
    if(a){
        const osvgpu_umd_resource *seen=osvgpu_resource_from_handle(a->hDrvResource);
        const BOOL flat=a->ResourceDimension==D3D10DDIRESOURCE_TEXTURE2D;
        const UINT words[]={seen?seen->format:0,a->Format,a->ResourceDimension,
            flat?a->Tex2D.MostDetailedMip:0,flat?a->Tex2D.MipLevels:0,size!=(SIZE_T)-1};
        osvgpu_trace_words("SrvAsk",words,ARRAYSIZE(words));
    }
    if(size==(SIZE_T)-1 && a){
        osvgpu_trace_status("Rejected SRV dimension",a->ResourceDimension);
        osvgpu_trace_status("Rejected SRV format",a->Format);
        if(a->ResourceDimension==D3D10DDIRESOURCE_TEXTURE2D){
            osvgpu_trace_status("Rejected SRV first mip",a->Tex2D.MostDetailedMip);
            osvgpu_trace_status("Rejected SRV mip count",a->Tex2D.MipLevels);
            osvgpu_trace_status("Rejected SRV first slice",a->Tex2D.FirstArraySlice);
            osvgpu_trace_status("Rejected SRV array size",a->Tex2D.ArraySize);
        }else if(a->ResourceDimension==D3D10DDIRESOURCE_BUFFER){
            osvgpu_trace_status("Rejected SRV first element",a->Buffer.FirstElement);
            osvgpu_trace_status("Rejected SRV element count",a->Buffer.NumElements);
        }
        osvgpu_umd_resource *r=osvgpu_resource_from_handle(a->hDrvResource);
        if(r){
            osvgpu_trace_status("Rejected SRV resource bind",r->bind_flags);
            osvgpu_trace_status("Rejected SRV resource flags",r->desc.flags);
            osvgpu_trace_status("Rejected SRV resource format",r->desc.format);
            osvgpu_trace_status("Rejected SRV resource width",r->desc.width);
            osvgpu_trace_status("Rejected SRV resource height",r->desc.height);
            osvgpu_trace_status("Rejected SRV resource allocated",r->allocated);
        }
    }
#endif
    return size;
}
static void APIENTRY osvgpu_create_srv(D3D10DDI_HDEVICE h,
    CONST D3D10DDIARG_CREATESHADERRESOURCEVIEW *a,D3D10DDI_HSHADERRESOURCEVIEW handle,
    D3D10DDI_HRTSHADERRESOURCEVIEW runtime)
{
    osvgpu_umd_device *d=osvgpu_device_from_handle(h);
    osvgpu_umd_srv *v=handle.pDrvPrivate;(void)runtime;
    if(!d)return;
    osvgpu_umd_resource *r = a ? osvgpu_resource_from_handle(a->hDrvResource) : NULL;
    if (r && r->device == d && r->allocated && a->ResourceDimension != D3D10DDIRESOURCE_TEXTURECUBE &&
        !((r->desc.flags & OSVGPU_UMD_RESOURCE_TILED_ARRAY) &&
          r->desc.format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT) &&
        !(r->desc.flags & OSVGPU_UMD_RESOURCE_BC_MASK) &&
        (r->linear_mip_count || (r->desc.flags & OSVGPU_UMD_RESOURCE_TILED_ARRAY))) {
        HRESULT status = osvgpu_array_srv_status(r, a);
        /* RG32F and BGRA sRGB array views have no sampling contract. */
        if (SUCCEEDED(status) && r->desc.format != OSVGPU_DXGI_FORMAT_RG32_FLOAT &&
            r->desc.format != OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM) {
            HRESULT compiler = osvgpu_load_compiler(d);
            if (compiler == E_OUTOFMEMORY)
                status = compiler;
            else if (FAILED(compiler) || !d->compile_array)
                status = DXGI_ERROR_UNSUPPORTED;
        }
        if (FAILED(status)) {
            osvgpu_shader_error_at(d, status, __FILE__, __LINE__);
            return;
        }
    }
    if(!v || osvgpu_calc_srv(h,a)==(SIZE_T)-1){osvgpu_shader_error(d);return;}
    memset(v,0,sizeof(*v));v->device=d;
    v->resource=osvgpu_resource_from_handle(a->hDrvResource);v->format=a->Format;
    v->dimension = a->ResourceDimension;
    if(a->ResourceDimension==D3D10DDIRESOURCE_BUFFER){
        v->first_element=a->Buffer.FirstElement;v->element_count=a->Buffer.NumElements;
    } else if (a->ResourceDimension == D3D10DDIRESOURCE_TEXTURE1D) {
        v->first_mip = a->Tex1D.MostDetailedMip;
        v->mip_count = a->Tex1D.MipLevels;
        v->first_layer = a->Tex1D.FirstArraySlice;
        v->layer_count = a->Tex1D.ArraySize;
    } else if (a->ResourceDimension == D3D10DDIRESOURCE_TEXTURECUBE) {
        v->first_mip = a->TexCube.MostDetailedMip;
        v->mip_count = a->TexCube.MipLevels;
        v->layer_count = 6;
    } else {
        v->first_mip=a->Tex2D.MostDetailedMip;v->mip_count=a->Tex2D.MipLevels;
        v->first_layer=a->Tex2D.FirstArraySlice;v->layer_count=a->Tex2D.ArraySize;
    }
    v->next=d->srv_list;d->srv_list=v;
}
/* Project only the active 11.0 union member onto the supported 10.x layouts. */
static BOOL osvgpu_translate_srv_11(const D3D11DDIARG_CREATESHADERRESOURCEVIEW *src,
    D3D10DDIARG_CREATESHADERRESOURCEVIEW *dst)
{
    if (!src)
        return FALSE;
    *dst = (D3D10DDIARG_CREATESHADERRESOURCEVIEW){
        .hDrvResource = src->hDrvResource,
        .Format = src->Format,
        .ResourceDimension = src->ResourceDimension,
    };
    switch (src->ResourceDimension) {
    case D3D10DDIRESOURCE_BUFFER:
        dst->Buffer = src->Buffer;
        return TRUE;
    case D3D10DDIRESOURCE_TEXTURE1D:
        dst->Tex1D = src->Tex1D;
        return TRUE;
    case D3D10DDIRESOURCE_TEXTURE2D:
        dst->Tex2D = src->Tex2D;
        return TRUE;
    case D3D10DDIRESOURCE_TEXTURECUBE:
        if (src->TexCube.First2DArrayFace || src->TexCube.NumCubes != 1)
            return FALSE;
        dst->TexCube.MostDetailedMip = src->TexCube.MostDetailedMip;
        dst->TexCube.MipLevels = src->TexCube.MipLevels;
        return TRUE;
    default:
        return FALSE;
    }
}

static SIZE_T APIENTRY osvgpu_calc_srv_11(D3D10DDI_HDEVICE handle,
    const D3D11DDIARG_CREATESHADERRESOURCEVIEW *args)
{
    D3D10DDIARG_CREATESHADERRESOURCEVIEW desc;
    return osvgpu_translate_srv_11(args, &desc) ?
        osvgpu_calc_srv_impl(handle, &desc, TRUE) : OSVGPU_REFUSED_SIZE;
}

static void APIENTRY osvgpu_create_srv_11(D3D10DDI_HDEVICE handle,
    const D3D11DDIARG_CREATESHADERRESOURCEVIEW *args,
    D3D10DDI_HSHADERRESOURCEVIEW view, D3D10DDI_HRTSHADERRESOURCEVIEW runtime)
{
    D3D10DDIARG_CREATESHADERRESOURCEVIEW desc;
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device)
        return;
    if (!view.pDrvPrivate || !osvgpu_translate_srv_11(args, &desc) ||
        osvgpu_calc_srv_impl(handle, &desc, TRUE) == (SIZE_T)-1) {
        osvgpu_shader_error_at(device, E_INVALIDARG, __FILE__, __LINE__);
        return;
    }
    osvgpu_create_srv(handle, &desc, view, runtime);
}

/* Used by the ABI fixture until the rest of the 11.0 table is ready. */
static inline void osvgpu_set_srv_callbacks_11(D3D11DDI_DEVICEFUNCS *funcs)
{
    funcs->pfnCalcPrivateShaderResourceViewSize = osvgpu_calc_srv_11;
    funcs->pfnCreateShaderResourceView = osvgpu_create_srv_11;
}

/* Keep 11.0 buffer UAVs in the same intrusive ownership model as SRVs. */
static SIZE_T APIENTRY osvgpu_calc_uav_11(D3D10DDI_HDEVICE handle,
    const D3D11DDIARG_CREATEUNORDEREDACCESSVIEW *args)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device || !args)
        return OSVGPU_REFUSED_SIZE;
    osvgpu_umd_resource *resource = osvgpu_resource_from_handle(args->hDrvResource);
    if (!resource || resource->device != device || !resource->allocated ||
        !(resource->bind_flags & D3D11_DDI_BIND_UNORDERED_ACCESS))
        return OSVGPU_REFUSED_SIZE;
#if OSVGPU_INTERNAL_D3D11_COMPUTE
    if (device->compute_bound && args->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D &&
        args->Format == DXGI_FORMAT_R32_UINT && resource->format == args->Format &&
        resource->desc.flags == (OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT)) &&
        !args->Tex2D.MipSlice && !args->Tex2D.FirstArraySlice && args->Tex2D.ArraySize == 1)
        return sizeof(osvgpu_umd_uav);
#endif
    if (args->ResourceDimension != D3D10DDIRESOURCE_BUFFER ||
        resource->desc.flags != OSVGPU_UMD_RESOURCE_BUFFER ||
        args->Buffer.Flags || !args->Buffer.NumElements)
        return OSVGPU_REFUSED_SIZE;
    if (resource->structured_stride && args->Format != DXGI_FORMAT_UNKNOWN) return OSVGPU_REFUSED_SIZE;
    UINT element_bytes = args->Format == DXGI_FORMAT_UNKNOWN ? resource->structured_stride :
        args->Format == DXGI_FORMAT_R16_UINT ? 2u :
        args->Format == DXGI_FORMAT_R16G16_UINT ? 4u :
        (args->Format == DXGI_FORMAT_R32_UINT ||
        args->Format == DXGI_FORMAT_R32_FLOAT) ? 4u :
        args->Format == DXGI_FORMAT_R8G8B8A8_UINT ? 4u :
        (args->Format == DXGI_FORMAT_R32G32_UINT || args->Format == DXGI_FORMAT_R32G32_FLOAT) ? 8u :
        args->Format == DXGI_FORMAT_R32G32B32A32_UINT ? 16u :
        osvgpu_buffer_format_bytes(args->Format);
    UINT64 end = ((UINT64)args->Buffer.FirstElement + args->Buffer.NumElements) * element_bytes;
    return element_bytes && end <= resource->desc.width &&
        end <= resource->desc.allocation_bytes ? sizeof(osvgpu_umd_uav) : OSVGPU_REFUSED_SIZE;
}

static void APIENTRY osvgpu_create_uav_11(D3D10DDI_HDEVICE handle,
    const D3D11DDIARG_CREATEUNORDEREDACCESSVIEW *args,
    D3D11DDI_HUNORDEREDACCESSVIEW view, D3D11DDI_HRTUNORDEREDACCESSVIEW runtime)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    (void)runtime;
    if (!device) return;
    if (!view.pDrvPrivate || osvgpu_calc_uav_11(handle, args) == (SIZE_T)-1) {
        osvgpu_shader_error_at(device, E_INVALIDARG, __FILE__, __LINE__);
        return;
    }
    osvgpu_umd_uav *state = view.pDrvPrivate;
    memset(state, 0, sizeof(*state));
    state->device = device;
    state->resource = osvgpu_resource_from_handle(args->hDrvResource);
    state->format = args->Format;
    if (args->ResourceDimension == D3D10DDIRESOURCE_BUFFER) {
        state->first_element = args->Buffer.FirstElement;
        state->element_count = args->Buffer.NumElements;
    }
    state->next = device->uav_list;
    device->uav_list = state;
}

static void APIENTRY osvgpu_destroy_uav_11(D3D10DDI_HDEVICE handle,
    D3D11DDI_HUNORDEREDACCESSVIEW view)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device || !view.pDrvPrivate) return;
    osvgpu_umd_uav *state = view.pDrvPrivate;
    osvgpu_umd_uav **link = &device->uav_list;
    while (*link && *link != state) link = &(*link)->next;
    if (!*link) {
        osvgpu_shader_error_at(device, E_INVALIDARG, __FILE__, __LINE__);
        return;
    }
    for (UINT i = 0; i < ARRAYSIZE(device->cs_uavs); ++i)
        if (device->cs_uavs[i] == state) device->cs_uavs[i] = NULL;
#if OSVGPU_INTERNAL_D3D11_COMPUTE
    for (UINT i = 0; i < ARRAYSIZE(device->compute_uavs); ++i)
        if (device->compute_uavs[i] == state) device->compute_uavs[i] = NULL;
#endif
    *link = state->next;
    memset(state, 0, sizeof(*state));
}

static UINT osvgpu_uav_uint_element_bytes(DXGI_FORMAT format)
{
    switch (format) {
    case DXGI_FORMAT_R16_UINT: return sizeof(USHORT);
    case DXGI_FORMAT_R16G16_UINT: return 2u * sizeof(USHORT);
    case DXGI_FORMAT_R32_UINT: case DXGI_FORMAT_R32_FLOAT: return sizeof(UINT);
    case DXGI_FORMAT_R32G32_UINT: case DXGI_FORMAT_R32G32_FLOAT: return 2u * sizeof(UINT);
    case DXGI_FORMAT_R8_UINT: return sizeof(BYTE);
    case DXGI_FORMAT_R8G8B8A8_UINT: return 4u * sizeof(BYTE);
    case DXGI_FORMAT_R32G32B32A32_UINT:
    case DXGI_FORMAT_R32G32B32A32_FLOAT: return 4u * sizeof(UINT);
    default: return 0;
    }
}

static void APIENTRY osvgpu_clear_uav_uint_11(D3D10DDI_HDEVICE handle,
    D3D11DDI_HUNORDEREDACCESSVIEW view_handle, CONST UINT values[4])
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (device && device->predicate_skip) return;
    HRESULT status = E_INVALIDARG;
    osvgpu_umd_uav *view = view_handle.pDrvPrivate;
    osvgpu_umd_resource *resource;
    D3DDDICB_LOCK lock;
    D3DDDICB_UNLOCK unlock;
    D3DKMT_HANDLE allocation;
    UINT element_bytes;
    UINT64 offset, bytes;
    if (!device || device->predicate_skip) return;
    if (!values || !view) goto failed;
    osvgpu_umd_uav *owned = device->uav_list;
    while (owned && owned != view) owned = owned->next;
    if (!owned || view->device != device || !view->resource) goto failed;
    resource = view->resource;
    element_bytes = osvgpu_uav_uint_element_bytes(view->format);
    if (!element_bytes) goto failed;
    offset = (UINT64)view->first_element * element_bytes;
    bytes = (UINT64)view->element_count * element_bytes;
    if (resource->magic != OSVGPU_UMD_RESOURCE_HANDLE_MAGIC ||
        resource->device != device || !resource->allocated || !resource->allocation ||
        resource->mapped || resource->usage != D3D10_DDI_USAGE_DEFAULT ||
        !(resource->bind_flags & D3D11_DDI_BIND_UNORDERED_ACCESS) ||
        !device->callbacks || !device->callbacks->pfnLockCb ||
        !device->callbacks->pfnUnlockCb) goto failed;

#if OSVGPU_INTERNAL_D3D11_COMPUTE
    struct osvgpu_mip_layout layout = {0};
    const BOOL image = device->compute_bound && view->format == DXGI_FORMAT_R32_UINT &&
        resource->format == DXGI_FORMAT_R32_UINT &&
        resource->desc.flags == (OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT));
    if (image) {
        if (osvgpu_resource_mip_layout_make(resource->desc.format, resource->desc.width,
                resource->desc.height, 1, &layout) || layout.bytes > resource->desc.allocation_bytes)
            goto failed;
    } else
#endif
    if (resource->desc.flags != OSVGPU_UMD_RESOURCE_BUFFER || !view->element_count ||
        offset > resource->desc.width || bytes > (UINT64)resource->desc.width - offset ||
        offset > resource->desc.allocation_bytes ||
        bytes > (UINT64)resource->desc.allocation_bytes - offset)
        goto failed;

    /* Do not lock or touch the resource unless all queued GPU work was accepted. */
    status = osvgpu_submit_pending_render(device);
    if (FAILED(status)) goto failed;
    memset(&lock, 0, sizeof(lock));
    lock.hAllocation = resource->allocation;
    lock.Flags.LockEntire = TRUE;
    lock.Flags.WriteOnly = TRUE;
    status = device->callbacks->pfnLockCb(device->runtime_device.handle, &lock);
    if (FAILED(status)) goto failed;
    if (!lock.pData) status = E_FAIL;
#if OSVGPU_INTERNAL_D3D11_COMPUTE
    else if (image) {
        for (UINT y = 0; y < resource->desc.height && SUCCEEDED(status); ++y) {
            for (UINT x = 0; x < resource->desc.width; ++x) {
                UINT at;
                if (osvgpu_mip_texel_offset(&layout, 0, x, y, &at)) {
                    status = E_INVALIDARG;
                    break;
                }
                memcpy((BYTE *)lock.pData + at, values, sizeof(*values));
            }
        }
    }
#endif
    else {
        BYTE *dst = (BYTE *)lock.pData + (SIZE_T)offset;
        for (UINT i = 0; i < view->element_count; ++i) {
            BYTE *element = dst + (SIZE_T)i * element_bytes;
            if (view->format == DXGI_FORMAT_R8_UINT) {
                element[0] = (BYTE)values[0];
            } else if (view->format == DXGI_FORMAT_R16G16_UINT) {
                const USHORT channels[2] = {(USHORT)values[0], (USHORT)values[1]};
                memcpy(element, channels, sizeof(channels));
            } else if (view->format == DXGI_FORMAT_R16_UINT) {
                USHORT value = (USHORT)values[0];
                memcpy(element, &value, sizeof(value));
            } else if (view->format == DXGI_FORMAT_R8G8B8A8_UINT) {
                for (UINT channel = 0; channel < 4; ++channel)
                    element[channel] = (BYTE)values[channel];
            } else if (view->format == DXGI_FORMAT_R32_UINT ||
                       view->format == DXGI_FORMAT_R32_FLOAT) {
                memcpy(element, &values[0], sizeof(values[0]));
            } else if (view->format == DXGI_FORMAT_R32G32_UINT ||
                       view->format == DXGI_FORMAT_R32G32_FLOAT) {
                memcpy(element, values, 2u * sizeof(values[0]));
            } else {
                /* Typed UINT and FLOAT clears both preserve supplied channel bits. */
                memcpy(element, values, 4u * sizeof(values[0]));
            }
        }
    }
    allocation = lock.hAllocation;
    memset(&unlock, 0, sizeof(unlock));
    unlock.NumAllocations = 1;
    unlock.phAllocations = &allocation;
    HRESULT unlock_status = device->callbacks->pfnUnlockCb(
        device->runtime_device.handle, &unlock);
    if (SUCCEEDED(status) && FAILED(unlock_status)) status = unlock_status;
    if (FAILED(status)) goto failed;
    device->last_error = S_OK;
    return;

failed:
    device->last_error = status;
    if (device->core_callbacks && device->core_callbacks->pfnSetErrorCb)
        device->core_callbacks->pfnSetErrorCb(device->runtime_core, status);
}

static void APIENTRY osvgpu_clear_uav_float_11(D3D10DDI_HDEVICE handle,
    D3D11DDI_HUNORDEREDACCESSVIEW view_handle, CONST FLOAT values[4])
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (device && device->predicate_skip) return;
    HRESULT status = E_INVALIDARG;
    osvgpu_umd_uav *view = view_handle.pDrvPrivate;
    osvgpu_umd_resource *resource;
    D3DDDICB_LOCK lock;
    D3DDDICB_UNLOCK unlock;
    D3DKMT_HANDLE allocation;
    UINT element_bytes;
    UINT64 offset, bytes;
    if (!device || device->predicate_skip) return;
    if (!values || !view) goto failed;
    osvgpu_umd_uav *owned = device->uav_list;
    while (owned && owned != view) owned = owned->next;
    if (!owned || view->device != device || !view->resource) goto failed;
    /* The format switch below rejects integer views before LockCb. */
    element_bytes = view->format == DXGI_FORMAT_R32_FLOAT ? sizeof(FLOAT) :
        view->format == DXGI_FORMAT_R32G32_FLOAT ? 2u * sizeof(FLOAT) :
        view->format == DXGI_FORMAT_R32G32B32A32_FLOAT ? 4u * sizeof(FLOAT) : 0u;
    if (!element_bytes) goto failed;
    resource = view->resource;
    offset = (UINT64)view->first_element * element_bytes;
    bytes = (UINT64)view->element_count * element_bytes;
    if (resource->magic != OSVGPU_UMD_RESOURCE_HANDLE_MAGIC ||
        resource->device != device || !resource->allocated || !resource->allocation ||
        resource->mapped || resource->usage != D3D10_DDI_USAGE_DEFAULT ||
        resource->desc.flags != OSVGPU_UMD_RESOURCE_BUFFER ||
        !(resource->bind_flags & D3D11_DDI_BIND_UNORDERED_ACCESS) ||
        !view->element_count || offset > resource->desc.width ||
        bytes > (UINT64)resource->desc.width - offset ||
        offset > resource->desc.allocation_bytes ||
        bytes > (UINT64)resource->desc.allocation_bytes - offset ||
        !device->callbacks || !device->callbacks->pfnLockCb ||
        !device->callbacks->pfnUnlockCb) goto failed;

    status = osvgpu_submit_pending_render(device);
    if (FAILED(status)) goto failed;
    memset(&lock, 0, sizeof(lock));
    lock.hAllocation = resource->allocation;
    lock.Flags.LockEntire = TRUE;
    lock.Flags.WriteOnly = TRUE;
    status = device->callbacks->pfnLockCb(device->runtime_device.handle, &lock);
    if (FAILED(status)) goto failed;
    if (!lock.pData) status = E_FAIL;
    else {
        BYTE *dst = (BYTE *)lock.pData + (SIZE_T)offset;
        for (UINT i = 0; i < view->element_count; ++i)
            memcpy(dst + (SIZE_T)i * element_bytes, values, element_bytes);
    }
    allocation = lock.hAllocation;
    memset(&unlock, 0, sizeof(unlock));
    unlock.NumAllocations = 1;
    unlock.phAllocations = &allocation;
    HRESULT unlock_status = device->callbacks->pfnUnlockCb(
        device->runtime_device.handle, &unlock);
    if (SUCCEEDED(status) && FAILED(unlock_status)) status = unlock_status;
    if (FAILED(status)) goto failed;
    device->last_error = S_OK;
    return;

failed:
    device->last_error = status;
    if (device->core_callbacks && device->core_callbacks->pfnSetErrorCb)
        device->core_callbacks->pfnSetErrorCb(device->runtime_core, status);
}

static inline void osvgpu_set_uav_callbacks_11(D3D11DDI_DEVICEFUNCS *funcs)
{
    funcs->pfnCalcPrivateUnorderedAccessViewSize = osvgpu_calc_uav_11;
    funcs->pfnCreateUnorderedAccessView = osvgpu_create_uav_11;
    funcs->pfnDestroyUnorderedAccessView = osvgpu_destroy_uav_11;
    funcs->pfnClearUnorderedAccessViewUint = osvgpu_clear_uav_uint_11;
    funcs->pfnClearUnorderedAccessViewFloat = osvgpu_clear_uav_float_11;
}

static void APIENTRY osvgpu_destroy_srv(D3D10DDI_HDEVICE h,D3D10DDI_HSHADERRESOURCEVIEW handle)
{
    osvgpu_umd_device *d=osvgpu_device_from_handle(h);
    osvgpu_umd_srv *v=handle.pDrvPrivate;
    if(!d || !v)return;
    osvgpu_umd_srv **link=&d->srv_list;
    while(*link && *link!=v)link=&(*link)->next;
    if(!*link){osvgpu_shader_error(d);return;}
    for(UINT stage=0;stage<ARRAYSIZE(d->shader_resources);stage++)for(UINT slot=0;slot<128;slot++)
        if(d->shader_resources[stage][slot]==v)d->shader_resources[stage][slot]=NULL;
    *link=v->next;memset(v,0,sizeof(*v));
}

/* Runtime notification before a previous output becomes an input. Submit any
 * deferred producer before the next binding. WDDM allocation dependencies order
 * submitted producers/consumers; every draw invalidates shader caches, and
 * textured draws invalidate texture/header caches before fetching. No CPU wait
 * or resource mutation is required for the current single-context pipeline. */
static void APIENTRY osvgpu_resource_read_after_write(D3D10DDI_HDEVICE h,
    D3D10DDI_HRESOURCE handle)
{
    osvgpu_umd_device *d=osvgpu_device_from_handle(h);
    osvgpu_umd_resource *r=osvgpu_resource_from_handle(handle);
    if(!d)return;
    if(!r || r->device!=d || !r->allocated){osvgpu_shader_error(d);return;}
    HRESULT status=osvgpu_submit_pending_render(d);
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("Resource read-after-write hazard",status);
#endif
    if(FAILED(status))osvgpu_shader_error(d);
}
static void APIENTRY osvgpu_srv_read_after_write(D3D10DDI_HDEVICE h,
    D3D10DDI_HSHADERRESOURCEVIEW handle,D3D10DDI_HRESOURCE resource)
{
    osvgpu_umd_device *d=osvgpu_device_from_handle(h);
    osvgpu_umd_srv *v=handle.pDrvPrivate;
    osvgpu_umd_resource *r=osvgpu_resource_from_handle(resource);
    if(!d)return;
    osvgpu_umd_srv *found=d->srv_list;
    while(found && found!=v)found=found->next;
    if(!found || found->device!=d || found->resource!=r || !r ||
        r->device!=d || !r->allocated){osvgpu_shader_error(d);return;}
    HRESULT status=osvgpu_submit_pending_render(d);
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("SRV read-after-write hazard",status);
#endif
    if(FAILED(status))osvgpu_shader_error(d);
}
