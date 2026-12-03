/* SPDX-License-Identifier: MIT */
struct osvgpu_copy_view {
    struct osvgpu_mip_layout layout;
    struct osvgpu_array_span array_span;
    UINT width,height,pitch,bytes,bpp,mip,base;
    BOOL tiled;
    BOOL compressed; /* Width and height stay in texels. Pitch and bpp describe blocks. */
};
static BOOL osvgpu_copy_view_make(const osvgpu_umd_resource *r,UINT sub,
    struct osvgpu_copy_view *v)
{
    memset(v,0,sizeof(*v));
    v->bytes=r->desc.allocation_bytes;v->mip=sub;
    if (r->desc.flags & (OSVGPU_UMD_RESOURCE_LINEAR_BC3 | OSVGPU_UMD_RESOURCE_TILED_BC3 |
                         OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB | OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB)) {
        if (osvgpu_bc_layout_from_resource(&r->desc, &v->layout) || sub >= v->layout.count)
            return FALSE;
        const struct osvgpu_mip_level *level = &v->layout.levels[sub];
        v->compressed = TRUE;
        v->tiled = (r->desc.flags &
            (OSVGPU_UMD_RESOURCE_TILED_BC3 | OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB)) != 0;
        v->bpp = osvgpu_bc_block_bytes(r->desc.format);
        v->width = level->width;
        v->height = level->height;
        v->pitch = level->row_bytes;
        v->base = level->offset;
        return TRUE;
    }
    if(r->desc.flags & OSVGPU_UMD_RESOURCE_TILED_MIPS) {
        if (r->desc.flags & OSVGPU_UMD_RESOURCE_TILED_ARRAY) {
            if (osvgpu_array_layout_from_resource(&r->desc, &v->layout) ||
                osvgpu_array_span_make(&v->layout, osvgpu_umd_layer_count(r->desc.flags),
                    v->bytes, sub, &v->array_span))
                return FALSE;
            v->mip = v->array_span.mip;
        } else if (osvgpu_mip_layout_from_resource(r->desc.format, r->desc.width, r->desc.height,
                r->desc.pitch, v->bytes, r->desc.flags, &v->layout) || sub >= v->layout.count) {
            return FALSE;
        }
        const struct osvgpu_mip_level *level = &v->layout.levels[v->mip];
        v->tiled = TRUE;
        v->bpp = v->layout.texel_bytes;
        v->width = level->width;
        v->height = level->height;
        v->pitch = level->row_bytes;
        return TRUE;
    }
    if (r->linear_mip_count) {
        const UINT linear_texel = osvgpu_color_texel_bytes(r->desc.format);
        if (sub >= osvgpu_linear_subresource_count(r) ||
            !osvgpu_linear_mip_layout(linear_texel, r->desc.width, r->desc.height,
                r->linear_mip_count, r->linear_array_size, &v->layout) ||
            v->layout.bytes > v->bytes / r->linear_array_size)
            return FALSE;
        const struct osvgpu_mip_level *level = &v->layout.levels[sub % r->linear_mip_count];
        v->bpp = linear_texel;
        v->width = level->width;
        v->height = level->height;
        v->pitch = level->row_bytes;
        v->base = (sub / r->linear_mip_count) * v->layout.bytes + level->offset;
        return TRUE;
    }
    if(sub)return FALSE;
    if (r->texture_1d && r->desc.flags == OSVGPU_UMD_RESOURCE_TILED_RGBA32_1D) {
        if (r->desc.format != OSVGPU_DXGI_FORMAT_RGBA32_FLOAT ||
            !osvgpu_rgba32_1d_layout_matches(r->desc.width, r->desc.height, r->desc.pitch, v->bytes) ||
            osvgpu_rgba32_1d_layout_make(r->desc.width, &v->layout))
            return FALSE;
        v->tiled = TRUE;
        v->bpp = OSVGPU_RGBA32_FLOAT_TEXEL_BYTES;
    } else if (r->texture_1d || r->desc.format == OSVGPU_DXGI_FORMAT_RGBA32_FLOAT) {
        UINT pitch, bytes;
        if (r->desc.flags || r->desc.format != OSVGPU_DXGI_FORMAT_RGBA32_FLOAT ||
            (r->texture_1d && r->desc.height != 1) ||
            osvgpu_rgba32_float_pitch_layout(r->desc.width, r->desc.height, &pitch, &bytes) ||
            r->desc.pitch != pitch || r->desc.allocation_bytes != bytes)
            return FALSE;
        v->bpp = OSVGPU_RGBA32_FLOAT_TEXEL_BYTES;
    } else if(r->desc.flags==OSVGPU_UMD_RESOURCE_BUFFER) {
        if(r->desc.height!=1 || r->desc.format)return FALSE;
        v->bpp=1;
    } else {
        v->bpp=osvgpu_color_texel_bytes(r->desc.format);
        if(r->desc.flags || !v->bpp)return FALSE;
    }
    v->width=r->desc.width;v->height=r->desc.height;v->pitch=r->desc.pitch;
    return v->width && v->height && (UINT64)v->width*v->bpp<=v->pitch &&
        (UINT64)v->pitch*v->height<=v->bytes;
}
static BOOL osvgpu_copy_view_offset(const struct osvgpu_copy_view *v,
    UINT x,UINT y,UINT *offset)
{
    if (v->array_span.end)
        return !osvgpu_array_texel_offset(&v->layout, &v->array_span, x, y, offset);
    if (v->compressed) {
        if (v->tiled)
            return !osvgpu_bc_tiled_block_offset(&v->layout, v->bpp, v->mip, x, y, offset);
        if (x >= osvgpu_bc3_blocks(v->width) || y >= osvgpu_bc3_blocks(v->height))
            return FALSE;
    } else if(v->tiled)return !osvgpu_mip_texel_offset(&v->layout,v->mip,x,y,offset);
    else if(x>=v->width || y>=v->height)return FALSE;
    UINT64 address=v->base+(UINT64)y*v->pitch+(UINT64)x*v->bpp;
    if(address+v->bpp>v->bytes)return FALSE;
    *offset=(UINT)address;return TRUE;
}

/* The source pitch is the distance between two rows, or two rows of blocks, so
 * an update of one row never uses it and the caller may pass anything, 0
 * included (card #165). Such an update gets the length of its row as its pitch,
 * which every later check accepts. width and height are in texels. */
static UINT osvgpu_update_row_pitch(const struct osvgpu_copy_view *view,
    UINT width, UINT height, UINT row_pitch)
{
    if (height > (view->compressed ? OSVGPU_BC3_BLOCK_EXTENT : 1u)) return row_pitch;
    return (view->compressed ? osvgpu_bc3_blocks(width) : width) * view->bpp;
}

#if OSVGPU_INTERNAL_LEVEL_ZERO_UPLOAD_TRACE
/* The probe arms one synchronous update on its calling thread. Keep observable
 * branch state separate from the flag that controls routing. */
static __thread UINT osvgpu_level_zero_armed;
static __thread UINT osvgpu_level_zero_active;
static __thread osvgpu_level_zero_branch osvgpu_level_zero_branch_receipt;

__declspec(dllexport) BOOL WINAPI OsvgpuLevelZeroUploadProbe(
    UINT sequence, osvgpu_level_zero_branch *receipt)
{
    if (sequence && !receipt) {
        osvgpu_level_zero_armed = sequence;
        memset(&osvgpu_level_zero_branch_receipt, 0,
            sizeof(osvgpu_level_zero_branch_receipt));
        return TRUE;
    }
    osvgpu_level_zero_armed = 0;
    if (!receipt || !osvgpu_level_zero_branch_receipt.sequence) return FALSE;
    *receipt = osvgpu_level_zero_branch_receipt;
    osvgpu_level_zero_branch_receipt.sequence = 0;
    return TRUE;
}

static void osvgpu_level_zero_record(UINT sequence, const osvgpu_umd_resource *resource,
    UINT route, HRESULT status)
{
    if (!sequence) return;
    osvgpu_level_zero_branch branch = {sequence, resource->desc.format,
        !!resource->device->direct_upload, route, (UINT)status, ERROR_NOT_READY};
    static const ULONGLONG keyword = 0x2ull;
    InitOnceExecuteOnce(&osvgpu_present_trace_once, osvgpu_register_present_trace, NULL, NULL);
    if (osvgpu_present_trace_handle &&
        EventProviderEnabled(osvgpu_present_trace_handle, 4, keyword)) {
        WCHAR line[200];
        _snwprintf(line, ARRAYSIZE(line),
            L"osvgpu-level-zero-v2 seq=%u format=%u direct_upload=%u route=%u status=0x%08x",
            branch.sequence, branch.format, branch.direct_upload, branch.route, branch.status);
        branch.trace_status = EventWriteString(osvgpu_present_trace_handle, 4, keyword, line);
    }
    osvgpu_level_zero_branch_receipt = branch;
}
#endif

/* CPU uploads target the real runtime allocation. They never write a stale
 * creation-time mapping after VidMm has moved or locked the resource. */
static HRESULT osvgpu_update_mip_resource(osvgpu_umd_device *device,
    osvgpu_umd_resource *resource, UINT subresource, const D3D10_DDI_BOX *box,
    const void *data, UINT row_pitch)
{
    struct osvgpu_copy_view view;
    if (!resource || resource->device!=device || !resource->allocated || resource->mapped ||
        resource->usage!=D3D10_DDI_USAGE_DEFAULT || !data ||
        !osvgpu_copy_view_make(resource, subresource, &view) || !view.tiled)
        return E_INVALIDARG;
    if (!view.compressed && box &&
        (box->left >= box->right || box->top >= box->bottom || box->front >= box->back))
        return S_OK;
    if (box && (box->left<0 || box->top<0 || box->front!=0 || box->back!=1 ||
        box->right<0 || box->bottom<0))return E_INVALIDARG;
    UINT left=box?(UINT)box->left:0, right=box?(UINT)box->right:view.width;
    UINT top=box?(UINT)box->top:0, bottom=box?(UINT)box->bottom:view.height;
    if (right > view.width || bottom > view.height || left > right || top > bottom)
        return E_INVALIDARG;
    row_pitch = osvgpu_update_row_pitch(&view, right - left, bottom - top, row_pitch);
    if (view.compressed) {
        if (left == right || top == bottom) return S_OK;
        if (!osvgpu_bc3_axis_valid(left, right - left, view.width) ||
            !osvgpu_bc3_axis_valid(top, bottom - top, view.height))
            return E_INVALIDARG;
        left /= OSVGPU_BC3_BLOCK_EXTENT;
        top /= OSVGPU_BC3_BLOCK_EXTENT;
        right = osvgpu_bc3_blocks(right);
        bottom = osvgpu_bc3_blocks(bottom);
    }
    if (!osvgpu_source_pitch_valid(bottom - top, (right - left) * view.bpp, row_pitch))
        return E_INVALIDARG;
#if OSVGPU_INTERNAL_LEVEL_ZERO_UPLOAD_TRACE
    const UINT sequence = osvgpu_level_zero_armed;
    osvgpu_level_zero_armed = 0;
#endif
    HRESULT status=osvgpu_submit_pending_render(device);
    if (FAILED(status))return status;
    if (!view.compressed) {
#if OSVGPU_INTERNAL_LEVEL_ZERO_UPLOAD_TRACE
        osvgpu_level_zero_active = sequence;
#endif
        status = osvgpu_upload_through_ring(device, resource, subresource, left, top,
            right - left, bottom - top, data, row_pitch);
#if OSVGPU_INTERNAL_LEVEL_ZERO_UPLOAD_TRACE
        osvgpu_level_zero_active = 0;
        if (status != S_FALSE)
            osvgpu_level_zero_record(sequence, resource, OSVGPU_LEVEL_ZERO_ROUTE_RING, status);
#endif
        if (status != S_FALSE) {
#if OSVGPU_DDI_TRACE
            osvgpu_trace_status("379 update ring status", status);
            osvgpu_trace_status("379 update ring gpu_referenced", resource->gpu_referenced);
#endif
            return status;
        }
    }
    D3DDDICB_LOCK lock={0};lock.hAllocation=resource->allocation;
    lock.Flags.LockEntire=TRUE;lock.Flags.WriteOnly=TRUE;
    const BOOL owned=osvgpu_cpu_owned(resource);
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("379 update lock pre gpu_referenced", resource->gpu_referenced);
    osvgpu_trace_status("379 update cpu_owned", owned);
#endif
    if (owned) lock.pData=resource->pixels;
    else {
        status=device->callbacks->pfnLockCb(device->runtime_device.handle,&lock);
        if (FAILED(status))return status;
        resource->gpu_referenced = FALSE; /* The lock waited. */
#if OSVGPU_DDI_TRACE
        osvgpu_trace_status("379 update lock cleared gpu_referenced", resource->gpu_referenced);
#endif
    }
    if (!lock.pData) status=E_FAIL;
    else if (view.compressed) {
        if (osvgpu_upload_tiled_bc(&view.layout, view.bpp, view.mip, lock.pData, data,
                row_pitch, left, top, right - left, bottom - top))
            status = E_INVALIDARG;
    } else for (UINT y=top;y<bottom && SUCCEEDED(status);++y)
        for (UINT x=left;x<right;++x) {
            uint32_t offset;
            if (!osvgpu_copy_view_offset(&view, x, y, &offset)) {
                status=E_INVALIDARG;break;
            }
            memcpy((BYTE *)lock.pData+offset,(const BYTE *)data+
                (SIZE_T)(y-top)*row_pitch+(SIZE_T)(x-left)*view.bpp, view.bpp);
        }
    D3DDDICB_UNLOCK unlock={0};unlock.NumAllocations=1;unlock.phAllocations=&lock.hAllocation;
    HRESULT released=owned?S_OK:
        device->callbacks->pfnUnlockCb(device->runtime_device.handle,&unlock);
#if OSVGPU_INTERNAL_LEVEL_ZERO_UPLOAD_TRACE
    osvgpu_level_zero_record(sequence, resource,
        owned ? OSVGPU_LEVEL_ZERO_ROUTE_OWNED : OSVGPU_LEVEL_ZERO_ROUTE_LOCK,
        FAILED(status) ? status : released);
#endif
    return FAILED(status)?status:released;
}

/* Source texel centers are at half-integers. Keep the interpolation weights
 * rational so even dimensions and one-texel axes round consistently. */
static void osvgpu_mip_axis(UINT dst, UINT src_extent, UINT dst_extent,
    UINT indices[2], UINT weights[2])
{
    const UINT denominator = 2 * dst_extent;
    const UINT numerator = (2 * dst + 1) * src_extent - dst_extent;
    indices[0] = numerator / denominator;
    indices[1] = min(indices[0] + 1, src_extent - 1);
    weights[1] = numerator % denominator;
    weights[0] = denominator - weights[1];
}

static HRESULT osvgpu_generate_mips_untimed(osvgpu_umd_srv *view)
{
    osvgpu_umd_resource *resource = view->resource;
    if (!resource || !resource->allocated || resource->mapped || !resource->auto_mips ||
        !OSVGPU_ESCAPE_FORMAT_IS_RGBA8(resource->desc.format))
        return E_INVALIDARG;
    if (view->mip_count <= 1) return S_OK;
    struct osvgpu_mip_layout layout;
    if (osvgpu_mip_layout_from_resource(resource->desc.format,resource->desc.width,resource->desc.height,
            resource->desc.pitch,resource->desc.allocation_bytes,resource->desc.flags,&layout) ||
        view->first_mip >= layout.count || view->mip_count > layout.count - view->first_mip)
        return E_INVALIDARG;
    osvgpu_umd_device *device = resource->device;
    HRESULT status = osvgpu_submit_pending_render(device);
    if (FAILED(status)) return status;
    D3DDDICB_LOCK lock = {0};
    lock.hAllocation = resource->allocation;
    lock.Flags.LockEntire = TRUE;
    status = device->callbacks->pfnLockCb(device->runtime_device.handle,&lock);
    if (FAILED(status)) return status;
    BYTE *pixels = lock.pData;
    if (!pixels) status = E_FAIL;
    const BOOL srgb = osvgpu_rgba8_is_srgb(view->format);
    double decoded[256];
    if (srgb) {
        for (UINT i = 0; i < 256; ++i)
            decoded[i] = osvgpu_srgb_to_linear(i / 255.0);
    }
    const UINT end = view->first_mip + view->mip_count;
    for (UINT mip = view->first_mip + 1; SUCCEEDED(status) && mip < end; mip++) {
        const struct osvgpu_mip_level *src = &layout.levels[mip-1], *dst = &layout.levels[mip];
        const UINT64 total = 4ull * dst->width * dst->height;
        for (UINT y = 0; y < dst->height && SUCCEEDED(status); y++) {
            UINT sy[2], wy[2];
            osvgpu_mip_axis(y,src->height,dst->height,sy,wy);
            for (UINT x = 0; x < dst->width; x++) {
                UINT sx[2], wx[2], offsets[2][2], output;
                osvgpu_mip_axis(x,src->width,dst->width,sx,wx);
                if (osvgpu_mip_texel_offset(&layout,mip,x,y,&output) ||
                    osvgpu_mip_texel_offset(&layout,mip-1,sx[0],sy[0],&offsets[0][0]) ||
                    osvgpu_mip_texel_offset(&layout,mip-1,sx[1],sy[0],&offsets[0][1]) ||
                    osvgpu_mip_texel_offset(&layout,mip-1,sx[0],sy[1],&offsets[1][0]) ||
                    osvgpu_mip_texel_offset(&layout,mip-1,sx[1],sy[1],&offsets[1][1])) {
                    status = E_INVALIDARG;
                    break;
                }
                for (UINT channel = 0; channel < 4; channel++) {
                    if (srgb && channel < 3) {
                        double sum = 0.0;
                        for (UINT row = 0; row < 2; row++)
                            for (UINT col = 0; col < 2; col++)
                                sum += (UINT64)wy[row] * wx[col] *
                                    decoded[pixels[offsets[row][col]+channel]];
                        pixels[output+channel] = (BYTE)(255.0 * osvgpu_linear_to_srgb(sum / total) + 0.5);
                        continue;
                    }
                    UINT64 sum = 0;
                    for (UINT row = 0; row < 2; row++)
                        for (UINT col = 0; col < 2; col++)
                            sum += (UINT64)wy[row] * wx[col] * pixels[offsets[row][col]+channel];
                    pixels[output+channel] = (BYTE)((sum + total/2) / total);
                }
            }
        }
    }
    D3DDDICB_UNLOCK unlock = {0};
    unlock.NumAllocations = 1;
    unlock.phAllocations = &lock.hAllocation;
    HRESULT released = device->callbacks->pfnUnlockCb(device->runtime_device.handle,&unlock);
    return FAILED(status) ? status : released;
}

static HRESULT osvgpu_generate_mips(osvgpu_umd_srv *view)
{
    const LONGLONG begin = osvgpu_upload_begin();
    const BOOL used = view->resource && view->resource->gpu_referenced;
    const HRESULT status = osvgpu_generate_mips_untimed(view);
    if (begin && view->resource)
        osvgpu_upload_end(begin, "genmips", view->resource, used, NULL, FALSE,
            view->resource->desc.width, view->resource->desc.height, status);
    return status;
}

static void APIENTRY osvgpu_gen_mips(D3D10DDI_HDEVICE handle,
    D3D10DDI_HSHADERRESOURCEVIEW view_handle)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device) return;
    osvgpu_umd_srv *view = view_handle.pDrvPrivate;
    const HRESULT status = view && view->device == device ?
        osvgpu_generate_mips(view) : E_INVALIDARG;
    device->last_error = status;
    if (FAILED(status) && device->core_callbacks && device->core_callbacks->pfnSetErrorCb)
        device->core_callbacks->pfnSetErrorCb(device->runtime_core,status);
}
