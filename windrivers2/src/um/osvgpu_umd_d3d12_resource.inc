#include "osvgpu/mip_layout.h"
/* Linear, pinned backing for the D3D12 clear and copy bring-up. Heap and
 * resource private storage belong to the runtime. Each live handle owns a
 * reference to the separately allocated backing. */
#include "osvgpu/interop_backing.h"
#define OSVGPU_D3D12_RESOURCE_ALIGNMENT 65536u
#define OSVGPU_D3D12_ROW_ALIGNMENT 256u

struct osvgpu_d3d12_heap_backing {
    struct osvgpu_d3d12_device *device;
    struct osvgpu_d3d12_heap_backing *retained_next;
    struct osvgpu_d3d12_heap_backing *pool_next;
    volatile LONG references;
    BYTE *memory;
    D3DKMT_HANDLE allocation;
    HANDLE runtime_resource;
    UINT mapped_bytes;
    D3DKMT_HANDLE paging_queue;
    D3DGPU_VIRTUAL_ADDRESS address;
    UINT bytes;
#if OSVGPU_INTERNAL_D3D12_LINEAR_RESOURCES
    UINT heap_categories;
#endif
    D3D12DDI_CPU_PAGE_PROPERTY cpu_property;
};

struct osvgpu_d3d12_heap {
    struct osvgpu_d3d12_heap_backing *backing;
};

struct osvgpu_d3d12_resource {
    struct osvgpu_d3d12_resource *next_buffer;
    struct osvgpu_d3d12_heap_backing *backing;
    UINT64 offset;
    UINT bytes;
    UINT resource_flags;
    UINT width;
    UINT height;
    UINT pitch;
    UINT gpu_flags;
    SRWLOCK pool_lock;
    struct osvgpu_d3d12_heap_backing *texture_pool;
    struct osvgpu_d3d12_heap_backing *scanout;
    DXGI_FORMAT format;
    D3D12DDI_RESOURCE_TYPE type;
};

/* The callers bound bytes before narrowing. Widen before rounding. */
static UINT64 osvgpu_d3d12_align_bytes(UINT bytes, UINT64 alignment)
{
    return ((UINT64)bytes + alignment - 1) & ~(alignment - 1);
}

static BOOL osvgpu_d3d12_color_format(DXGI_FORMAT format)
{
    return OSVGPU_ESCAPE_FORMAT_IS_RGBA8(format) || format == DXGI_FORMAT_R16G16B16A16_FLOAT ||
        format == DXGI_FORMAT_R32_FLOAT;
}

static UINT osvgpu_d3d12_storage_format(DXGI_FORMAT format)
{
    return format == DXGI_FORMAT_R32_FLOAT ? OSVGPU_STORAGE_FORMAT_R32_FLOAT_TARGET : (UINT)format;
}

#if OSVGPU_INTERNAL_D3D12_LINEAR_RESOURCES
/* A copy format describes bytes only. These layouts do not imply sample,
 * render target, or typed UAV support. */
static UINT osvgpu_d3d12_format_bytes(DXGI_FORMAT format, UINT *block_extent)
{
    *block_extent = 1;
    switch (format) {
    case DXGI_FORMAT_R8_UNORM:
        return 1;
    case DXGI_FORMAT_R8G8_UNORM:
    case DXGI_FORMAT_R16_UNORM:
    case DXGI_FORMAT_R16_FLOAT:
        return 2;
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R32_FLOAT:
        return 4;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
        return 8;
    case DXGI_FORMAT_BC1_UNORM:
    case DXGI_FORMAT_BC1_UNORM_SRGB:
    case DXGI_FORMAT_BC4_UNORM:
    case DXGI_FORMAT_BC4_SNORM:
        *block_extent = 4;
        return 8;
    case DXGI_FORMAT_BC2_UNORM:
    case DXGI_FORMAT_BC2_UNORM_SRGB:
    case DXGI_FORMAT_BC3_UNORM:
    case DXGI_FORMAT_BC3_UNORM_SRGB:
    case DXGI_FORMAT_BC5_UNORM:
    case DXGI_FORMAT_BC5_SNORM:
    case DXGI_FORMAT_BC6H_UF16:
    case DXGI_FORMAT_BC6H_SF16:
    case DXGI_FORMAT_BC7_UNORM:
    case DXGI_FORMAT_BC7_UNORM_SRGB:
        *block_extent = 4;
        return 16;
    default:
        return 0;
    }
}

static UINT osvgpu_d3d12_blocks(UINT texels, UINT block_extent)
{
    return texels / block_extent + (texels % block_extent != 0);
}

#define OSVGPU_D3D12_HEAP_CATEGORIES (D3D12DDI_HEAP_FLAG_BUFFERS | \
    D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES | D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES)

static UINT osvgpu_d3d12_resource_category(const D3D12DDIARG_CREATERESOURCE_0003 *args)
{
    if (args->ResourceType == D3D12DDI_RT_BUFFER)
        return D3D12DDI_HEAP_FLAG_BUFFERS;
    return (args->Flags & D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET) ?
        D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES : D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
}
#endif

struct osvgpu_d3d12_layout_result {
    HRESULT status;
    const char *reason;
};

static struct osvgpu_d3d12_layout_result osvgpu_d3d12_resource_layout(const D3D12DDIARG_CREATERESOURCE_0003 *args,
    struct osvgpu_d3d12_resource *layout)
{
    if (!args)
        return (struct osvgpu_d3d12_layout_result){E_INVALIDARG, "missing-resource"};
    if (!args->Width)
        return (struct osvgpu_d3d12_layout_result){E_INVALIDARG, "width"};
    if (args->Width > OSVGPU_RESOURCE_MAX_BYTES)
        return (struct osvgpu_d3d12_layout_result){E_NOTIMPL, "width limit"};
    if (args->Layout != D3D12DDI_TL_ROW_MAJOR && args->Layout != D3D12DDI_TL_UNDEFINED &&
        args->Layout != D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0)
        return (struct osvgpu_d3d12_layout_result){E_NOTIMPL, "layout"};

    *layout = (struct osvgpu_d3d12_resource){
        .height = args->Height, .resource_flags = args->Flags,
        .format = args->Format, .type = args->ResourceType,
    };
    if (args->ResourceType == D3D12DDI_RT_BUFFER) {
        /* The runtime can set SRV and UAV capability bits even for a
         * buffer created for copies. Neither changes its linear backing. */
        const UINT buffer_flags = D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE |
            D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
        if (args->Flags & ~buffer_flags)
            return (struct osvgpu_d3d12_layout_result){E_NOTIMPL, "buffer-flags"};
        if (args->Format != DXGI_FORMAT_UNKNOWN)
            return (struct osvgpu_d3d12_layout_result){E_INVALIDARG, "buffer-format"};
        if (args->pRowMajorLayout &&
            (args->Layout != D3D12DDI_TL_ROW_MAJOR ||
             args->pRowMajorLayout->RowPitch != args->Width))
            return (struct osvgpu_d3d12_layout_result){E_INVALIDARG, "buffer-pitch"};
        layout->height = 1;
        layout->width = (UINT)args->Width;
        layout->bytes = layout->pitch = layout->width;
        return (struct osvgpu_d3d12_layout_result){S_OK, NULL};
    }

    /* The first clear path consumes an ordinary pitch-linear RGBA8 target. */
    if (args->ResourceType != D3D12DDI_RT_TEXTURE2D)
        return (struct osvgpu_d3d12_layout_result){E_NOTIMPL, "resource-type"};
    UINT rows = args->Height;
    const BOOL interop = OSVGPU_INTERNAL_INTEROP_BACKING &&
        args->Format == DXGI_FORMAT_B8G8R8A8_UNORM &&
        (args->Flags & D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS) &&
        !(args->Flags & ~(D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS |
                          D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE));
    if (interop && (args->MipLevels != 1 || args->Width > OSVGPU_UMD_MAX_TEXTURE_DIMENSION ||
                    args->Height > OSVGPU_UMD_MAX_TEXTURE_DIMENSION))
        return (struct osvgpu_d3d12_layout_result){E_NOTIMPL, "shared-texture-shape"};

    if (args->DepthOrArraySize != 1 || !args->MipLevels || args->MipLevels > OSVGPU_MAX_MIP_LEVELS ||
        args->SampleDesc.Count != 1 || args->SampleDesc.Quality ||
        !args->Height || args->Width > 16384 || args->Height > 16384)
        return (struct osvgpu_d3d12_layout_result){E_NOTIMPL, "texture-shape"};
    if (args->Format == DXGI_FORMAT_D32_FLOAT) {
        struct osvgpu_mip_level depth;
        if (args->MipLevels != 1 || !(args->Flags & D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) ||
            args->Layout == D3D12DDI_TL_ROW_MAJOR || args->pRowMajorLayout ||
            osvgpu_depth_layout_make(args->Format, (UINT)args->Width, args->Height, &depth))
            return (struct osvgpu_d3d12_layout_result){E_NOTIMPL, "depth-layout"};
        layout->width = (UINT)args->Width;
        layout->pitch = depth.row_bytes;
        layout->bytes = depth.bytes;
        layout->gpu_flags = OSVGPU_UMD_RESOURCE_DEPTH;
        return (struct osvgpu_d3d12_layout_result){S_OK, NULL};
    }
#if OSVGPU_INTERNAL_D3D12_LINEAR_RESOURCES
    UINT block_extent;
    const UINT format_bytes = osvgpu_d3d12_format_bytes(args->Format, &block_extent);
    if (!format_bytes && !osvgpu_d3d12_color_format(args->Format))
#else
    if (!osvgpu_d3d12_color_format(args->Format))
#endif
        return (struct osvgpu_d3d12_layout_result){E_NOTIMPL, "texture-format"};
    if (!interop && (args->Flags & ~(D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
                        D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE)))
        return (struct osvgpu_d3d12_layout_result){E_NOTIMPL, "texture-flags"};

    if (osvgpu_d3d12_color_format(args->Format) && (args->MipLevels > 1 ||
         (!OSVGPU_ESCAPE_FORMAT_IS_RGBA8(args->Format) &&
          (!OSVGPU_INTERNAL_D3D12_LINEAR_RESOURCES || args->Flags)) ||
         (args->Flags & D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET)) &&
        args->Layout != D3D12DDI_TL_ROW_MAJOR && !args->pRowMajorLayout) {
        struct osvgpu_mip_layout tiled;
        if (osvgpu_resource_mip_layout_make(osvgpu_d3d12_storage_format(args->Format),
                (UINT)args->Width, args->Height, args->MipLevels, &tiled))
            return (struct osvgpu_d3d12_layout_result){E_NOTIMPL, "target-layout"};
        layout->width = (UINT)args->Width;
        layout->pitch = tiled.levels[0].row_bytes;
        layout->bytes = tiled.bytes;
        layout->gpu_flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | ((UINT)args->MipLevels << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
        return (struct osvgpu_d3d12_layout_result){S_OK, NULL};
    }
    if (args->MipLevels != 1)
        return (struct osvgpu_d3d12_layout_result){E_NOTIMPL, "linear-layout"};
    UINT row_bytes;
#if OSVGPU_INTERNAL_D3D12_LINEAR_RESOURCES
    if (!format_bytes || ((args->Flags & D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET) &&
                          !osvgpu_d3d12_color_format(args->Format)))
        return (struct osvgpu_d3d12_layout_result){E_NOTIMPL, "texture-format"};
    row_bytes = osvgpu_d3d12_blocks((UINT)args->Width, block_extent) * format_bytes;
    rows = osvgpu_d3d12_blocks(rows, block_extent);
#else
    if (!OSVGPU_ESCAPE_FORMAT_IS_RGBA8(args->Format)) return (struct osvgpu_d3d12_layout_result){E_NOTIMPL, "linear-layout"};
    row_bytes = (UINT)args->Width * 4u;
#endif
    UINT64 pitch = osvgpu_d3d12_align_bytes(row_bytes, OSVGPU_D3D12_ROW_ALIGNMENT);
    if (args->pRowMajorLayout) {
        if (args->Layout != D3D12DDI_TL_ROW_MAJOR ||
            args->pRowMajorLayout->RowPitch < row_bytes ||
            args->pRowMajorLayout->RowPitch % OSVGPU_D3D12_ROW_ALIGNMENT)
            return (struct osvgpu_d3d12_layout_result){E_INVALIDARG, "texture-pitch"};
        pitch = args->pRowMajorLayout->RowPitch;
    }
    if (pitch > (UINT64)OSVGPU_RESOURCE_MAX_BYTES / rows)
        return (struct osvgpu_d3d12_layout_result){E_NOTIMPL, "texture-size"};
    const UINT64 bytes = pitch * rows;
    /* SlicePitch describes the distance between depth levels in a 3D texture. */
    layout->width = (UINT)args->Width;
    layout->pitch = (UINT)pitch;
    layout->bytes = (UINT)bytes;
    return (struct osvgpu_d3d12_layout_result){S_OK, NULL};
}

/* The runtime can supply an implicit heap size with a committed resource.
 * Only a validated resource layout can resolve that size. */
static UINT64 osvgpu_d3d12_heap_byte_size(const D3D12DDIARG_CREATEHEAP_0001 *heap,
    const struct osvgpu_d3d12_resource *layout)
{
    if (heap->ByteSize != UINT64_MAX)
        return heap->ByteSize;
    return layout ? osvgpu_d3d12_align_bytes(layout->bytes,
        OSVGPU_D3D12_RESOURCE_ALIGNMENT) : 0;
}

#if OSVGPU_D3D12_TRACE_ENABLED
static void osvgpu_d3d12_trace_resource_args(const char *entry,
    const D3D12DDIARG_CREATEHEAP_0001 *heap, const D3D12DDIARG_CREATERESOURCE_0003 *resource)
{
    char label[320];
    OSVGPU_D3D12_TRACE(entry, (heap ? 1 : 0) | (resource ? 2 : 0));
    if (heap) {
        snprintf(label, sizeof(label),
            "D3D12 heap bytes=%llu align=%llu flags=%#x page=%u pool=%u create_node=%#x visible_node=%#x",
            (unsigned long long)heap->ByteSize, (unsigned long long)heap->Alignment,
            (UINT)heap->Flags, (UINT)heap->CPUPageProperty, (UINT)heap->MemoryPool,
            heap->CreationNodeMask, heap->VisibleNodeMask);
        OSVGPU_D3D12_TRACE(label, S_OK);
    }
    if (resource) {
        snprintf(label, sizeof(label),
            "D3D12 resource dimension=%u width=%llu height=%u depth=%u mips=%u flags=%#x format=%u layout=%u samples=%u quality=%u row_layout=%u state=%#x",
            (UINT)resource->ResourceType, (unsigned long long)resource->Width,
            resource->Height, (UINT)resource->DepthOrArraySize, (UINT)resource->MipLevels,
            (UINT)resource->Flags, (UINT)resource->Format, (UINT)resource->Layout,
            resource->SampleDesc.Count, resource->SampleDesc.Quality,
            resource->pRowMajorLayout != NULL, (UINT)resource->InitialResourceState);
        OSVGPU_D3D12_TRACE(label, S_OK);
        const D3D12DDIARG_HRESOURCE_PLACEMENT *placement =
            &resource->ReuseBufferGPUVA.BaseAddress.UMD;
        snprintf(label, sizeof(label), "D3D12 resource reuse=%p offset=%llu",
            placement->hResource.pDrvPrivate, (unsigned long long)placement->Offset);
        OSVGPU_D3D12_TRACE(label, S_OK);
        if (resource->Layout == D3D12DDI_TL_ROW_MAJOR && resource->pRowMajorLayout) {
            snprintf(label, sizeof(label), "D3D12 resource row_pitch=%u slice_pitch=%u",
                resource->pRowMajorLayout->RowPitch, resource->pRowMajorLayout->SlicePitch);
            OSVGPU_D3D12_TRACE(label, S_OK);
        }
    }
}

static void osvgpu_d3d12_trace_allocation_info(const char *entry,
    const D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info, const char *reason)
{
    char label[320];
    if (!info) {
        OSVGPU_D3D12_TRACE(entry, E_POINTER);
        return;
    }
    snprintf(label, sizeof(label),
        "%s data=%llu align=%u header=%llu header_align=%u additional=%llu additional_align=%u layout=%u reason=%s",
        entry, (unsigned long long)info->ResourceDataSize, info->ResourceDataAlignment,
        (unsigned long long)info->AdditionalDataHeaderSize, info->AdditionalDataHeaderAlignment,
        (unsigned long long)info->AdditionalDataSize, info->AdditionalDataAlignment,
        (UINT)info->Layout, reason ? reason : "ok");
    OSVGPU_D3D12_TRACE(label, S_OK);

    static const char digits[] = "0123456789abcdef";
    const unsigned char *raw = (const unsigned char *)info;
    char hex[2 * sizeof(*info) + 1];
    for (size_t i = 0; i < sizeof(*info); ++i) {
        hex[2 * i] = digits[raw[i] >> 4];
        hex[2 * i + 1] = digits[raw[i] & 15];
    }
    hex[sizeof(hex) - 1] = '\0';
    snprintf(label, sizeof(label), "%s CORE_0062 INFO_0022 size=%zu raw=%s",
        entry, sizeof(*info), hex);
    OSVGPU_D3D12_TRACE(label, S_OK);
}
#else
#define osvgpu_d3d12_trace_resource_args(entry, heap, resource) ((void)0)
#define osvgpu_d3d12_trace_allocation_info(entry, info, reason) ((void)0)
#endif

static void osvgpu_d3d12_allocation_info(const struct osvgpu_d3d12_resource *layout,
    D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info)
{
    memset(info, 0, sizeof(*info));
    info->ResourceDataSize = layout ? osvgpu_d3d12_align_bytes(
        layout->bytes, OSVGPU_D3D12_RESOURCE_ALIGNMENT) : UINT64_MAX;
    info->ResourceDataAlignment = OSVGPU_D3D12_RESOURCE_ALIGNMENT;
    /* Empty segments require no padding. Report the identity alignment. */
    info->AdditionalDataHeaderAlignment = 1;
    info->AdditionalDataAlignment = 1;
    info->Layout = layout && layout->gpu_flags ? D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0 :
        D3D12DDI_TL_ROW_MAJOR;
}

static void APIENTRY osvgpu_d3d12_check_allocation_info(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATERESOURCE_0003 *args, D3D12DDI_RESOURCE_OPTIMIZATION_FLAGS flags,
    UINT32 alignment, UINT nodes, D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info)
{
    osvgpu_d3d12_trace_resource_args("D3D12 CheckResourceAllocationInfo enter", NULL, args);
    OSVGPU_D3D12_TRACE("D3D12 CheckResourceAllocationInfo optimization flags", flags);
    OSVGPU_D3D12_TRACE("D3D12 CheckResourceAllocationInfo alignment restriction", alignment);
    OSVGPU_D3D12_TRACE("D3D12 CheckResourceAllocationInfo visible nodes", nodes);
    (void)flags;
    struct osvgpu_d3d12_resource layout;
    const char *reason;
    if (!osvgpu_d3d12_device_from(device))
        reason = "device";
    else if (nodes > 1)
        reason = "nodes";
    /* Legacy non-MSAA buffer allocation uses 64 KiB. Zero selects
     * the default; the 4 MiB MSAA alignment is outside this path. */
    else if (alignment && alignment != OSVGPU_D3D12_RESOURCE_ALIGNMENT)
        reason = "alignment";
    else
        reason = osvgpu_d3d12_resource_layout(args, &layout).reason;
    if (info)
        osvgpu_d3d12_allocation_info(reason ? NULL : &layout, info);
    osvgpu_d3d12_trace_allocation_info("D3D12 CheckResourceAllocationInfo exit", info, reason);
}

static struct osvgpu_d3d12_resource *osvgpu_d3d12_resource_from(
    const struct osvgpu_d3d12_device *device, D3D12DDI_HRESOURCE handle)
{
    struct osvgpu_d3d12_resource *resource = handle.pDrvPrivate;
    return device && resource && resource->backing &&
        resource->backing->device == device ? resource : NULL;
}

#if OSVGPU_INTERNAL_D3D12_LINEAR_RESOURCES
static HRESULT osvgpu_d3d12_aliasing_range(const struct osvgpu_d3d12_device *device,
    const D3D12DDI_RESOURCE_RANGED_BARRIER_0022 *alias)
{
    if (!alias->hResource.pDrvPrivate)
        return E_NOTIMPL; /* A global alias also covers engines beyond this linear path. */
    const struct osvgpu_d3d12_resource *resource = osvgpu_d3d12_resource_from(device, alias->hResource);
    if (!resource)
        return E_INVALIDARG;
    if (resource->scanout || resource->gpu_flags ||
        (resource->type != D3D12DDI_RT_BUFFER && resource->type != D3D12DDI_RT_TEXTURE2D))
        return E_NOTIMPL;
    if (alias->Subresource == UINT_MAX)
        return S_OK;
    if (alias->Subresource)
        return E_INVALIDARG;
    if (resource->type == D3D12DDI_RT_TEXTURE2D && !alias->Range.Begin && alias->Range.End == UINT64_MAX)
        return S_OK;
    return alias->Range.Begin < alias->Range.End && alias->Range.End <= resource->bytes ? S_OK : E_INVALIDARG;
}
#endif

static void APIENTRY osvgpu_d3d12_check_existing_allocation_info(D3D12DDI_HDEVICE device,
    D3D12DDI_HRESOURCE resource, D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info)
{
    OSVGPU_D3D12_TRACE("D3D12 CheckExistingResourceAllocationInfo enter", S_OK);
    if (info)
        osvgpu_d3d12_allocation_info(
            osvgpu_d3d12_resource_from(osvgpu_d3d12_device_from(device), resource), info);
    osvgpu_d3d12_trace_allocation_info("D3D12 CheckExistingResourceAllocationInfo exit", info,
        info && info->ResourceDataSize == ~(UINT64)0 ? "resource" : NULL);
}

static D3D12DDI_GPU_VIRTUAL_ADDRESS APIENTRY osvgpu_d3d12_resource_address(
    D3D12DDI_HDEVICE device, D3D12DDI_HRESOURCE handle)
{
    const struct osvgpu_d3d12_resource *resource =
        osvgpu_d3d12_resource_from(osvgpu_d3d12_device_from(device), handle);
    OSVGPU_D3D12_TRACE("D3D12 CheckResourceVirtualAddress enter", handle.pDrvPrivate != NULL);
    const UINT64 address = resource ? resource->backing->address + resource->offset : 0;
    OSVGPU_D3D12_TRACE("D3D12 CheckResourceVirtualAddress high", address >> 32);
    OSVGPU_D3D12_TRACE("D3D12 CheckResourceVirtualAddress exit low", address);
    return address;
}

static D3DKMT_HANDLE APIENTRY osvgpu_d3d12_resource_allocation(
    D3D12DDI_HDEVICE device, D3D10DDI_HRESOURCE handle)
{
    const struct osvgpu_d3d12_resource *resource =
        osvgpu_d3d12_resource_from(osvgpu_d3d12_device_from(device),
            (D3D12DDI_HRESOURCE){handle.pDrvPrivate});
    OSVGPU_D3D12_TRACE("D3D12 CheckResourceAllocationHandle enter", handle.pDrvPrivate != NULL);
    const D3DKMT_HANDLE allocation = resource ? (resource->scanout ? resource->scanout->allocation : resource->backing->allocation) : 0;
    OSVGPU_D3D12_TRACE("D3D12 CheckResourceAllocationHandle exit", allocation);
    return allocation;
}

/* CopyBufferRegion's view of a buffer (card #264): its address, size and
 * what of its heap lies mapped from it on. Tests may supply their own. */
#ifndef OSVGPU_D3D12_BUFFER_SPAN_DEFINED
#define OSVGPU_D3D12_BUFFER_SPAN_DEFINED 1
static BOOL osvgpu_d3d12_buffer_span(struct osvgpu_d3d12_device *device,
    D3D12DDI_HRESOURCE handle, struct osvgpu_d3d12_span *span)
{
    const struct osvgpu_d3d12_resource *resource = osvgpu_d3d12_resource_from(device, handle);
    if (!resource || resource->type != D3D12DDI_RT_BUFFER || !resource->backing->address ||
        resource->offset > resource->backing->bytes ||
        resource->bytes > resource->backing->bytes - resource->offset)
        return FALSE;
    *span = (struct osvgpu_d3d12_span){
        .address = resource->backing->address + resource->offset,
        .bytes = resource->bytes,
        .mapped = resource->backing->bytes - resource->offset,
    };
    return TRUE;
}
#endif

/* VidMm owns unresolved handles until teardown. Keep the corresponding
 * process pages and bookkeeping until process exit, when the OS can reclaim
 * both. DestroyDevice is a UMD callback and does not prove VidMm has drained. */
static PVOID volatile osvgpu_d3d12_retained_backings;

static void osvgpu_d3d12_retain_backing(struct osvgpu_d3d12_heap_backing *backing,
    HRESULT reason)
{
    struct osvgpu_d3d12_device *device = backing->device;
    backing->device = NULL;
    PVOID head = InterlockedCompareExchangePointer(&osvgpu_d3d12_retained_backings,
        NULL, NULL);
    PVOID previous;
    do {
        backing->retained_next = head;
        previous = head;
        head = InterlockedCompareExchangePointer(&osvgpu_d3d12_retained_backings,
            backing, previous);
    } while (head != previous);
    osvgpu_d3d12_remove_device(device, reason);
}

static void osvgpu_d3d12_release_backing(struct osvgpu_d3d12_heap_backing *backing)
{
    if (InterlockedDecrement(&backing->references))
        return;
    struct osvgpu_d3d12_device *device = backing->device;
    HRESULT status;
    if (backing->allocation) {
        const D3D12DDICB_DEALLOCATE_0022 deallocate = {
            .hResource = backing->runtime_resource,
            .NumAllocations = backing->runtime_resource ? 0 : 1,
            .HandleList = backing->runtime_resource ? NULL : &backing->allocation,
            .Flags = D3D12DDI_DEALLOCATE_FLAGS_0022_SYNCHRONOUS_DESTROY,
        };
        status = device->core->pfnDeallocateCb(
            (D3D12DDI_HRTDEVICE){device->runtime_device}, &deallocate);
        if (FAILED(status))
            goto uncertain;
        backing->allocation = 0;
    }
    /* The reservation can outlive the allocation. Its release result does
     * not affect ownership of the pages after synchronous deallocation. */
    if (backing->memory) {
        VirtualFree(backing->memory, 0, MEM_RELEASE);
        backing->memory = NULL;
    }
    if (backing->address) {
        const D3DDDICB_FREEGPUVIRTUALADDRESS unmap = {
            .BaseAddress = backing->address, .Size = backing->bytes,
        };
        status = device->kernel->pfnFreeGpuVirtualAddressCb(device->runtime_device, &unmap);
        if (FAILED(status))
            goto uncertain;
        backing->address = 0;
    }
    HeapFree(GetProcessHeap(), 0, backing);
    return;

uncertain:
    osvgpu_d3d12_retain_backing(backing, status);
}

static HRESULT osvgpu_d3d12_map_backing(struct osvgpu_d3d12_heap_backing *backing)
{
    struct osvgpu_d3d12_device *device = backing->device;
    const D3DDDI_DEVICECALLBACKS *kernel = device->kernel;
    const HANDLE runtime = device->runtime_device;
    D3DDDICB_CREATEPAGINGQUEUE paging = {.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL};
    HRESULT status = kernel->pfnCreatePagingQueueCb(runtime, &paging);
    OSVGPU_D3D12_TRACE("D3D12 heap CreatePagingQueueCb", status);
    backing->paging_queue = paging.hPagingQueue;
    if (status == D3DDDIERR_DEVICEREMOVED)
        return status;
    if (!backing->paging_queue)
        return FAILED(status) ? status : E_UNEXPECTED;
    if (FAILED(status))
        goto done;

    status = E_UNEXPECTED;
    if (!paging.FenceValueCPUVirtualAddress)
        goto done;
    D3DDDI_RESERVEGPUVIRTUALADDRESS reserve = {
        .Size = backing->bytes, .MaximumAddress = OSVGPU_GPFIFO_GPU_VA_LIMIT,
    };
    const HRESULT reserved = kernel->pfnReserveGpuVirtualAddressCb(runtime, &reserve);
    OSVGPU_D3D12_TRACE("D3D12 heap ReserveGpuVirtualAddressCb", reserved);
    if (reserved == D3DDDIERR_DEVICEREMOVED) {
        status = reserved;
        goto done;
    }
    if (FAILED(reserved)) {
        status = reserved;
        goto done;
    }
    backing->address = reserve.VirtualAddress;
    if (!backing->address || backing->address % OSVGPU_D3D12_RESOURCE_ALIGNMENT ||
        backing->address >= OSVGPU_GPFIFO_GPU_VA_LIMIT ||
        backing->bytes > OSVGPU_GPFIFO_GPU_VA_LIMIT - backing->address)
        goto done;

    D3DDDI_MAPGPUVIRTUALADDRESS map = {
        .BaseAddress = backing->address,
        .hPagingQueue = paging.hPagingQueue, .hAllocation = backing->allocation,
        .SizeInPages = backing->mapped_bytes / OSVGPU_PAGE_BYTES,
    };
    map.Protection.Write = 1;
    HRESULT result = kernel->pfnMapGpuVirtualAddressCb(runtime, &map);
    OSVGPU_D3D12_TRACE("D3D12 heap MapGpuVirtualAddressCb", result);
    if (result == D3DDDIERR_DEVICEREMOVED)
        return result;
    if (FAILED(result) && result != E_PENDING) {
        status = result;
        goto done;
    }
    if (result == E_PENDING &&
        !osvgpu_d3d12_paging_done(paging.FenceValueCPUVirtualAddress, map.PagingFenceValue))
        return D3DDDIERR_DEVICEREMOVED;
    if (map.VirtualAddress != backing->address) {
        /* Paging completed. Retire the queue and allocation, and free only
         * the separately reserved range that this backing owns. */
        goto done;
    }

    D3DDDI_MAKERESIDENT resident = {
        .hPagingQueue = paging.hPagingQueue, .NumAllocations = 1,
        .AllocationList = &backing->allocation,
    };
    result = kernel->pfnMakeResidentCb(runtime, &resident);
    OSVGPU_D3D12_TRACE("D3D12 heap MakeResidentCb", result);
    if (result == D3DDDIERR_DEVICEREMOVED)
        return result;
    if (result == E_PENDING) {
        if (!osvgpu_d3d12_paging_done(paging.FenceValueCPUVirtualAddress,
                resident.PagingFenceValue))
            return D3DDDIERR_DEVICEREMOVED;
        status = S_OK;
    } else {
        status = result;
    }

done:;
    const D3DDDI_DESTROYPAGINGQUEUE destroy = {.hPagingQueue = paging.hPagingQueue};
    if (FAILED(kernel->pfnDestroyPagingQueueCb(runtime, &destroy)))
        return D3DDDIERR_DEVICEREMOVED;
    backing->paging_queue = 0;
    return status;
}

static BOOL osvgpu_d3d12_can_map(const struct osvgpu_d3d12_device *dev)
{
    const D3DDDI_DEVICECALLBACKS *k = dev->kernel;
    return k && dev->core && dev->core->pfnDeallocateCb &&
        k->pfnReserveGpuVirtualAddressCb && k->pfnFreeGpuVirtualAddressCb &&
        k->pfnCreatePagingQueueCb && k->pfnDestroyPagingQueueCb &&
        k->pfnMapGpuVirtualAddressCb && k->pfnMakeResidentCb;
}

static HRESULT osvgpu_d3d12_allocate_backing(struct osvgpu_d3d12_device *device,
    const D3D12DDIARG_CREATEHEAP_0001 *args, UINT64 heap_bytes,
    struct osvgpu_d3d12_heap_backing **out, osvgpu_umd_standard_desc *primary, HANDLE runtime_resource,
    const struct osvgpu_d3d12_resource *shared)
{
    const D3D12DDI_CORELAYER_DEVICECALLBACKS_0062 *core = device->core;
    if (!osvgpu_d3d12_can_map(device) || !core->pfnAllocateCb) return E_NOTIMPL;

    const UINT64 bytes = osvgpu_d3d12_align_bytes((UINT)heap_bytes,
        OSVGPU_D3D12_RESOURCE_ALIGNMENT);
    if (bytes > OSVGPU_RESOURCE_MAX_BYTES)
        return E_NOTIMPL;

    struct osvgpu_d3d12_heap_backing *backing = HeapAlloc(GetProcessHeap(),
        HEAP_ZERO_MEMORY, sizeof(*backing));
    if (!backing)
        return E_OUTOFMEMORY;
    backing->device = device;
    backing->references = 1;
    backing->cpu_property = args->CPUPageProperty;
    backing->bytes = (UINT)bytes;
#if OSVGPU_INTERNAL_D3D12_LINEAR_RESOURCES
    backing->heap_categories = args->Flags & OSVGPU_D3D12_HEAP_CATEGORIES;
#endif
    const BOOL write_combined = args->CPUPageProperty == D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
    backing->runtime_resource = runtime_resource;
    backing->mapped_bytes = primary ? primary->allocation_bytes : backing->bytes;
    HRESULT status = E_OUTOFMEMORY;
    if (!primary && !shared) {
        backing->memory = VirtualAlloc(NULL, backing->bytes, MEM_RESERVE | MEM_COMMIT,
            PAGE_READWRITE | (write_combined ? PAGE_WRITECOMBINE : 0));
        if (!backing->memory) goto fail;
    }

    /* The KMD sees a flat byte allocation. Views and copy commands consume
     * dimensions and pitch from the resource, including for placed textures. */
    osvgpu_umd_resource_desc desc = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC,
        .version = write_combined ? OSVGPU_UMD_RESOURCE_WRITE_COMBINE_VERSION :
            OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(desc), .width = backing->bytes, .height = 1,
        .pitch = backing->bytes, .flags = OSVGPU_UMD_RESOURCE_BUFFER,
        .allocation_bytes = backing->bytes, .user_address = (UINT64)(ULONG_PTR)backing->memory,
    };
    if (shared) {
        desc.width = shared->width;
        desc.height = shared->height;
        desc.pitch = shared->pitch;
        desc.format = shared->format;
        desc.flags = 0;
        backing->runtime_resource = runtime_resource;
    }
    const osvgpu_umd_resource_desc resource_private = desc;
    D3D12DDI_ALLOCATION_INFO_0022 info = {
        .pSystemMem = backing->memory, .pPrivateDriverData = &desc,
        .PrivateDriverDataSize = sizeof(desc),
    };
    if (primary) {
        info.pPrivateDriverData = primary;
        info.PrivateDriverDataSize = sizeof(*primary);
        info.Flags = D3D12DDI_ALLOCATION_INFO_FLAGS_0022_PRIMARY;
    }
    D3D12DDICB_ALLOCATE_0022 allocate = {
        .hResource = backing->runtime_resource,
        .pPrivateDriverData = shared ? &resource_private : NULL,
        .PrivateDriverDataSize = shared ? sizeof(resource_private) : 0,
        .NumAllocations = 1, .pAllocationInfo = &info,
    };
    const HRESULT allocated = core->pfnAllocateCb(
        (D3D12DDI_HRTDEVICE){device->runtime_device}, &allocate);
    OSVGPU_D3D12_TRACE("D3D12 heap AllocateCb", allocated);
    backing->allocation = info.hAllocation;
    if (allocated == D3DDDIERR_DEVICEREMOVED) {
        osvgpu_d3d12_retain_backing(backing, allocated);
        return allocated;
    }
    if (FAILED(allocated) || !backing->allocation) {
        status = FAILED(allocated) ? allocated : E_UNEXPECTED;
        goto fail;
    }

    status = osvgpu_d3d12_map_backing(backing);
    if (status == D3DDDIERR_DEVICEREMOVED) {
        /* A pending operation or an undestroyed paging queue is owned by the
         * kernel until teardown. Do not unmap or free its backing here. */
        osvgpu_d3d12_retain_backing(backing, status);
        return status;
    }
    if (FAILED(status))
        goto fail;
    *out = backing;
    return S_OK;

fail:
    osvgpu_d3d12_release_backing(backing);
    return InterlockedCompareExchange(&device->removed, 0, 0) ?
        D3DDDIERR_DEVICEREMOVED : status;
}

static HRESULT osvgpu_d3d12_new_backing(struct osvgpu_d3d12_device *device,
    const D3D12DDIARG_CREATEHEAP_0001 *args, UINT64 bytes, struct osvgpu_d3d12_heap_backing **out)
{
    return osvgpu_d3d12_allocate_backing(device, args, bytes, out, NULL, NULL, NULL);
}

static D3D12DDI_HEAP_AND_RESOURCE_SIZES APIENTRY osvgpu_d3d12_heap_sizes(
    D3D12DDI_HDEVICE device, const D3D12DDIARG_CREATEHEAP_0001 *heap,
    const D3D12DDIARG_CREATERESOURCE_0003 *resource,
    D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session)
{
    (void)device;
    (void)session;
    osvgpu_d3d12_trace_resource_args("D3D12 CalcPrivateHeapAndResourceSizes enter", heap, resource);
#if OSVGPU_D3D12_TRACE_ENABLED
    if (heap && heap->ByteSize == UINT64_MAX) {
        struct osvgpu_d3d12_resource layout;
        const char *reason = osvgpu_d3d12_resource_layout(resource, &layout).reason;
        OSVGPU_D3D12_TRACE("D3D12 CalcPrivateHeapAndResourceSizes implicit heap bytes",
            osvgpu_d3d12_heap_byte_size(heap, reason ? NULL : &layout));
    }
#endif
    const D3D12DDI_HEAP_AND_RESOURCE_SIZES sizes = {
        .Heap = heap ? sizeof(struct osvgpu_d3d12_heap) : 0,
        .Resource = resource ? sizeof(struct osvgpu_d3d12_resource) : 0,
    };
    OSVGPU_D3D12_TRACE("D3D12 CalcPrivateHeapAndResourceSizes exit heap", sizes.Heap);
    OSVGPU_D3D12_TRACE("D3D12 CalcPrivateHeapAndResourceSizes exit resource", sizes.Resource);
    return sizes;
}

static HRESULT osvgpu_d3d12_create_heap_resource_impl(D3D12DDI_HDEVICE handle,
    const D3D12DDIARG_CREATEHEAP_0001 *heap_args, D3D12DDI_HHEAP heap_handle,
    D3D12DDI_HRTRESOURCE runtime, const D3D12DDIARG_CREATERESOURCE_0003 *args,
    const D3D12DDI_CLEAR_VALUES *clear, D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session,
    D3D12DDI_HRESOURCE resource_handle)
{
    struct osvgpu_d3d12_device *device = osvgpu_d3d12_device_from(handle);
    struct osvgpu_d3d12_heap *heap = heap_handle.pDrvPrivate;
    struct osvgpu_d3d12_resource *resource = resource_handle.pDrvPrivate;
    if (heap_args && heap)
        *heap = (struct osvgpu_d3d12_heap){0};
    if (args && resource)
        *resource = (struct osvgpu_d3d12_resource){0};
    if (!device || (!heap_args && !args) || (heap_args && !heap) || (args && !resource))
        return E_INVALIDARG;
    if (session.pDrvPrivate)
        return E_NOTIMPL;
    if (InterlockedCompareExchange(&device->removed, 0, 0))
        return D3DDDIERR_DEVICEREMOVED;

    struct osvgpu_d3d12_resource layout = {0};
    if (args) {
        const HRESULT status = osvgpu_d3d12_resource_layout(args, &layout).status;
        if (FAILED(status))
            return status;
    }
    /* The DDI heap flags have no SHARED bit. A typed, committed allocation
     * is associated with the runtime resource for the simultaneous-access case. */
    const BOOL shared = args && OSVGPU_INTERNAL_INTEROP_BACKING &&
        (args->Flags & D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS);
    if (shared && (!heap_args || (heap_args->Flags & D3D12DDI_HEAP_FLAG_PRIMARY) || !runtime.handle ||
        heap_args->CPUPageProperty != D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE ||
        heap_args->MemoryPool != D3D12DDI_MEMORY_POOL_L1))
        return E_INVALIDARG;
    if (clear && (!args || layout.type != D3D12DDI_RT_TEXTURE2D ||
            !(args->Flags & (D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET | D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL)) ||
            clear->Format != layout.format))
        return E_INVALIDARG;

    struct osvgpu_d3d12_heap_backing *backing;
    if (heap_args) {
        const UINT64 heap_bytes = osvgpu_d3d12_heap_byte_size(heap_args, args ? &layout : NULL);
        /* L0 buffer backing uses system pages in the selected CPU cache mode. */
        BOOL buffer_heap = args && layout.type == D3D12DDI_RT_BUFFER;
#if OSVGPU_INTERNAL_D3D12_LINEAR_RESOURCES
        buffer_heap |= !args && (heap_args->Flags & OSVGPU_D3D12_HEAP_CATEGORIES) == D3D12DDI_HEAP_FLAG_BUFFERS;
#endif
        const UINT coherent = buffer_heap && heap_args->MemoryPool == D3D12DDI_MEMORY_POOL_L0 ?
            D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE : 0;
#if OSVGPU_INTERNAL_D3D12_LINEAR_RESOURCES
        const UINT categories = heap_args->Flags & OSVGPU_D3D12_HEAP_CATEGORIES;
        if (!args && categories && (categories & (categories - 1)))
            return E_INVALIDARG; /* Explicit tier-1 heaps name one category. */
#endif
        const UINT supported_flags = D3D12DDI_HEAP_FLAG_BUFFERS |
            D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES | D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES |
            coherent | (args && layout.type == D3D12DDI_RT_TEXTURE2D &&
                OSVGPU_ESCAPE_FORMAT_IS_RGBA8(layout.format) ? D3D12DDI_HEAP_FLAG_PRIMARY : 0);
        OSVGPU_D3D12_TRACE("D3D12 CreateHeapAndResource effective heap bytes",
            heap_bytes <= OSVGPU_RESOURCE_MAX_BYTES ? heap_bytes : 0);
        if (!heap_bytes || layout.bytes > heap_bytes ||
            heap_args->CreationNodeMask > 1 || heap_args->VisibleNodeMask > 1 ||
            (args && (args->ReuseBufferGPUVA.BaseAddress.UMD.hResource.pDrvPrivate ||
                      args->ReuseBufferGPUVA.BaseAddress.UMD.Offset)))
            return E_INVALIDARG;
        if (heap_bytes > OSVGPU_RESOURCE_MAX_BYTES ||
            (heap_args->Alignment && heap_args->Alignment != OSVGPU_D3D12_RESOURCE_ALIGNMENT) ||
            (heap_args->Flags & ~supported_flags) ||
            (heap_args->MemoryPool != D3D12DDI_MEMORY_POOL_L0 &&
             heap_args->MemoryPool != D3D12DDI_MEMORY_POOL_L1) ||
            (heap_args->CPUPageProperty != D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE &&
             (heap_args->MemoryPool != D3D12DDI_MEMORY_POOL_L0 ||
              (heap_args->CPUPageProperty != D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK &&
               heap_args->CPUPageProperty != D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE) ||
              (args && layout.type != D3D12DDI_RT_BUFFER))))
            return E_NOTIMPL;

        const BOOL primary_heap = (heap_args->Flags & D3D12DDI_HEAP_FLAG_PRIMARY) != 0;
        osvgpu_umd_standard_desc primary = {0};
        if (primary_heap) {
            const UINT pitch = (UINT)osvgpu_d3d12_align_bytes(layout.width * 4, 256);
            const UINT64 bytes = (UINT64)pitch * layout.height;
            if (bytes > OSVGPU_RESOURCE_MAX_BYTES) return E_OUTOFMEMORY;
            primary = (osvgpu_umd_standard_desc){.magic = OSVGPU_WDDM_PRIMARY_MAGIC,
                .version = OSVGPU_WDDM_PRIMARY_VERSION, .size = sizeof(primary),
                .width = layout.width, .height = layout.height, .pitch = pitch,
                .format = DXGI_FORMAT_B8G8R8A8_UNORM,
                .allocation_bytes = (UINT)osvgpu_d3d12_align_bytes(bytes, OSVGPU_PAGE_BYTES)};
        }
        /* Compatible linear BGRA buffers can be scanned out directly. Other
         * primary layouts keep their application backing and copy at Present. */
        const BOOL direct = primary_heap && layout.format == primary.format &&
            !layout.gpu_flags && layout.pitch == primary.pitch && runtime.handle &&
            heap_args->CPUPageProperty == D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
        const HRESULT status = osvgpu_d3d12_allocate_backing(device, heap_args,
            heap_bytes, &backing, direct ? &primary : NULL, (direct || shared) ? runtime.handle : NULL, shared ? &layout : NULL);
        if (FAILED(status)) return status;
        if (direct) {
            layout.scanout = backing;
            InterlockedIncrement(&backing->references);
        } else if (primary_heap) {
            const HRESULT hr = osvgpu_d3d12_allocate_backing(device, heap_args,
                primary.allocation_bytes, &layout.scanout, &primary, runtime.handle, NULL);
            if (FAILED(hr)) {
                osvgpu_d3d12_release_backing(backing);
                return hr;
            }
        }
        heap->backing = backing;
    } else {
        /* A placed resource names a base buffer and an offset inside it. A
         * resource with no backing (reserved/tiled) requires separate DDI. */
        const D3D12DDIARG_HRESOURCE_PLACEMENT *placement = &args->ReuseBufferGPUVA.BaseAddress.UMD;
        const struct osvgpu_d3d12_resource *base =
            osvgpu_d3d12_resource_from(device, placement->hResource);
        const UINT64 span = osvgpu_d3d12_align_bytes(layout.bytes,
            OSVGPU_D3D12_RESOURCE_ALIGNMENT);
#if OSVGPU_INTERNAL_D3D12_LINEAR_RESOURCES
        /* The runtime can name the base buffer or supply the explicit heap.
         * Neither route creates another VidMm allocation for the view. */
        if (placement->hResource.pDrvPrivate && (!base || base->type != D3D12DDI_RT_BUFFER))
            return E_INVALIDARG;
        backing = base ? base->backing : heap ? heap->backing : NULL;
        if (!backing)
            return E_NOTIMPL; /* Reserved resource. */
        const UINT64 limit = base ? base->bytes : backing->mapped_bytes;
        if (backing->device != device || (heap && heap->backing != backing) ||
            placement->Offset % OSVGPU_D3D12_RESOURCE_ALIGNMENT ||
            placement->Offset > limit || span > limit - placement->Offset)
            return E_INVALIDARG;
        if (backing->heap_categories &&
            !(backing->heap_categories & osvgpu_d3d12_resource_category(args)))
            return E_INVALIDARG;
        if (layout.type != D3D12DDI_RT_BUFFER &&
            backing->cpu_property != D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE)
            return E_NOTIMPL;
        layout.offset = (base ? base->offset : 0) + placement->Offset;
#else
        if (!placement->hResource.pDrvPrivate)
            return E_NOTIMPL;
        if (!base || base->type != D3D12DDI_RT_BUFFER ||
            (heap && heap->backing != base->backing) ||
            placement->Offset % OSVGPU_D3D12_RESOURCE_ALIGNMENT ||
            placement->Offset > base->bytes || span > base->bytes - placement->Offset)
            return E_INVALIDARG;
        if (layout.type != D3D12DDI_RT_BUFFER &&
            base->backing->cpu_property != D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE)
            return E_NOTIMPL;
        backing = base->backing;
        layout.offset = base->offset + placement->Offset;
#endif
    }
    if (args) {
        InterlockedIncrement(&backing->references);
        layout.backing = backing;
        *resource = layout;
        if (resource->type == D3D12DDI_RT_BUFFER) {
            AcquireSRWLockExclusive(&device->buffer_lock);
            resource->next_buffer = device->buffers;
            device->buffers = resource;
            ReleaseSRWLockExclusive(&device->buffer_lock);
        }
    }
    return S_OK;
}

/* Windows has already opened the allocation and checked access to the NT
 * handle. Adopt that process-local handle; never reuse the exporter's GPU VA. */
static BOOL osvgpu_d3d12_open_layout(const D3D12DDIARG_OPENHEAP_0003 *open,
    osvgpu_umd_resource_desc *desc)
{
    if (!open || !open->hKMResource.handle || open->NumAllocations != 1 ||
        !open->pOpenAllocationInfo || !open->pOpenAllocationInfo->hAllocation)
        return FALSE;
    const D3DDDI_OPENALLOCATIONINFO *allocation = open->pOpenAllocationInfo;
    return osvgpu_interop_open_layout(open->pPrivateDriverData, open->PrivateDriverDataSize,
        allocation->pPrivateDriverData, allocation->PrivateDriverDataSize, desc) &&
        desc->allocation_bytes <= OSVGPU_RESOURCE_MAX_BYTES &&
        !(desc->allocation_bytes % OSVGPU_D3D12_RESOURCE_ALIGNMENT);
}

static HRESULT APIENTRY osvgpu_d3d12_open_heap_resource(D3D12DDI_HDEVICE handle,
    const D3D12DDIARG_OPENHEAP_0003 *open, D3D12DDI_HHEAP heap_handle,
    D3D12DDI_HRTRESOURCE runtime, D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session,
    D3D12DDI_HRESOURCE resource_handle)
{
    struct osvgpu_d3d12_device *device = osvgpu_d3d12_device_from(handle);
    struct osvgpu_d3d12_heap *heap = heap_handle.pDrvPrivate;
    struct osvgpu_d3d12_resource *resource = resource_handle.pDrvPrivate;
    osvgpu_umd_resource_desc desc;
    if (!device || !heap || !resource || !runtime.handle || session.pDrvPrivate ||
        !osvgpu_d3d12_open_layout(open, &desc))
        return E_INVALIDARG;
    *heap = (struct osvgpu_d3d12_heap){0};
    *resource = (struct osvgpu_d3d12_resource){0};
    if (InterlockedCompareExchange(&device->removed, 0, 0))
        return D3DDDIERR_DEVICEREMOVED;
    const D3DDDI_DEVICECALLBACKS *k = device->kernel;
    if (!k || !k->pfnCreatePagingQueueCb || !k->pfnDestroyPagingQueueCb ||
        !k->pfnReserveGpuVirtualAddressCb || !k->pfnFreeGpuVirtualAddressCb ||
        !k->pfnMapGpuVirtualAddressCb || !k->pfnMakeResidentCb ||
        !device->core || !device->core->pfnDeallocateCb)
        return E_FAIL;
    struct osvgpu_d3d12_heap_backing *b = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*b));
    if (!b)
        return E_OUTOFMEMORY;
    b->device = device;
    b->references = 1;
    b->bytes = b->mapped_bytes = desc.allocation_bytes;
    b->cpu_property = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
    b->allocation = open->pOpenAllocationInfo->hAllocation;
    HRESULT status = osvgpu_d3d12_map_backing(b);
    if (FAILED(status)) {
        if (status == D3DDDIERR_DEVICEREMOVED)
            osvgpu_d3d12_retain_backing(b, status);
        else {
            /* The open failed; the runtime still owns its open reference. */
            b->allocation = 0;
            osvgpu_d3d12_release_backing(b);
        }
        return status;
    }
    b->runtime_resource = runtime.handle;
    b->references = 2;
    heap->backing = b;
    *resource = (struct osvgpu_d3d12_resource){.backing = b, .width = desc.width,
        .height = desc.height, .pitch = desc.pitch, .bytes = desc.pitch * desc.height,
        .format = desc.format, .type = D3D12DDI_RT_TEXTURE2D};
    return S_OK;
}

static HRESULT APIENTRY osvgpu_d3d12_create_heap_resource(D3D12DDI_HDEVICE handle,
    const D3D12DDIARG_CREATEHEAP_0001 *heap_args, D3D12DDI_HHEAP heap_handle,
    D3D12DDI_HRTRESOURCE runtime, const D3D12DDIARG_CREATERESOURCE_0003 *args,
    const D3D12DDI_CLEAR_VALUES *clear, D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session,
    D3D12DDI_HRESOURCE resource_handle)
{
    osvgpu_d3d12_trace_resource_args("D3D12 CreateHeapAndResource enter", heap_args, args);
#if OSVGPU_D3D12_TRACE_ENABLED
    char label[320];
    snprintf(label, sizeof(label),
        "D3D12 create device=%p heap=%p runtime_resource=%p resource=%p session=%p clear=%u",
        handle.pDrvPrivate, heap_handle.pDrvPrivate, runtime.handle,
        resource_handle.pDrvPrivate, session.pDrvPrivate, clear != NULL);
    OSVGPU_D3D12_TRACE(label, S_OK);
    if (clear)
        OSVGPU_D3D12_TRACE("D3D12 create clear format", clear->Format);
#endif
    const HRESULT status = osvgpu_d3d12_create_heap_resource_impl(handle, heap_args,
        heap_handle, runtime, args, clear, session, resource_handle);
    OSVGPU_D3D12_TRACE("D3D12 CreateHeapAndResource exit", status);
    return status;
}

/* DXGI can open the same standard surface private data used by D3D11. */
static HRESULT APIENTRY osvgpu_d3d12_open_surface(D3D12DDI_HDEVICE handle,
    const D3D12DDIARG_OPENHEAP_0003 *args, D3D12DDI_HHEAP heap_handle,
    D3D12DDI_HRTRESOURCE runtime, D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session,
    D3D12DDI_HRESOURCE resource_handle)
{
    struct osvgpu_d3d12_device *dev = osvgpu_d3d12_device_from(handle);
    struct osvgpu_d3d12_heap *heap = heap_handle.pDrvPrivate;
    struct osvgpu_d3d12_resource *resource = resource_handle.pDrvPrivate;
    if (session.pDrvPrivate || !dev || !osvgpu_d3d12_can_map(dev) || !heap || !resource || !args || args->NumAllocations != 1 ||
        !args->pOpenAllocationInfo) return E_INVALIDARG;
    osvgpu_umd_resource_desc shared;
    if (OSVGPU_INTERNAL_INTEROP_BACKING && osvgpu_d3d12_open_layout(args, &shared))
        return osvgpu_d3d12_open_heap_resource(handle, args, heap_handle, runtime, session, resource_handle);
    const D3DDDI_OPENALLOCATIONINFO *info = args->pOpenAllocationInfo;
    osvgpu_umd_standard_desc desc;
    if (!info->hAllocation || !info->pPrivateDriverData || info->PrivateDriverDataSize != sizeof(desc))
        return DXGI_ERROR_UNSUPPORTED;
    memcpy(&desc, info->pPrivateDriverData, sizeof(desc));
    if ((desc.magic != OSVGPU_WDDM_PRIMARY_MAGIC && desc.magic != OSVGPU_WDDM_STANDARD_MAGIC) ||
        desc.version != OSVGPU_WDDM_PRIMARY_VERSION || desc.size != sizeof(desc) ||
        !OSVGPU_ESCAPE_FORMAT_IS_RGBA8(desc.format) || !desc.width || !desc.height ||
        (UINT64)desc.width * 4 > desc.pitch || (UINT64)desc.pitch * desc.height > desc.allocation_bytes ||
        desc.allocation_bytes > OSVGPU_RESOURCE_MAX_BYTES || desc.allocation_bytes % OSVGPU_PAGE_BYTES)
        return DXGI_ERROR_UNSUPPORTED;
    struct osvgpu_d3d12_heap_backing *b = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*b));
    if (!b) return E_OUTOFMEMORY;
    b->device = dev;
    b->references = 1;
    b->allocation = info->hAllocation;
    b->runtime_resource = runtime.handle;
    b->bytes = (UINT)osvgpu_d3d12_align_bytes(desc.allocation_bytes, OSVGPU_D3D12_RESOURCE_ALIGNMENT);
    b->mapped_bytes = desc.allocation_bytes;
    b->cpu_property = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
    HRESULT hr = osvgpu_d3d12_map_backing(b);
    if (hr == D3DDDIERR_DEVICEREMOVED) {
        osvgpu_d3d12_retain_backing(b, hr);
        return hr;
    }
    if (FAILED(hr)) {
        b->allocation = 0;
        osvgpu_d3d12_release_backing(b);
        return hr;
    }
    b->references = 3; /* heap, resource and its presentation handle */
    heap->backing = b;
    *resource = (struct osvgpu_d3d12_resource){.backing = b, .scanout = b, .type = D3D12DDI_RT_TEXTURE2D,
        .format = desc.format, .bytes = desc.allocation_bytes, .pitch = desc.pitch,
        .width = desc.width, .height = desc.height};
    return S_OK;
}

static void APIENTRY osvgpu_d3d12_destroy_heap_resource(D3D12DDI_HDEVICE handle,
    D3D12DDI_HHEAP heap_handle, D3D12DDI_HRESOURCE resource_handle)
{
    struct osvgpu_d3d12_device *device = osvgpu_d3d12_device_from(handle);
    struct osvgpu_d3d12_resource *resource = osvgpu_d3d12_resource_from(device, resource_handle);
    struct osvgpu_d3d12_heap *heap = heap_handle.pDrvPrivate;
    if (resource) {
        if (resource->type == D3D12DDI_RT_BUFFER) {
            AcquireSRWLockExclusive(&device->buffer_lock);
            struct osvgpu_d3d12_resource **link = &device->buffers;
            while (*link && *link != resource) link = &(*link)->next_buffer;
            if (*link) *link = resource->next_buffer;
            ReleaseSRWLockExclusive(&device->buffer_lock);
        }
        struct osvgpu_d3d12_heap_backing *backing = resource->backing;
        if (resource->scanout) osvgpu_d3d12_release_backing(resource->scanout);
        while (resource->texture_pool) {
            struct osvgpu_d3d12_heap_backing *pool = resource->texture_pool;
            resource->texture_pool = pool->pool_next;
            osvgpu_d3d12_release_backing(pool);
        }
        *resource = (struct osvgpu_d3d12_resource){0};
        osvgpu_d3d12_release_backing(backing);
    }
    if (device && heap && heap->backing && heap->backing->device == device) {
        struct osvgpu_d3d12_heap_backing *backing = heap->backing;
        heap->backing = NULL;
        osvgpu_d3d12_release_backing(backing);
    }
}

static HRESULT APIENTRY osvgpu_d3d12_map_heap(D3D12DDI_HDEVICE handle,
    D3D12DDI_HHEAP heap_handle, void **out)
{
    struct osvgpu_d3d12_device *device = osvgpu_d3d12_device_from(handle);
    const struct osvgpu_d3d12_heap *heap = heap_handle.pDrvPrivate;
    if (!out)
        return E_INVALIDARG;
    *out = NULL;
    if (device && InterlockedCompareExchange(&device->removed, 0, 0))
        return D3DDDIERR_DEVICEREMOVED;
    if (!device || !heap || !heap->backing || heap->backing->device != device ||
        heap->backing->cpu_property == D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE)
        return E_INVALIDARG;
    /* The CPU alias shares the pinned allocation and stays valid across unmaps. */
    *out = heap->backing->memory;
    return S_OK;
}

static void APIENTRY osvgpu_d3d12_unmap_heap(D3D12DDI_HDEVICE handle, D3D12DDI_HHEAP heap)
{
    const struct osvgpu_d3d12_device *device = osvgpu_d3d12_device_from(handle);
    const struct osvgpu_d3d12_heap *mapped = heap.pDrvPrivate;
    if (device && mapped && mapped->backing && mapped->backing->device == device &&
        mapped->backing->cpu_property == D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE)
        MemoryBarrier();
}

static BOOL osvgpu_d3d12_mip(const struct osvgpu_d3d12_resource *r, UINT64 index,
    struct osvgpu_mip_level *level)
{
    if (r->gpu_flags & OSVGPU_UMD_RESOURCE_TILED_MIPS) {
        struct osvgpu_mip_layout mips;
        if (osvgpu_mip_layout_from_resource(osvgpu_d3d12_storage_format(r->format), r->width,
                r->height, r->pitch, r->bytes, r->gpu_flags, &mips) || index >= mips.count) return FALSE;
        *level = mips.levels[index];
    } else {
        if (index) return FALSE;
        *level = (struct osvgpu_mip_level){r->width, r->height, r->pitch, 0, r->bytes};
    }
    return TRUE;
}

static void APIENTRY osvgpu_d3d12_check_subresource(D3D12DDI_HDEVICE handle,
    D3D12DDI_HRESOURCE resource_handle, UINT subresource, D3D12DDI_SUBRESOURCE_INFO *info)
{
    const struct osvgpu_d3d12_resource *resource =
        osvgpu_d3d12_resource_from(osvgpu_d3d12_device_from(handle), resource_handle);
    OSVGPU_D3D12_TRACE("D3D12 CheckSubresourceInfo enter index", subresource);
    if (!info) {
        OSVGPU_D3D12_TRACE("D3D12 CheckSubresourceInfo exit", E_POINTER);
        return;
    }
    *info = (D3D12DDI_SUBRESOURCE_INFO){0};
    struct osvgpu_mip_level level;
    if (resource && osvgpu_d3d12_mip(resource, subresource, &level)) {
        info->Offset = level.offset;
        info->RowStride = level.row_bytes;
        info->DepthStride = level.bytes;
    }
    OSVGPU_D3D12_TRACE("D3D12 CheckSubresourceInfo exit row stride", info->RowStride);
    OSVGPU_D3D12_TRACE("D3D12 CheckSubresourceInfo exit depth stride", info->DepthStride);
}
