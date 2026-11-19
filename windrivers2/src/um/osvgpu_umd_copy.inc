/* SPDX-License-Identifier: MIT */
static HRESULT osvgpu_submit_color_copy(osvgpu_umd_device *device,
    osvgpu_umd_resource *src, osvgpu_umd_resource *dst,
    UINT left, UINT top, UINT x, UINT y, UINT width, UINT height)
{
    const osvgpu_wddm_color_copy command = {
        OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION, sizeof(command),
        OSVGPU_WDDM_COMMAND_COPY_COLOR, left, top, x, y, width, height,
    };
    HRESULT status = osvgpu_make_resource_resident(src);
    if (SUCCEEDED(status)) status = osvgpu_make_resource_resident(dst);
    if (FAILED(status)) return status;
    if (!device->command_buffer || device->command_buffer_size < sizeof(command) ||
        !device->allocation_list || device->allocation_list_size < 2)
        return DXGI_ERROR_UNSUPPORTED;
    memset(device->allocation_list, 0, 2 * sizeof(device->allocation_list[0]));
    device->allocation_list[0].hAllocation = src->allocation;
    device->allocation_list[1].hAllocation = dst->allocation;
    device->allocation_list[1].WriteOperation = TRUE;
    memcpy(device->command_buffer, &command, sizeof(command));
    device->pending_command_bytes = sizeof(command);
    device->pending_allocations = 2;
    device->render_pending = TRUE;
    status = osvgpu_submit_pending_render(device);
    if (SUCCEEDED(status)) dst->gpu_copy_written = TRUE;
    return status;
}

/* CPU fallback copies use blocking runtime locks on the real allocations. Submitting prior
 * work before locking preserves GPU->CPU->GPU ordering; no copy is deferred
 * to a later Map (which would incorrectly observe subsequent source writes). */
static HRESULT osvgpu_copy_region_now(osvgpu_umd_device *device,
    osvgpu_umd_resource *dst, UINT dst_sub, UINT x, UINT y, UINT z,
    osvgpu_umd_resource *src, UINT src_sub, const D3D10_DDI_BOX *box)
{
    D3DDDICB_LOCK src_lock = {0}, dst_lock = {0};
    D3DDDICB_UNLOCK unlock = {0};
    D3DKMT_HANDLE locked[2];
    UINT locks = 0, left = 0, top = 0, right, bottom, width = 0, height = 0;
    struct osvgpu_copy_view sv,dv;
    HRESULT status, released;
    if (!device || !src || !dst || src->device != device || dst->device != device ||
        !src->allocated || !dst->allocated || src->mapped || dst->mapped ||
        z ||
        src->desc.format != dst->desc.format ||
        dst->usage == D3D10_DDI_USAGE_IMMUTABLE || dst->usage > D3D10_DDI_USAGE_STAGING)
        return E_INVALIDARG;
    if (box && (box->left >= box->right || box->top >= box->bottom ||
                box->front >= box->back)) return S_OK;
    const BOOL depth = ((src->desc.flags | dst->desc.flags) & OSVGPU_UMD_RESOURCE_DEPTH) != 0;
    struct osvgpu_mip_level depth_layout;
    if (depth) {
        if (box || x || y || src_sub || dst_sub ||
            src->desc.flags != OSVGPU_UMD_RESOURCE_DEPTH ||
            dst->desc.flags != OSVGPU_UMD_RESOURCE_DEPTH ||
            src->desc.width != dst->desc.width || src->desc.height != dst->desc.height ||
            osvgpu_depth_layout_make(src->desc.format,src->desc.width,src->desc.height,&depth_layout) ||
            src->desc.pitch != depth_layout.row_bytes || dst->desc.pitch != depth_layout.row_bytes ||
            src->desc.allocation_bytes < depth_layout.bytes ||
            dst->desc.allocation_bytes < depth_layout.bytes)
            return E_INVALIDARG;
    } else {
        if (!osvgpu_copy_view_make(src,src_sub,&sv) ||
            !osvgpu_copy_view_make(dst,dst_sub,&dv) || sv.bpp!=dv.bpp)
            return E_INVALIDARG;
        if (box && (box->left < 0 || box->top < 0 || box->right < 0 ||
            box->bottom < 0 || box->front != 0 || box->back != 1)) return E_INVALIDARG;
        left = box ? (UINT)box->left : 0; top = box ? (UINT)box->top : 0;
        right = box ? (UINT)box->right : sv.width;
        bottom = box ? (UINT)box->bottom : sv.height;
        if (left > right || top > bottom || right > sv.width || bottom > sv.height)
            return E_INVALIDARG;
        width = right-left; height = bottom-top;
        if ((UINT64)x+width > dv.width || (UINT64)y+height > dv.height)
            return E_INVALIDARG;
        if (!width || !height) return S_OK;
    }
    const BOOL same = src == dst;
    if ((same && src_sub == dst_sub) || (!same && src->allocation == dst->allocation))
        return E_INVALIDARG;
    status = osvgpu_submit_pending_render(device);
    if (FAILED(status)) return status;
    const UINT tiled = OSVGPU_UMD_RESOURCE_TILED_MIPS |
        (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    /* Keep packed RGB10A2 copies byte-exact through the CPU layout path. */
    if (!depth && device->gpu_color_copy && device->context_created && sv.tiled != dv.tiled &&
        OSVGPU_ESCAPE_FORMAT_IS_RGBA8(src->desc.format) &&
        (src->desc.flags | dst->desc.flags) == tiled &&
        src->usage == D3D10_DDI_USAGE_DEFAULT && dst->usage == D3D10_DDI_USAGE_DEFAULT)
        return osvgpu_submit_color_copy(device, src, dst, left, top, x, y, width, height);
    src_lock.hAllocation = src->allocation;
    src_lock.Flags.LockEntire = TRUE; src_lock.Flags.ReadOnly = !same;
    status = device->callbacks->pfnLockCb(device->runtime_device.handle, &src_lock);
    if (FAILED(status)) return status;
    locked[locks++] = src_lock.hAllocation;
    if (!src_lock.pData) { status = E_FAIL; goto release; }
    if (same) {
        /* Distinct levels of this validated layout occupy disjoint storage. */
        dst_lock.pData = src_lock.pData;
    } else {
        dst_lock.hAllocation = dst->allocation;
        dst_lock.Flags.LockEntire = TRUE; dst_lock.Flags.WriteOnly = TRUE;
        status = device->callbacks->pfnLockCb(device->runtime_device.handle, &dst_lock);
        if (FAILED(status)) goto release;
        locked[locks++] = dst_lock.hAllocation;
        if (!dst_lock.pData) { status = E_FAIL; goto release; }
    }
    if (depth) {
        memcpy(dst_lock.pData,src_lock.pData,depth_layout.bytes);
    } else if (!sv.tiled && !dv.tiled) {
        for (UINT row=0;row<height;++row)
            memcpy((BYTE *)dst_lock.pData+(SIZE_T)(y+row)*dv.pitch+(SIZE_T)x*dv.bpp,
                (const BYTE *)src_lock.pData+(SIZE_T)(top+row)*sv.pitch+(SIZE_T)left*sv.bpp,
                (SIZE_T)width*sv.bpp);
    } else {
        for (UINT row = 0; row < height; ++row) {
            for (UINT col = 0; col < width;) {
                UINT src_x = left + col, dst_x = x + col;
                UINT run = width - col;
                /* A block-linear RGBA8 row is contiguous within each
                 * 16-byte sector. Stop at either view's sector boundary. */
                UINT src_run = 4u - (src_x & 3u);
                UINT dst_run = 4u - (dst_x & 3u);
                if (sv.tiled && run > src_run) run = src_run;
                if (dv.tiled && run > dst_run) run = dst_run;

                UINT so, doff;
                if (!osvgpu_copy_view_offset(&sv, src_x, top + row, &so) ||
                    !osvgpu_copy_view_offset(&dv, dst_x, y + row, &doff)) {
                    status = E_INVALIDARG;
                    goto release;
                }
                BYTE *destination = (BYTE *)dst_lock.pData + doff;
                const BYTE *source = (const BYTE *)src_lock.pData + so;
                if (run == 4u)
                    memcpy(destination, source, 16);
                else
                    memcpy(destination, source, (SIZE_T)run * 4u);
                col += run;
            }
        }
    }
release:
    /* Release every successful lock, including successful locks with NULL
     * mappings and failures of the second lock. Keep the first failure. */
    unlock.NumAllocations = locks; unlock.phAllocations = locked;
    released = device->callbacks->pfnUnlockCb(device->runtime_device.handle, &unlock);
    return FAILED(status) ? status : released;
}

static void osvgpu_copy_result(osvgpu_umd_device *device, HRESULT status)
{
    if (!device) return;
    device->last_error = status;
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("ResourceCopy immediate", status);
#endif
    if (FAILED(status) && device->core_callbacks && device->core_callbacks->pfnSetErrorCb)
        device->core_callbacks->pfnSetErrorCb(device->runtime_core, status);
}

static void APIENTRY osvgpu_copy_region(D3D10DDI_HDEVICE h,
    D3D10DDI_HRESOURCE dst, UINT dst_sub, UINT x, UINT y, UINT z,
    D3D10DDI_HRESOURCE src, UINT src_sub, const D3D10_DDI_BOX *box)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(h);
    osvgpu_copy_result(device, osvgpu_copy_region_now(device,
        osvgpu_resource_from_handle(dst), dst_sub, x, y, z,
        osvgpu_resource_from_handle(src), src_sub, box));
}

static void APIENTRY osvgpu_copy_resource(D3D10DDI_HDEVICE h,
    D3D10DDI_HRESOURCE dst_h, D3D10DDI_HRESOURCE src_h)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(h);
    osvgpu_umd_resource *dst = osvgpu_resource_from_handle(dst_h);
    osvgpu_umd_resource *src = osvgpu_resource_from_handle(src_h);
    HRESULT status = E_INVALIDARG;
    if (src && dst && src->desc.width == dst->desc.width && src->desc.height == dst->desc.height) {
        UINT sc=(src->desc.flags & OSVGPU_UMD_RESOURCE_TILED_MIPS)?
            (src->desc.flags & OSVGPU_UMD_RESOURCE_MIP_MASK)>>OSVGPU_UMD_RESOURCE_MIP_SHIFT:1;
        UINT dc=(dst->desc.flags & OSVGPU_UMD_RESOURCE_TILED_MIPS)?
            (dst->desc.flags & OSVGPU_UMD_RESOURCE_MIP_MASK)>>OSVGPU_UMD_RESOURCE_MIP_SHIFT:1;
        if(sc && sc==dc)for(UINT mip=0;mip<sc;++mip) {
            status=osvgpu_copy_region_now(device,dst,mip,0,0,0,src,mip,NULL);
            if(FAILED(status))break;
        }
    }
    osvgpu_copy_result(device, status);
}
