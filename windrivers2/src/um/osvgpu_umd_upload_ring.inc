/* SPDX-License-Identifier: MIT */
/* Uploads into a texture the GPU has been given (card #109), included by
 * osvgpu_umd_stub.c.
 *
 * A lock of such a texture waits for all work the context has queued. Instead
 * the new texels go into one of a few private pitch-linear surfaces and the 2D
 * engine copies them into the block-linear texture. The copy is queued on the
 * same context, so draws made before the upload still see the old texels and
 * draws made after it see the new ones. A surface is written again only after
 * an event queued behind its copy has signalled; the CPU waits only when every
 * surface of the ring still has a copy outstanding, and then for the oldest.
 *
 * Covered: single-mip RGBA8 and BGRA8 textures of default usage, each level of
 * a block-linear mip chain of them without array layers, and each subresource
 * of a tiled array of them where the miniport copies into a level
 * (OSVGPU_UMD_FEATURE3_COLOR_LEVEL_COPY), in rectangles
 * of any size (one larger than a surface is copied as several pieces of at
 * most one surface each, card #118): block-linear ones, and pitch-linear ones where
 * the miniport copies between two linear surfaces
 * (OSVGPU_UMD_FEATURE3_LINEAR_COLOR_COPY), including single-level R8 and A8
 * through NV902D Y8 without widening, and, where it also writes BGRX8 that way
 * (OSVGPU_UMD_FEATURE3_BGRX_COLOR_COPY), single-level pitch-linear BGRX8
 * textures, from a BGRA8 surface (card #179), and, with
 * OSVGPU_UMD_FEATURE3_BGRX_LEVEL_COPY too, each level of a block-linear BGRX8
 * UNORM chain (card #250). Everything else takes the runtime's lock as
 * before. */

#define OSVGPU_UPLOAD_TEXEL_BYTES(format) \
    ((format) == OSVGPU_ESCAPE_FORMAT_R8_UNORM || \
     (format) == OSVGPU_ESCAPE_FORMAT_A8_UNORM ? 1u : 4u)
#define OSVGPU_UPLOAD_PITCH(format) (OSVGPU_UPLOAD_WIDTH * OSVGPU_UPLOAD_TEXEL_BYTES(format))
#define OSVGPU_UPLOAD_BYTES(format) (OSVGPU_UPLOAD_PITCH(format) * OSVGPU_UPLOAD_HEIGHT)

static void osvgpu_upload_drop(osvgpu_umd_upload_slot *slot)
{
    if (slot->surface) {
        /* Deallocation does not free pages the GPU may still read (#54). */
        osvgpu_release_internal_buffer(slot->surface);
        HeapFree(GetProcessHeap(), 0, slot->surface);
    }
    if (slot->retired) CloseHandle(slot->retired);
    memset(slot, 0, sizeof(*slot));
}

static void osvgpu_upload_release(osvgpu_umd_device *device)
{
    for (UINT ring = 0; ring < ARRAYSIZE(device->upload_rings); ++ring)
        for (UINT i = 0; i < OSVGPU_UPLOAD_SLOTS; ++i)
            osvgpu_upload_drop(&device->upload_rings[ring].slot[i]);
}

static HRESULT osvgpu_upload_surface(osvgpu_umd_device *device, UINT format,
                                     osvgpu_umd_resource **out)
{
    if (!device->callbacks->pfnAllocateCb || !device->callbacks->pfnDeallocateCb)
        return DXGI_ERROR_UNSUPPORTED;
    osvgpu_umd_resource *surface =
        HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*surface));
    if (!surface) return E_OUTOFMEMORY;
    surface->pixels = VirtualAlloc(NULL, OSVGPU_UPLOAD_BYTES(format), MEM_RESERVE | MEM_COMMIT,
                                   PAGE_READWRITE);
    if (!surface->pixels) {
        HeapFree(GetProcessHeap(), 0, surface);
        return E_OUTOFMEMORY;
    }
    surface->magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
    surface->device = device;
    surface->usage = D3D10_DDI_USAGE_DEFAULT;
    surface->desc = (osvgpu_umd_resource_desc){
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(surface->desc), .width = OSVGPU_UPLOAD_WIDTH,
        .height = OSVGPU_UPLOAD_HEIGHT, .pitch = OSVGPU_UPLOAD_PITCH(format), .format = format,
        .allocation_bytes = OSVGPU_UPLOAD_BYTES(format),
        .user_address = (UINT64)(ULONG_PTR)surface->pixels,
    };
    const HRESULT status = osvgpu_allocate_internal_buffer(surface);
    if (FAILED(status)) {
        /* An allocation that failed to become resident still has an owner. */
        if (surface->allocated) osvgpu_release_internal_buffer(surface);
        HeapFree(GetProcessHeap(), 0, surface);
        return status;
    }
    *out = surface;
    return S_OK;
}

/* A texture without a layout flag is pitch-linear. */
static BOOL osvgpu_upload_linear_target(const osvgpu_umd_device *device,
    const osvgpu_umd_resource *dst)
{
    return !dst->desc.flags && !dst->linear_mip_count && !dst->texture_1d &&
        !(dst->desc.pitch % OSVGPU_TWOD_PITCH_ALIGNMENT) && device->adapter &&
        (device->adapter->adapter_info.features3 & OSVGPU_UMD_FEATURE3_LINEAR_COLOR_COPY);
}

/* Whether dst is a block-linear mip chain or tiled array whose levels the
 * miniport copies into; *layout is then its layout. */
static BOOL osvgpu_upload_chain_target(const osvgpu_umd_device *device,
    const osvgpu_umd_resource *dst, struct osvgpu_mip_layout *layout)
{
    if (!device->adapter || !(device->adapter->adapter_info.features3 &
            OSVGPU_UMD_FEATURE3_COLOR_LEVEL_COPY))
        return FALSE;
    if (dst->desc.flags & OSVGPU_UMD_RESOURCE_TILED_ARRAY)
        return OSVGPU_ESCAPE_FORMAT_IS_RGBA8(dst->desc.format) &&
            !osvgpu_array_layout_from_resource(&dst->desc, layout);
    return dst->desc.version == OSVGPU_UMD_RESOURCE_VERSION &&
        osvgpu_umd_mip_count(dst->desc.flags) >= 2u &&
        !osvgpu_mip_layout_from_resource(dst->desc.format, dst->desc.width,
            dst->desc.height, dst->desc.pitch, dst->desc.allocation_bytes,
            dst->desc.flags, layout);
}

/* *chain is set when the copy has to name a level or array subresource. */
static BOOL osvgpu_upload_eligible(const osvgpu_umd_device *device,
    const osvgpu_umd_resource *dst, UINT subresource, UINT x, UINT y, UINT width,
    UINT height, BOOL *chain)
{
    if (!(device->direct_upload && device->gpu_color_copy && device->context_created &&
        device->callbacks && device->callbacks->pfnSignalSynchronizationObject2Cb &&
        dst->device == device && dst->allocated && !dst->mapped &&
        /* A shared surface or primary that was opened keeps the lock. It
         * carries none of the creator's misc or present flags, so the tests
         * below do not see it. */
        dst->pitch_origin != OSVGPU_PITCH_OPEN_UMD &&
        dst->pitch_origin != OSVGPU_PITCH_OPEN_STANDARD &&
        dst->pitch_origin != OSVGPU_PITCH_OPEN_PRIMARY &&
        /* A texture the GPU was never given is written directly. */
        dst->gpu_referenced && dst->usage == D3D10_DDI_USAGE_DEFAULT &&
        !dst->scanout_primary && !(dst->misc_flags & ~OSVGPU_LOCAL_MISC_FLAGS) &&
        !(dst->bind_flags & D3D10_DDI_BIND_PRESENT) && width && height))
        return FALSE;
    const BOOL bgrx = osvgpu_bgrx8_format(dst->desc.format);
    const BOOL a8 = dst->desc.format == OSVGPU_ESCAPE_FORMAT_A8_UNORM;
    const BOOL one_byte = dst->desc.format == OSVGPU_ESCAPE_FORMAT_R8_UNORM || a8;
    if (a8 && (!device->adapter || !(device->adapter->adapter_info.features3 &
            OSVGPU_UMD_FEATURE3_A8_COLOR_COPY)))
        return FALSE;
    if (one_byte ? !osvgpu_upload_linear_target(device, dst) :
        bgrx ? !(device->adapter && (device->adapter->adapter_info.features3 &
                     OSVGPU_UMD_FEATURE3_BGRX_COLOR_COPY)) :
               !OSVGPU_ESCAPE_FORMAT_IS_RGBA8(dst->desc.format))
        return FALSE;
    UINT level_width = dst->desc.width, level_height = dst->desc.height;
    struct osvgpu_mip_layout layout;
    /* A level of a BGRX8 chain needs a feature bit of its own. Only a UNORM
     * chain has a layout, so an sRGB one is no chain target. */
    *chain = !one_byte && (!bgrx || (device->adapter->adapter_info.features3 &
                  OSVGPU_UMD_FEATURE3_BGRX_LEVEL_COPY)) &&
        osvgpu_upload_chain_target(device, dst, &layout);
    if (*chain) {
        const BOOL array = (dst->desc.flags & OSVGPU_UMD_RESOURCE_TILED_ARRAY) != 0;
        const UINT level = array ? subresource % layout.count : subresource;
        if (subresource >= layout.count * (array ?
                osvgpu_umd_layer_count(dst->desc.flags) : 1u))
            return FALSE;
        level_width = layout.levels[level].width;
        level_height = layout.levels[level].height;
    } else if (subresource ||
        (!osvgpu_upload_linear_target(device, dst) &&
         (bgrx || dst->desc.flags != (OSVGPU_UMD_RESOURCE_TILED_MIPS |
                                      (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT))))) {
        return FALSE;
    }
    return x < level_width && width <= level_width - x &&
        y < level_height && height <= level_height - y;
}

/* Queues one piece of at most one surface. S_FALSE: no surface could be made,
 * nothing was queued, and the caller goes on as below. */
static HRESULT osvgpu_upload_piece(osvgpu_umd_device *device, osvgpu_umd_resource *dst,
    BOOL chain, UINT level, UINT x, UINT y, UINT width, UINT height, const BYTE *rows,
    SIZE_T row_pitch)
{
    /* BGRX8's bytes go through a BGRA8 surface. */
    const UINT format = osvgpu_bgrx8_format(dst->desc.format) ?
        OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM : dst->desc.format;
    const UINT texel_bytes = OSVGPU_UPLOAD_TEXEL_BYTES(format);
    osvgpu_umd_upload_ring *ring = &device->upload_rings[
        format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM ? 1u :
        (format == OSVGPU_ESCAPE_FORMAT_R8_UNORM ||
         format == OSVGPU_ESCAPE_FORMAT_A8_UNORM) ? 2u : 0u];
    osvgpu_umd_upload_slot *slot = &ring->slot[ring->next];
    if (slot->waiting) {
        osvgpu_umd_backing backing = {.retired = slot->retired, .waiting = TRUE};
        const HRESULT status = osvgpu_backing_wait(&backing, OSVGPU_RENAME_WAIT_MS);
        if (FAILED(status)) return status;
        slot->waiting = FALSE;
    }
    /* The slot is reusable only after the wait above. Its allocation's format
     * must match too: R8 and A8 share this ring but not a KMD allocation. */
    if (slot->surface && slot->surface->desc.format != format)
        osvgpu_upload_drop(slot);
    if (!slot->surface &&
        FAILED(osvgpu_upload_surface(device, format, &slot->surface)))
        return S_FALSE;
    for (UINT row = 0; row < height; ++row)
        memcpy((BYTE *)slot->surface->pixels + (SIZE_T)row * OSVGPU_UPLOAD_PITCH(format),
               rows + row * row_pitch, (SIZE_T)width * texel_bytes);
    HRESULT status = chain ?
        osvgpu_submit_level_copy(device, slot->surface, dst, level, x, y, width, height) :
        osvgpu_submit_color_copy(device, slot->surface, dst, 0, 0, x, y, width, height);
    if (FAILED(status)) {
        osvgpu_upload_drop(slot);
        return status;
    }
    osvgpu_umd_backing backing = {.retired = slot->retired};
    status = osvgpu_backing_retire(device, &backing);
    slot->retired = backing.retired;
    slot->waiting = backing.waiting;
    /* The copy is queued. Without its event the surface cannot be reused. */
    if (FAILED(status)) osvgpu_upload_drop(slot);
    ring->next = (ring->next + 1u) % OSVGPU_UPLOAD_SLOTS;
    return S_OK;
}

/* Puts rows of texels in the texture's own format at (x, y). The caller has
 * submitted pending work. A rectangle larger than one surface is queued as
 * pieces in row order; each piece is queued on the same context, so the
 * result is the same as one copy. S_FALSE: not for this path, nothing was
 * done, and the caller locks the texture. A piece that finds no surface after
 * earlier pieces were queued also returns S_FALSE: the caller then writes the
 * whole rectangle under its lock, after the queued pieces, which carry the same
 * texels, so the outcome is the same. */
static HRESULT osvgpu_upload_through_ring(osvgpu_umd_device *device,
    osvgpu_umd_resource *dst, UINT subresource, UINT x, UINT y, UINT width,
    UINT height, const BYTE *rows, SIZE_T row_pitch)
{
    BOOL chain;
    if (!osvgpu_upload_eligible(device, dst, subresource, x, y, width, height, &chain))
        return S_FALSE;
    for (UINT top = 0; top < height; top += OSVGPU_UPLOAD_HEIGHT) {
        const UINT piece_height = height - top < OSVGPU_UPLOAD_HEIGHT ?
            height - top : OSVGPU_UPLOAD_HEIGHT;
        for (UINT left = 0; left < width; left += OSVGPU_UPLOAD_WIDTH) {
            const UINT piece_width = width - left < OSVGPU_UPLOAD_WIDTH ?
                width - left : OSVGPU_UPLOAD_WIDTH;
            const HRESULT status = osvgpu_upload_piece(device, dst, chain, subresource,
                x + left, y + top, piece_width, piece_height,
                rows + top * row_pitch +
                    (SIZE_T)left * OSVGPU_UPLOAD_TEXEL_BYTES(dst->desc.format), row_pitch);
            if (status != S_OK) return status;
        }
    }
    return S_OK;
}
