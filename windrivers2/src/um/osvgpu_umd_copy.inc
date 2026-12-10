/* SPDX-License-Identifier: MIT */
/* Queues one colour copy packet: command_bytes of COPY_COLOR or of its level
 * form, reading src and writing dst. */
static HRESULT osvgpu_submit_copy_packet(osvgpu_umd_device *device,
    osvgpu_umd_resource *src, osvgpu_umd_resource *dst,
    const void *command, UINT command_bytes)
{
    HRESULT status = osvgpu_make_resource_resident(src);
    if (SUCCEEDED(status)) status = osvgpu_make_resource_resident(dst);
    if (FAILED(status)) return status;
    if (!device->command_buffer || device->command_buffer_size < command_bytes ||
        !device->allocation_list || device->allocation_list_size < 2)
        return DXGI_ERROR_UNSUPPORTED;
    memset(device->allocation_list, 0, 2 * sizeof(device->allocation_list[0]));
    device->allocation_list[0].hAllocation = src->allocation;
    device->allocation_list[1].hAllocation = dst->allocation;
    device->allocation_list[1].WriteOperation = TRUE;
    memcpy(device->command_buffer, command, command_bytes);
    device->pending_command_bytes = command_bytes;
    device->pending_allocations = 2;
    device->render_pending = TRUE;
#if OSVGPU_DDI_TRACE
    osvgpu_trace_bgra_read(L"copy-packet", src, dst, src->allocation, 0, NULL, 0, 0);
#endif
    status = osvgpu_submit_pending_render(device);
    if (SUCCEEDED(status)) {
        dst->gpu_copy_written = TRUE;
        ++device->gpu_copies;
    }
    return status;
}

static HRESULT osvgpu_submit_color_copy(osvgpu_umd_device *device,
    osvgpu_umd_resource *src, osvgpu_umd_resource *dst,
    UINT left, UINT top, UINT x, UINT y, UINT width, UINT height)
{
    const osvgpu_wddm_color_copy command = {
        OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION, sizeof(command),
        OSVGPU_WDDM_COMMAND_COPY_COLOR, left, top, x, y, width, height,
    };
    return osvgpu_submit_copy_packet(device, src, dst, &command, sizeof(command));
}

/* From the pitch-linear src into one level of dst's mip chain, or one
 * subresource of its tiled array. */
static HRESULT osvgpu_submit_level_copy(osvgpu_umd_device *device,
    osvgpu_umd_resource *src, osvgpu_umd_resource *dst, UINT level,
    UINT x, UINT y, UINT width, UINT height)
{
#if OSVGPU_INTERNAL_LEVEL_ZERO_UPLOAD_TRACE
    if (osvgpu_level_zero_active) {
        const osvgpu_level_zero_copy traced = {
            {{OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION, sizeof(traced),
              OSVGPU_WDDM_COMMAND_COPY_COLOR_LEVEL, 0, 0, x, y, width, height}, level},
            osvgpu_level_zero_active, GetCurrentProcessId(),
        };
        return osvgpu_submit_copy_packet(device, src, dst, &traced, sizeof(traced));
    }
#endif
    const osvgpu_wddm_level_copy command = {
        {OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION, sizeof(command),
         OSVGPU_WDDM_COMMAND_COPY_COLOR_LEVEL, 0, 0, x, y, width, height},
        level,
    };
    return osvgpu_submit_copy_packet(device, src, dst, &command, sizeof(command));
}

static HRESULT osvgpu_copy_rectangle(const struct osvgpu_copy_view *sv,
    const struct osvgpu_copy_view *dv, const BYTE *source_data, BYTE *destination_data,
    UINT left, UINT top, UINT x, UINT y, UINT width, UINT height)
{
    if (!sv->tiled && !dv->tiled) {
        for (UINT row = 0; row < height; ++row)
            memcpy(destination_data + dv->base + (SIZE_T)(y + row) * dv->pitch + (SIZE_T)x * dv->bpp,
                source_data + sv->base + (SIZE_T)(top + row) * sv->pitch + (SIZE_T)left * sv->bpp,
                (SIZE_T)width * sv->bpp);
    } else {
        const UINT sector_texels = 16u / sv->bpp;
        for (UINT row = 0; row < height; ++row) {
            for (UINT col = 0; col < width;) {
                UINT src_x = left + col, dst_x = x + col;
                UINT run = width - col;
                /* Stop at either block-linear view's 16-byte sector boundary. */
                UINT src_run = sector_texels - (src_x % sector_texels);
                UINT dst_run = sector_texels - (dst_x % sector_texels);
                if (sv->tiled && run > src_run) run = src_run;
                if (dv->tiled && run > dst_run) run = dst_run;

                UINT so, doff;
                if (!osvgpu_copy_view_offset(sv, src_x, top + row, &so) ||
                    !osvgpu_copy_view_offset(dv, dst_x, y + row, &doff))
                    return E_INVALIDARG;
                BYTE *destination = (BYTE *)destination_data + doff;
                const BYTE *source = (const BYTE *)source_data + so;
                memcpy(destination, source, (SIZE_T)run * sv->bpp);
                col += run;
            }
        }
    }
    return S_OK;
}

struct osvgpu_copy_timing {
    LONGLONG begin, lock_ticks, copy_ticks;
    BOOL staging_gpu;
};

/* CPU fallback copies use blocking runtime locks on the real allocations. Submitting prior
 * work before locking preserves GPU->CPU->GPU ordering; no copy is deferred
 * to a later Map (which would incorrectly observe subsequent source writes). */
static HRESULT osvgpu_copy_impl(osvgpu_umd_device *device,
    osvgpu_umd_resource *dst, UINT dst_sub, UINT x, UINT y, UINT z,
    osvgpu_umd_resource *src, UINT src_sub, const D3D10_DDI_BOX *box, BOOL linear_chain, UINT whole_chain,
    struct osvgpu_copy_timing *timing)
{
    LONGLONG trace_start = dst && src && dst->usage == D3D10_DDI_USAGE_STAGING &&
        src->usage == D3D10_DDI_USAGE_DEFAULT && !linear_chain && !whole_chain &&
        OSVGPU_ESCAPE_FORMAT_IS_RGBA8(src->desc.format) ? timing->begin : 0;
    LARGE_INTEGER before_lock, after_lock, after_copy, after_unlock, frequency;
    D3DDDICB_LOCK src_lock = {0}, dst_lock = {0};
    D3DDDICB_UNLOCK unlock = {0};
    D3DKMT_HANDLE locked[2];
    UINT locks = 0, left = 0, top = 0, right, bottom, width = 0, height = 0;
    struct osvgpu_copy_view sv = {0}, dv = {0};
    const BOOL stencil_stage = dst && dst->device == device &&
        dst->format == DXGI_FORMAT_R24G8_TYPELESS;
    HRESULT status, released;
    /* The allocation format identifies the byte layout, including channel
     * order. Typed UNORM and sRGB share it within each RGBA8 or BGRA8 family. */
    if (!device || !src || !dst || src->device != device || dst->device != device ||
        !src->allocated || !dst->allocated || src->mapped || dst->mapped ||
        src->texture_1d != dst->texture_1d ||
        osvgpu_depth_samples(src->desc.flags) > 1 || osvgpu_depth_samples(dst->desc.flags) > 1 ||
        z ||
        (!stencil_stage && (src->format == DXGI_FORMAT_R24G8_TYPELESS ||
                            src->desc.format != dst->desc.format)) ||
        dst->usage == D3D10_DDI_USAGE_IMMUTABLE || dst->usage > D3D10_DDI_USAGE_STAGING)
        return E_INVALIDARG;
#if OSVGPU_INTERNAL_D3D11_COMPUTE
    /* The R32_UINT image carries a four-byte color backing descriptor. */
    if ((src->format == DXGI_FORMAT_R32_UINT || dst->format == DXGI_FORMAT_R32_UINT) &&
        src->format != dst->format)
        return E_INVALIDARG;
#endif
    if (box && (box->left >= box->right || box->top >= box->bottom ||
                box->front >= box->back)) return S_OK;
    const BOOL depth = ((src->desc.flags | dst->desc.flags) & OSVGPU_UMD_RESOURCE_DEPTH) != 0;
    struct osvgpu_mip_level depth_layout;
    struct osvgpu_mip_layout linear_layout;
    UINT linear_texel = 0;
    const UINT samples = osvgpu_color_samples(src->desc.flags);
    const BOOL color_msaa = samples > 1 || osvgpu_color_samples(dst->desc.flags) > 1;
    if (color_msaa) {
        /* MSAA CopySubresourceRegion copies the entire subresource with a
         * null box. Both private allocations use the same sample layout. */
        if (!device->qualify_rgba8_4x || box || x || y || src_sub || dst_sub ||
            samples == 1 || src->desc.flags != dst->desc.flags ||
            src->desc.width != dst->desc.width || src->desc.height != dst->desc.height ||
            src->desc.pitch != dst->desc.pitch ||
            src->desc.allocation_bytes != dst->desc.allocation_bytes ||
            !osvgpu_color_msaa_backing_matches(src->desc.format, src->desc.width, src->desc.height,
                src->desc.pitch, src->desc.allocation_bytes, samples))
            return E_INVALIDARG;
    } else if (stencil_stage) {
        if (linear_chain || whole_chain || box || x || y ||
            src_sub || dst_sub || src->desc.flags != OSVGPU_UMD_RESOURCE_DEPTH ||
            src->desc.format != OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT ||
            dst->usage != D3D10_DDI_USAGE_STAGING ||
            src->desc.width != dst->desc.width || src->desc.height != dst->desc.height ||
            !osvgpu_copy_view_make(dst, 0, &dv))
            return E_INVALIDARG;
        memset(&sv, 0, sizeof(sv));
        if (osvgpu_mip_layout_make(dv.width, dv.height, 1, &sv.layout) ||
            src->desc.pitch != sv.layout.levels[0].row_bytes ||
            src->desc.allocation_bytes < sv.layout.bytes)
            return E_INVALIDARG;
        /* Single-sample S8Z24 uses the same 64-byte by eight-row GOB
         * geometry as a tiled four-byte color texel. Copy all four bytes. */
        sv.tiled = TRUE;
        sv.width = width = dv.width;
        sv.height = height = dv.height;
        sv.pitch = src->desc.pitch;
        sv.bytes = src->desc.allocation_bytes;
        sv.bpp = 4;
    } else if (linear_chain) {
        /* Matching linear mip chains use the same layout in both allocations. */
        linear_texel = osvgpu_color_texel_bytes(src->desc.format);
        if (!osvgpu_linear_mip_layout(linear_texel, src->desc.width, src->desc.height,
                src->linear_mip_count, src->linear_array_size, &linear_layout) ||
            linear_layout.bytes > src->desc.allocation_bytes / src->linear_array_size ||
            linear_layout.bytes > dst->desc.allocation_bytes / src->linear_array_size)
            return E_INVALIDARG;
    } else if (whole_chain) {
        /* Validate the entire shape before writing any subresource. */
        for (UINT sub = 0; sub < whole_chain; ++sub) {
            if (!osvgpu_copy_view_make(src, sub, &sv) || !osvgpu_copy_view_make(dst, sub, &dv) ||
                sv.width != dv.width || sv.height != dv.height || sv.bpp != dv.bpp || sv.compressed != dv.compressed)
                return E_INVALIDARG;
        }
    } else if (depth) {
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
            !osvgpu_copy_view_make(dst,dst_sub,&dv) || sv.bpp!=dv.bpp || sv.compressed!=dv.compressed)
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
        if (sv.compressed) {
            if (!osvgpu_bc3_axis_valid(left, width, sv.width) ||
                !osvgpu_bc3_axis_valid(top, height, sv.height) ||
                !osvgpu_bc3_axis_valid(x, width, dv.width) ||
                !osvgpu_bc3_axis_valid(y, height, dv.height))
                return E_INVALIDARG;
            left /= OSVGPU_BC3_BLOCK_EXTENT;
            top /= OSVGPU_BC3_BLOCK_EXTENT;
            x /= OSVGPU_BC3_BLOCK_EXTENT;
            y /= OSVGPU_BC3_BLOCK_EXTENT;
            width = osvgpu_bc3_blocks(width);
            height = osvgpu_bc3_blocks(height);
        }
    }
    const BOOL same = src == dst;
    if ((same && src_sub == dst_sub) || (!same && src->allocation == dst->allocation))
        return E_INVALIDARG;
    status = osvgpu_submit_pending_render(device);
    if (FAILED(status)) return status;
    const UINT tiled = OSVGPU_UMD_RESOURCE_TILED_MIPS |
        (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    /* The packet carries allocation handles and uses their top-level pitches.
     * It copies between a tiled and a linear surface, or between two flip
     * primaries, which are linear: DWM brings a back buffer up to date that
     * way, and on the CPU the first lock waited for the frame. The miniport
     * refuses other pairs, which would remove the device. */
    const BOOL primaries = device->flip_copy && src->scanout_primary && dst->scanout_primary &&
        !(src->desc.flags | dst->desc.flags) && !sv.tiled && !dv.tiled;
    const BOOL linear_pitches = !(((sv.tiled ? 0 : sv.pitch) | (dv.tiled ? 0 : dv.pitch)) %
        OSVGPU_TWOD_PITCH_ALIGNMENT);
#if OSVGPU_INTERNAL_FAST_READBACK
    /* Queue a snapshot now, while the source is owned by the caller. VidMm
     * orders the two allocation references; a subsequent staging Map locks
     * the destination and observes its write fence (including DONOTWAIT). */
    if (device->gpu_color_copy && device->context_created && device->adapter &&
        (device->adapter->adapter_info.features3 & OSVGPU_UMD_FEATURE3_LINEAR_COLOR_COPY) &&
        src->usage == D3D10_DDI_USAGE_DEFAULT && dst->usage == D3D10_DDI_USAGE_STAGING &&
        dst->map_flags == D3D10_DDI_CPU_ACCESS_READ && dst->pixels &&
        !src_sub && !dst_sub && !linear_chain && !whole_chain && !depth && !stencil_stage &&
        !src->texture_1d && !src->linear_mip_count && !dst->linear_mip_count &&
        !dst->desc.flags && (!src->desc.flags || src->desc.flags == tiled) &&
        OSVGPU_ESCAPE_FORMAT_IS_RGBA8(src->desc.format) && linear_pitches &&
        src->desc.width <= 65535 && src->desc.height <= 65535 &&
        dst->desc.width <= 65535 && dst->desc.height <= 65535) {
        /* ResourceCopyRegion passes its validated rectangle here too. Both
         * paths submit before returning, while the source still belongs to
         * this frame. */
        const LONGLONG submit_begin = osvgpu_upload_sample(timing->begin);
        status = osvgpu_submit_color_copy(device, src, dst, left, top, x, y, width, height);
        if (SUCCEEDED(status)) {
            timing->copy_ticks = osvgpu_upload_sample(submit_begin) - submit_begin;
            timing->staging_gpu = TRUE;
            return status;
        }
        /* Prior work was submitted above. Only this rejected packet could
         * still be pending. Never replay it after the CPU fallback. A shared
         * allocation can lack an aperture mapping even after a residency retry. */
        osvgpu_cancel_render_for_allocation(device, dst->allocation);
        if (status != E_INVALIDARG && status != DXGI_ERROR_UNSUPPORTED) return status;
    }
#endif
    if (linear_pitches && !linear_chain && !whole_chain && !depth && OSVGPU_ESCAPE_FORMAT_IS_RGBA8(src->desc.format) && device->gpu_color_copy && device->context_created &&
        (primaries || (sv.tiled != dv.tiled && (src->desc.flags | dst->desc.flags) == tiled)) &&
        !src_sub && !dst_sub && sv.pitch == src->desc.pitch && dv.pitch == dst->desc.pitch &&
        src->usage == D3D10_DDI_USAGE_DEFAULT && dst->usage == D3D10_DDI_USAGE_DEFAULT)
        return osvgpu_submit_color_copy(device, src, dst, left, top, x, y, width, height);
#if OSVGPU_INTERNAL_DESKTOP_DUPLICATION
    /* Capture clients retain a frame in their own DEFAULT texture before
     * releasing it to DXGI. Queue the read and write as allocation references
     * while the frame is owned, using the existing linear BGRA 2D packet. */
    if (linear_pitches && !linear_chain && !whole_chain && !depth &&
        !src_sub && !dst_sub && !src->texture_1d &&
        !src->linear_mip_count && !dst->linear_mip_count &&
        !src->desc.flags && !dst->desc.flags && !sv.base && !dv.base &&
        sv.pitch == src->desc.pitch && dv.pitch == dst->desc.pitch &&
        src->desc.format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM &&
        src->usage == D3D10_DDI_USAGE_DEFAULT && dst->usage == D3D10_DDI_USAGE_DEFAULT &&
        (src->pitch_origin == OSVGPU_PITCH_OPEN_UMD ||
         src->pitch_origin == OSVGPU_PITCH_OPEN_STANDARD ||
         src->pitch_origin == OSVGPU_PITCH_OPEN_PRIMARY) &&
        dst->pitch_origin == OSVGPU_PITCH_CREATE && dst->pixels &&
        !dst->presentable && !dst->scanout_primary && !dst->misc_flags &&
        device->gpu_color_copy && device->context_created && device->adapter &&
        (device->adapter->adapter_info.features3 & OSVGPU_UMD_FEATURE3_LINEAR_COLOR_COPY)) {
        status = osvgpu_submit_color_copy(device, src, dst, left, top, x, y, width, height);
        if (SUCCEEDED(status))
            return status;
        /* An opened surface can lack a usable GPU mapping. Retire only the
         * refused submission before the synchronized CPU fallback. */
        osvgpu_cancel_render_for_allocation(device, dst->allocation);
        if (status != E_INVALIDARG && status != DXGI_ERROR_UNSUPPORTED)
            return status;
    }
#endif
    /* From linear texels the CPU can read without a lock into a texture the
     * GPU has been given: queue the copy rather than wait for it. */
    if (!linear_chain && !whole_chain && !depth && !stencil_stage && !same &&
        !sv.compressed && !dv.compressed && !sv.tiled && sv.bpp == 4u && dv.bpp == 4u &&
        src->desc.format == dst->desc.format && osvgpu_cpu_owned(src)) {
        status = osvgpu_upload_through_ring(device, dst, dst_sub, x, y, width, height,
            (const BYTE *)src->pixels + sv.base + (SIZE_T)top * sv.pitch +
                (SIZE_T)left * 4u, sv.pitch);
        if (status != S_FALSE) {
#if OSVGPU_DDI_TRACE
            osvgpu_trace_status("379 copy ring status", status);
#endif
            return status;
        }
    }
    #if OSVGPU_DDI_TRACE
    osvgpu_trace_status("379 copy lock src gpu_referenced", src->gpu_referenced);
    osvgpu_trace_status("379 copy lock dst gpu_referenced", dst->gpu_referenced);
#endif
    if (trace_start && !QueryPerformanceCounter(&before_lock)) trace_start = 0;
    LONGLONG copy_begin = 0;
    src_lock.hAllocation = src->allocation;
    src_lock.Flags.LockEntire = TRUE; src_lock.Flags.ReadOnly = !same;
    if (osvgpu_cpu_owned(src)) {
        src_lock.pData = src->pixels;
    } else {
        const LONGLONG lock_begin = osvgpu_upload_sample(timing->begin);
        status = device->callbacks->pfnLockCb(device->runtime_device.handle, &src_lock);
        timing->lock_ticks = osvgpu_upload_sample(lock_begin) - lock_begin;
        if (FAILED(status)) return status;
        locked[locks++] = src_lock.hAllocation;
    }
    if (!src_lock.pData) { status = E_FAIL; goto release; }
    if (same) {
        /* Distinct subresources of this validated layout occupy disjoint storage. */
        dst_lock.pData = src_lock.pData;
    } else {
        dst_lock.hAllocation = dst->allocation;
        dst_lock.Flags.LockEntire = TRUE; dst_lock.Flags.WriteOnly = TRUE;
        if (osvgpu_cpu_owned(dst)) {
            dst_lock.pData = dst->pixels;
        } else {
            const LONGLONG lock_begin = osvgpu_upload_sample(timing->begin);
            status = device->callbacks->pfnLockCb(device->runtime_device.handle, &dst_lock);
            timing->lock_ticks += osvgpu_upload_sample(lock_begin) - lock_begin;
            if (FAILED(status)) goto release;
            locked[locks++] = dst_lock.hAllocation;
        }
        if (!dst_lock.pData) { status = E_FAIL; goto release; }
    }
    if (trace_start && !QueryPerformanceCounter(&after_lock)) trace_start = 0;
#if OSVGPU_DDI_TRACE
    osvgpu_trace_bgra_read(L"copy-cpu", src, dst, src_lock.hAllocation,
        src_sub, NULL, 0, 0);
#endif
    copy_begin = osvgpu_upload_sample(timing->begin);
    if (linear_chain) {
        for (UINT slice = 0; slice < src->linear_array_size; ++slice) {
            const SIZE_T slice_base = (SIZE_T)slice * linear_layout.bytes;
            for (UINT mip = 0; mip < linear_layout.count; ++mip) {
                const struct osvgpu_mip_level *level = &linear_layout.levels[mip];
                for (UINT row = 0; row < level->height; ++row) {
                    const SIZE_T offset = slice_base + level->offset + (SIZE_T)row * level->row_bytes;
                    memcpy((BYTE *)dst_lock.pData + offset,
                        (const BYTE *)src_lock.pData + offset, (SIZE_T)level->width * linear_texel);
                }
            }
        }
    } else if (color_msaa) {
        memcpy(dst_lock.pData, src_lock.pData, src->desc.allocation_bytes);
    } else if (depth && !stencil_stage) {
        memcpy(dst_lock.pData,src_lock.pData,depth_layout.bytes);
    } else if (whole_chain) {
        for (UINT sub = 0; sub < whole_chain; ++sub) {
            if (!osvgpu_copy_view_make(src, sub, &sv) || !osvgpu_copy_view_make(dst, sub, &dv)) {
                status = E_INVALIDARG;
                break;
            }
            status = osvgpu_copy_rectangle(&sv, &dv, src_lock.pData, dst_lock.pData,
                0, 0, 0, 0, sv.compressed ? osvgpu_bc3_blocks(sv.width) : sv.width,
                sv.compressed ? osvgpu_bc3_blocks(sv.height) : sv.height);
            if (FAILED(status)) break;
        }
    } else {
        status = osvgpu_copy_rectangle(&sv, &dv, src_lock.pData, dst_lock.pData,
            left, top, x, y, width, height);
    }
    if (trace_start && !QueryPerformanceCounter(&after_copy)) trace_start = 0;
release:
    if (copy_begin)
        timing->copy_ticks = osvgpu_upload_sample(copy_begin) - copy_begin;
    /* Release every successful lock, including successful locks with NULL
     * mappings and failures of the second lock. Keep the first failure. */
    unlock.NumAllocations = locks; unlock.phAllocations = locked;
    released = locks ?
        device->callbacks->pfnUnlockCb(device->runtime_device.handle, &unlock) : S_OK;
    if (trace_start && SUCCEEDED(status) && SUCCEEDED(released) &&
        QueryPerformanceCounter(&after_unlock) && QueryPerformanceFrequency(&frequency)) {
        WCHAR line[320];
        int length = _snwprintf(line, ARRAYSIZE(line),
            L"osvgpu-readback-cpu-v1 qpc_hz=%lld prepare_ticks=%lld lock_ticks=%lld "
            L"copy_ticks=%lld unlock_ticks=%lld locks=%u origin=%u tiled=%u src_pitch=%u dst_pitch=%u",
            frequency.QuadPart, before_lock.QuadPart - trace_start,
            after_lock.QuadPart - before_lock.QuadPart, after_copy.QuadPart - after_lock.QuadPart,
            after_unlock.QuadPart - after_copy.QuadPart, locks, (UINT)src->pitch_origin,
            (UINT)sv.tiled, sv.pitch, dv.pitch);
        if (length > 0 && (UINT)length < ARRAYSIZE(line))
            EventWriteString(osvgpu_present_trace_handle, 4, OSVGPU_UPLOAD_KEYWORD, line);
    }
    if (stencil_stage)
        dst->stencil_snapshot_valid = SUCCEEDED(status) && SUCCEEDED(released);
    return FAILED(status) ? status : released;
}

static HRESULT osvgpu_copy_now(osvgpu_umd_device *device,
    osvgpu_umd_resource *dst, UINT dst_sub, UINT x, UINT y, UINT z,
    osvgpu_umd_resource *src, UINT src_sub, const D3D10_DDI_BOX *box, BOOL linear_chain, UINT whole_chain)
{
    struct osvgpu_copy_timing timing = { .begin = osvgpu_upload_begin() };
    const BOOL dst_used = dst && dst->gpu_referenced, src_used = src && src->gpu_referenced;
    const UINT64 gpu_copies = device ? device->gpu_copies : 0;
    const HRESULT status = osvgpu_copy_impl(device, dst, dst_sub, x, y, z, src, src_sub,
        box, linear_chain, whole_chain, &timing);
#if OSVGPU_DDI_TRACE
    if (dst && src)
        osvgpu_trace_opened_write(1, dst,
            box ? (UINT)(box->right - box->left) : src->desc.width,
            box ? (UINT)(box->bottom - box->top) : src->desc.height,
            device && device->gpu_copies != gpu_copies);
#endif
    if (timing.begin && dst && src)
        osvgpu_upload_end_timed(timing.begin, timing.staging_gpu ? "copy-stage-gpu" :
            device && device->gpu_copies != gpu_copies ? "copy-gpu" : "copy",
            dst, dst_used, src, src_used,
            box ? (UINT)(box->right - box->left) : src->desc.width,
            box ? (UINT)(box->bottom - box->top) : src->desc.height, status,
            timing.lock_ticks, timing.copy_ticks);
    return status;
}

static HRESULT osvgpu_copy_region_now(osvgpu_umd_device *device,
    osvgpu_umd_resource *dst, UINT dst_sub, UINT x, UINT y, UINT z,
    osvgpu_umd_resource *src, UINT src_sub, const D3D10_DDI_BOX *box)
{
    return osvgpu_copy_now(device, dst, dst_sub, x, y, z, src, src_sub, box, FALSE, 0);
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
    if (device && device->predicate_skip) return;
    osvgpu_umd_resource *destination = osvgpu_resource_from_handle(dst);
    if (destination && destination->device == device &&
        destination->format == DXGI_FORMAT_R24G8_TYPELESS) {
        destination->stencil_snapshot_valid = FALSE;
        osvgpu_copy_result(device, E_INVALIDARG);
        return;
    }
    osvgpu_copy_result(device, osvgpu_copy_region_now(device,
        destination, dst_sub, x, y, z, osvgpu_resource_from_handle(src), src_sub, box));
}

static void APIENTRY osvgpu_copy_resource(D3D10DDI_HDEVICE h,
    D3D10DDI_HRESOURCE dst_h, D3D10DDI_HRESOURCE src_h)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(h);
    if (device && device->predicate_skip) return;
    osvgpu_umd_resource *dst = osvgpu_resource_from_handle(dst_h);
    osvgpu_umd_resource *src = osvgpu_resource_from_handle(src_h);
    HRESULT status = E_INVALIDARG;
#if OSVGPU_INTERNAL_PLANE_VIEWS
    if ((src && osvgpu_planar(src->format)) || (dst && osvgpu_planar(dst->format)) ||
        (src && dst && src->plane_storage && dst->plane_storage)) {
        osvgpu_copy_result(device, osvgpu_plane_copy(device,dst,src));
        return;
    }
#elif OSVGPU_INTERNAL_D3D11_DDI
    if ((src && src->format == DXGI_FORMAT_NV12) || (dst && dst->format == DXGI_FORMAT_NV12)) {
        if (src && dst && src->device == device && dst->device == device &&
            src->format == dst->format && !src->mapped && !dst->mapped &&
            src->desc.width == dst->desc.width && src->desc.height == dst->desc.height &&
            src->desc.allocation_bytes == dst->desc.allocation_bytes) {
            if (src != dst) memcpy(dst->pixels,src->pixels,src->desc.allocation_bytes);
            status=S_OK;
        }
        osvgpu_copy_result(device,status);
        return;
    }
#endif
    if (dst && dst->device == device && dst->format == DXGI_FORMAT_R24G8_TYPELESS)
        dst->stencil_snapshot_valid = FALSE;
    if (src && dst && src->desc.width == dst->desc.width && src->desc.height == dst->desc.height) {
        const UINT sc = src->linear_mip_count ? src->linear_mip_count :
            max(1u, osvgpu_umd_mip_count(src->desc.flags));
        const UINT dc = dst->linear_mip_count ? dst->linear_mip_count :
            max(1u, osvgpu_umd_mip_count(dst->desc.flags));
        const UINT slices = max(1u, max(src->linear_array_size, osvgpu_umd_layer_count(src->desc.flags)));
        const UINT dst_slices = max(1u, max(dst->linear_array_size, osvgpu_umd_layer_count(dst->desc.flags)));
        if (sc == dc && slices == dst_slices) {
            if ((src->desc.flags | dst->desc.flags) &
                (OSVGPU_UMD_RESOURCE_TILED_ARRAY | OSVGPU_UMD_RESOURCE_BC_MASK)) {
                status = osvgpu_copy_now(device, dst, 0, 0, 0, 0, src, 0, NULL, FALSE, sc * slices);
            } else if (sc * slices > 1 && src->linear_mip_count && dst->linear_mip_count &&
                !src->desc.flags && !dst->desc.flags && !src->presentable && !dst->presentable) {
                status = osvgpu_copy_now(device, dst, 0, 0, 0, 0, src, 0, NULL, TRUE, 0);
            } else {
                for (UINT sub = 0; sub < sc * slices; ++sub) {
                    status = osvgpu_copy_region_now(device, dst, sub, 0, 0, 0, src, sub, NULL);
                    if (FAILED(status)) break;
                }
            }
        }
    }
    osvgpu_copy_result(device, status);
}

/* The backing stores encoded bytes. Quantize the linear average by
 * comparing it with the decoded midpoints of adjacent sRGB codes. */
static BYTE osvgpu_srgb_resolve_channel(UINT64 sum, const UINT64 midpoints[255], UINT slack)
{
    UINT low = 0, high = 255;
    while (low < high) {
        const UINT mid = (low + high) / 2;
        if (sum + slack < midpoints[mid]) high = mid;
        else low = mid + 1;
    }
    return (BYTE)low;
}

static int osvgpu_resolve_rgba8_channels(const osvgpu_umd_resource_desc *src_desc,
    const BYTE *src, const osvgpu_umd_resource_desc *dst_desc, BYTE *dst, BOOL bgra, BOOL srgb)
{
    struct osvgpu_mip_layout samples, tiled;
    osvgpu_umd_resource_desc same_layout = *dst_desc;
    same_layout.format = src_desc->format;
    if (!OSVGPU_ESCAPE_FORMAT_IS_RGBA8(src_desc->format) ||
        osvgpu_color_msaa_resolve_layout(src_desc, &same_layout, &samples, &tiled))
        return -1;
    const UINT count = osvgpu_color_samples(src_desc->flags);
    /* Fixed-point sums are permutation invariant. Allow the accumulated
     * rounding error of the inputs and midpoint when breaking exact ties. */
    const double scale = 0x1p48;
    UINT64 decoded[256], midpoints[255];
    for (UINT i = 0; srgb && i < 256; ++i)
        decoded[i] = (UINT64)(osvgpu_srgb_to_linear(i / 255.0) * scale + 0.5);
    for (UINT i = 0; srgb && i < 255; ++i)
        midpoints[i] = (UINT64)(osvgpu_srgb_to_linear((i + 0.5) / 255.0) * count * scale + 0.5);
    for (UINT y = 0; y < dst_desc->height; ++y) {
        for (UINT x = 0; x < dst_desc->width; ++x) {
            UINT offset;
            if (osvgpu_color_msaa_resolve_offset(dst_desc, &tiled, x, y, 4, &offset))
                return -1;
            UINT64 rgb[3] = {0};
            UINT alpha = 0;
            for (UINT sample = 0; sample < count; ++sample) {
                UINT src_offset;
                if (osvgpu_color_msaa_sample_offset(&samples, x, y, sample, count, &src_offset))
                    return -1;
                for (UINT channel = 0; channel < 3; ++channel)
                    rgb[channel] += srgb ? decoded[src[src_offset + channel]] : src[src_offset + channel];
                alpha += src[src_offset + 3];
            }
            for (UINT channel = 0; channel < 3; ++channel)
                dst[offset + (bgra ? 2u - channel : channel)] = srgb ?
                    osvgpu_srgb_resolve_channel(rgb[channel], midpoints, count / 2 + 1) : (BYTE)((rgb[channel] + count / 2) / count);
            dst[offset + 3] = (BYTE)((alpha + count / 2) / count);
        }
    }
    return 0;
}

/* Blocking locks order the resolve after rendering and keep the destination
 * locked until the final encoded bytes have been written. */
static HRESULT osvgpu_resolve_color_msaa_mapped(osvgpu_umd_device *device,
    osvgpu_umd_resource *src, osvgpu_umd_resource *dst, BOOL srgb, BOOL bgra)
{
    HRESULT status;
    D3DDDICB_LOCK read = {0}, write = {0};
    D3DKMT_HANDLE locked[2];
    UINT count = 0;
    if (!device->callbacks || !device->callbacks->pfnLockCb ||
        !device->callbacks->pfnUnlockCb)
        return DXGI_ERROR_UNSUPPORTED;
    status = osvgpu_submit_pending_render(device);
    if (FAILED(status)) goto done;

    read.hAllocation = src->allocation;
    read.Flags.LockEntire = read.Flags.ReadOnly = TRUE;
    status = device->callbacks->pfnLockCb(device->runtime_device.handle, &read);
    if (FAILED(status)) goto done;
    locked[count++] = read.hAllocation;
    if (!read.pData) { status = E_FAIL; goto release; }

    write.hAllocation = dst->allocation;
    write.Flags.LockEntire = write.Flags.WriteOnly = TRUE;
    status = device->callbacks->pfnLockCb(device->runtime_device.handle, &write);
    if (FAILED(status)) goto release;
    locked[count++] = write.hAllocation;
    const ULONG_PTR a = (ULONG_PTR)read.pData, b = (ULONG_PTR)write.pData;
    if (!b || (a <= b ? b - a < src->desc.allocation_bytes :
                        a - b < dst->desc.allocation_bytes) ||
        (src->desc.format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT ?
         osvgpu_rgba16f_msaa_resolve(&src->desc, read.pData, &dst->desc, write.pData) :
         (srgb || dst->desc.flags) ? osvgpu_resolve_rgba8_channels(&src->desc, read.pData, &dst->desc, write.pData, bgra, srgb) :
         osvgpu_rgba8_msaa_resolve(&src->desc, read.pData, &dst->desc, write.pData)))
        status = E_FAIL;
release:;
    D3DDDICB_UNLOCK unlock = {0};
    unlock.NumAllocations = count;
    unlock.phAllocations = locked;
    HRESULT released = device->callbacks->pfnUnlockCb(device->runtime_device.handle, &unlock);
    if (SUCCEEDED(status)) status = released;
done:
    return status;
}

/* Resolve the internal color layout to an explicitly supplied texture. */
static void APIENTRY osvgpu_resolve_subresource(D3D10DDI_HDEVICE h,
    D3D10DDI_HRESOURCE dst_h, UINT dst_sub, D3D10DDI_HRESOURCE src_h,
    UINT src_sub, DXGI_FORMAT format)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(h);
    if (device && device->predicate_skip) return;
    osvgpu_umd_resource *src = osvgpu_resource_from_handle(src_h);
    osvgpu_umd_resource *dst = osvgpu_resource_from_handle(dst_h);
    HRESULT status = DXGI_ERROR_UNSUPPORTED;
    const BOOL srgb = osvgpu_rgba8_is_srgb(format);
    /* The 4x and 1x allocations hold the same channel order, and both
     * reductions work on bytes in place, so none of them swaps channels. */
    const UINT storage = osvgpu_rgba8_storage_format(format);
    const BOOL fp16 = format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    const UINT samples = src ? osvgpu_color_samples(src->desc.flags) : 1;
    const BOOL discard_source = srgb && src && src->presentable;
    const UINT allowed_src_misc = discard_source ? D3D10_DDI_RESOURCE_MISC_DISCARD_ON_PRESENT : 0u;
    const UINT tiled_one_mip = OSVGPU_UMD_RESOURCE_TILED_MIPS |
        (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    if (!device || !device->qualify_rgba8_4x || !src || !dst ||
        src->device != device || dst->device != device ||
        !src->allocated || !dst->allocated || src->allocation == dst->allocation ||
        src->mapped || dst->mapped || !src->allocation || !dst->allocation ||
        src->usage != D3D10_DDI_USAGE_DEFAULT || (src->presentable && !discard_source) ||
        (src->misc_flags & ~allowed_src_misc) ||
        dst->usage != D3D10_DDI_USAGE_DEFAULT || dst->presentable ||
        (dst->misc_flags & ~D3D10_DDI_RESOURCE_MISC_SHARED) ||
        src_sub || dst_sub ||
        (!osvgpu_4x_color_dxgi_format(format) && !(fp16 && osvgpu_extended_msaa_capable(device))) ||
        src->format != format || dst->format != format ||
        src->desc.format != storage || dst->desc.format != storage ||
        samples == 1 || (samples == 8 && !osvgpu_extended_msaa_capable(device)) ||
        (dst->desc.flags && dst->desc.flags != tiled_one_mip) ||
        (srgb && (dst->linear_mip_count || dst->linear_array_size)) ||
        src->desc.width != dst->desc.width || src->desc.height != dst->desc.height ||
        !osvgpu_color_msaa_backing_matches(storage, src->desc.width, src->desc.height,
            src->desc.pitch, src->desc.allocation_bytes, samples))
        goto done;
    status = osvgpu_resolve_color_msaa_mapped(device, src, dst, srgb, FALSE);
done:
    osvgpu_copy_result(device, status);
}

/* DXGI supplies the destination. Resolve the full surface in one write;
 * an UNORM destination still receives encoded sRGB presentation bytes. */
/* A Resolve|Present Blt writes its destination with the CPU under a lock. The
 * caller chooses that surface. One from OpenResource, whatever its origin, is
 * taken like one of the device's own, as the plain DXGI Blt takes it: neither
 * looks at the origin (card #262, test_umd_opened_trace). OpenResource has
 * checked that the surface's rows lie within the allocation its description
 * names, and the checks below require the source's size and the whole surface. */
static HRESULT osvgpu_dxgi_resolve_present(DXGI_DDI_ARG_BLT *args, osvgpu_umd_device *device)
{
    osvgpu_umd_resource *src = osvgpu_resource_from_handle(
        (D3D10DDI_HRESOURCE){(void *)args->hSrcResource});
    osvgpu_umd_resource *dst = osvgpu_dxgi_resource(args->hDstResource, device);
    if (!src || src->device != device || !src->allocated || !dst ||
        !src->allocation || !dst->allocation || src->allocation == dst->allocation)
        return E_INVALIDARG;

    const BOOL bgra = dst->desc.format == DXGI_FORMAT_B8G8R8A8_UNORM;
    const DXGI_FORMAT unorm = bgra ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
    const DXGI_FORMAT srgb = bgra ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    /* Resolve | Present, with Convert required for a channel-order change. */
    if (!device->qualify_rgba8_4x || !args->Flags.Present || (args->Flags.Value & ~0x0bu) ||
        (bgra && !args->Flags.Convert) ||
        args->Rotate != DXGI_DDI_MODE_ROTATION_IDENTITY ||
        args->SrcSubresource || args->DstSubresource || args->DstLeft || args->DstTop ||
        args->DstRight != dst->desc.width || args->DstBottom != dst->desc.height ||
        src->desc.width != dst->desc.width || src->desc.height != dst->desc.height ||
        src->mapped || dst->mapped || !src->presentable ||
        src->usage != D3D10_DDI_USAGE_DEFAULT || dst->usage != D3D10_DDI_USAGE_DEFAULT ||
        (src->misc_flags & ~D3D10_DDI_RESOURCE_MISC_DISCARD_ON_PRESENT) ||
        (dst->misc_flags & ~D3D10_DDI_RESOURCE_MISC_SHARED) ||
        src->format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
        src->desc.format != DXGI_FORMAT_R8G8B8A8_UNORM ||
        src->desc.flags != OSVGPU_UMD_RESOURCE_RGBA8_4X ||
        dst->desc.format != unorm || (dst->format != unorm && dst->format != srgb) ||
        dst->desc.flags || dst->linear_mip_count || dst->linear_array_size ||
        !osvgpu_dxgi_blt_layout_valid(&dst->desc) ||
        !osvgpu_rgba8_4x_backing_matches(src->desc.width, src->desc.height,
            src->desc.pitch, src->desc.allocation_bytes))
        return DXGI_ERROR_UNSUPPORTED;

    return osvgpu_resolve_color_msaa_mapped(device, src, dst, TRUE, bgra);
}
