#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>
#include "osvgpu_umd_d3d9_context.h"

typedef struct osvgpu_d3d9_resource {
    struct osvgpu_d3d9_resource *next;
    BYTE *pixels;
    UINT width, height, depth;
    UINT pitch, slice_pitch, bytes_per_element;
    D3DDDIFORMAT format;
    BOOL buffer, volume, locked;
} osvgpu_d3d9_resource;

typedef struct osvgpu_d3d9_device {
    HANDLE runtime_device;
    HANDLE context;
    PFND3DDDI_DESTROYCONTEXTCB destroy_context;
    osvgpu_d3d9_resource *resources;
} osvgpu_d3d9_device;

static osvgpu_d3d9_resource **resource_slot(osvgpu_d3d9_device *device, HANDLE handle)
{
    if (device == NULL || handle == NULL)
        return NULL;
    for (osvgpu_d3d9_resource **slot = &device->resources; *slot; slot = &(*slot)->next) {
        if (*slot == handle)
            return slot;
    }
    return NULL;
}

static osvgpu_d3d9_resource *find_resource(HANDLE device, HANDLE handle)
{
    osvgpu_d3d9_resource **slot = resource_slot(device, handle);
    return slot ? *slot : NULL;
}

static HRESULT APIENTRY destroy_resource(HANDLE device, HANDLE handle)
{
    osvgpu_d3d9_resource **slot = resource_slot(device, handle);
    if (slot == NULL)
        return E_INVALIDARG;
    osvgpu_d3d9_resource *resource = *slot;
    *slot = resource->next;
    HeapFree(GetProcessHeap(), 0, resource);
    return S_OK;
}

static HRESULT APIENTRY destroy_device(HANDLE handle)
{
    osvgpu_d3d9_device *device = handle;
    if (device == NULL)
        return E_INVALIDARG;

    while (device->resources)
        destroy_resource(device, device->resources);

    D3DDDICB_DESTROYCONTEXT destroy = {.hContext = device->context};
    HRESULT status = device->destroy_context(device->runtime_device, &destroy);
    /* DestroyDevice is terminal. Context reclamation after a callback
     * failure belongs to teardown of the runtime's kernel device. */
    HeapFree(GetProcessHeap(), 0, device);
    return status;
}

static HRESULT APIENTRY create_resource(HANDLE handle, D3DDDIARG_CREATERESOURCE *args)
{
    osvgpu_d3d9_device *device = handle;
    const D3DDDI_RESOURCEFLAGS supported = {
        .Texture = 1, .Volume = 1, .VertexBuffer = 1, .IndexBuffer = 1,
        .CpuOptimized = 1, .HintStatic = 1,
    };
    if (device == NULL || args == NULL || args->hResource == NULL ||
        args->pSurfList == NULL || args->Flags.CaptureBuffer)
        return E_INVALIDARG;
    if (args->Pool != D3DDDIPOOL_SYSTEMMEM || args->SurfCount != 1 ||
        args->MipLevels > 1 || args->MultisampleType != D3DDDIMULTISAMPLE_NONE ||
        args->MultisampleQuality || (args->Flags.Value & ~supported.Value) ||
        (args->Rotation && args->Rotation != D3DDDI_ROTATION_IDENTITY))
        return D3DERR_NOTAVAILABLE;

    const BOOL buffer = args->Flags.VertexBuffer || args->Flags.IndexBuffer;
    const BOOL volume = args->Flags.Volume;
    const D3DDDI_SURFACEINFO *surface = args->pSurfList;
    if (buffer && (args->Flags.Texture || volume ||
                   (args->Flags.VertexBuffer && args->Flags.IndexBuffer)))
        return E_INVALIDARG;
    if (buffer) {
        if ((args->Flags.VertexBuffer && args->Format != D3DDDIFMT_VERTEXDATA) ||
            (args->Flags.IndexBuffer && args->Format != D3DDDIFMT_INDEX16 &&
             args->Format != D3DDDIFMT_INDEX32))
            return D3DERR_NOTAVAILABLE;
    } else if (args->Format != D3DDDIFMT_A8R8G8B8 &&
               args->Format != D3DDDIFMT_X8R8G8B8) {
        return D3DERR_NOTAVAILABLE;
    }

    const UINT element = buffer ? 1 : 4;
    const UINT height = buffer ? 1 : surface->Height;
    const UINT depth = volume ? surface->Depth : 1;
    const UINT pitch = buffer ? surface->Width : surface->SysMemPitch;
    if (!surface->pSysMem || !surface->Width || !height || !depth ||
        (UINT64)surface->Width * element > pitch || height > UINT_MAX / pitch)
        return E_INVALIDARG;
    const UINT slice = volume ? surface->SysMemSlicePitch : height * pitch;
    if (slice < height * pitch || depth > UINT_MAX / slice ||
        (UINT_PTR)surface->pSysMem > UINTPTR_MAX - (UINT64)slice * depth)
        return E_INVALIDARG;

    osvgpu_d3d9_resource *resource = HeapAlloc(GetProcessHeap(), 0, sizeof(*resource));
    if (resource == NULL)
        return E_OUTOFMEMORY;
    *resource = (osvgpu_d3d9_resource){
        .next = device->resources, .pixels = (BYTE *)surface->pSysMem,
        .width = surface->Width, .height = height, .depth = depth,
        .pitch = pitch, .slice_pitch = slice, .bytes_per_element = element,
        .format = args->Format, .buffer = buffer, .volume = volume,
    };
    device->resources = resource;
    args->hResource = resource;
    return S_OK;
}

#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WIN8
static HRESULT APIENTRY create_resource2(HANDLE device, D3DDDIARG_CREATERESOURCE2 *args)
{
    if (args == NULL || args->Flags.CaptureBuffer)
        return E_INVALIDARG;
    if (args->Flags2.Value)
        return D3DERR_NOTAVAILABLE;
    D3DDDIARG_CREATERESOURCE legacy = {
        .Format = args->Format, .Pool = args->Pool,
        .MultisampleType = args->MultisampleType, .MultisampleQuality = args->MultisampleQuality,
        .pSurfList = args->pSurfList, .SurfCount = args->SurfCount,
        .MipLevels = args->MipLevels, .Fvf = args->Fvf, .VidPnSourceId = args->VidPnSourceId,
        .RefreshRate = args->RefreshRate, .hResource = args->hResource,
        .Flags = args->Flags, .Rotation = args->Rotation,
    };
    HRESULT status = create_resource(device, &legacy);
    if (SUCCEEDED(status))
        args->hResource = legacy.hResource;
    return status;
}
#endif

static BOOL region_fits(UINT start, UINT extent, UINT limit)
{
    return extent && start <= limit && extent <= limit - start;
}

static BYTE *pixel_at(const osvgpu_d3d9_resource *resource, UINT x, UINT y, UINT z)
{
    return resource->pixels + z * resource->slice_pitch + y * resource->pitch +
        x * resource->bytes_per_element;
}

static BOOL box_fits(const osvgpu_d3d9_resource *resource, const D3DDDIBOX *box)
{
    return region_fits(box->Left, box->Right - box->Left, resource->width) &&
        region_fits(box->Top, box->Bottom - box->Top, resource->height) &&
        region_fits(box->Front, box->Back - box->Front, resource->depth);
}

static D3DDDIBOX rect_box(const RECT *rect)
{
    return (D3DDDIBOX){
        .Left = rect->left, .Right = rect->right, .Top = rect->top, .Bottom = rect->bottom,
        .Front = 0, .Back = 1,
    };
}

static HRESULT APIENTRY lock_resource(HANDLE device, D3DDDIARG_LOCK *args)
{
    if (args == NULL || args->SubResourceIndex)
        return E_INVALIDARG;
    osvgpu_d3d9_resource *resource = find_resource(device, args->hResource);
    const D3DDDI_LOCKFLAGS supported = {
        .ReadOnly = 1, .WriteOnly = 1, .RangeValid = 1, .AreaValid = 1,
        .BoxValid = 1, .NotifyOnly = 1, .DoNotWait = 1,
    };
    if (resource == NULL || resource->locked || (args->Flags.Value & ~supported.Value) ||
        (args->Flags.ReadOnly && args->Flags.WriteOnly) ||
        args->Flags.RangeValid + args->Flags.AreaValid + args->Flags.BoxValid > 1)
        return E_INVALIDARG;

    BYTE *data = resource->pixels;
    if (args->Flags.RangeValid) {
        if (!resource->buffer || !region_fits(args->Range.Offset, args->Range.Size, resource->width))
            return E_INVALIDARG;
        data += args->Range.Offset;
    } else if (args->Flags.AreaValid || args->Flags.BoxValid) {
        const D3DDDIBOX box = args->Flags.AreaValid ? rect_box(&args->Area) : args->Box;
        if (resource->buffer || !!args->Flags.BoxValid != resource->volume ||
            !box_fits(resource, &box))
            return E_INVALIDARG;
        data = pixel_at(resource, box.Left, box.Top, box.Front);
    }
    resource->locked = TRUE;
    args->pSurfData = data;
    args->Pitch = resource->pitch;
    args->SlicePitch = resource->slice_pitch;
    return S_OK;
}

static HRESULT APIENTRY unlock_resource(HANDLE device, const D3DDDIARG_UNLOCK *args)
{
    if (args == NULL || args->SubResourceIndex || args->Flags.Reserved)
        return E_INVALIDARG;
    osvgpu_d3d9_resource *resource = find_resource(device, args->hResource);
    if (resource == NULL || !resource->locked)
        return E_INVALIDARG;
    resource->locked = FALSE;
    return S_OK;
}

static HRESULT copy_box(HANDLE device, HANDLE dst_handle, HANDLE src_handle,
                        UINT x, UINT y, UINT z, const D3DDDIBOX *box, BOOL volume)
{
    const osvgpu_d3d9_resource *dst = find_resource(device, dst_handle);
    const osvgpu_d3d9_resource *src = find_resource(device, src_handle);
    const UINT width = box->Right - box->Left;
    const UINT height = box->Bottom - box->Top;
    const UINT depth = box->Back - box->Front;
    if (!dst || !src || dst->locked || src->locked || dst->buffer || src->buffer ||
        dst->volume != volume || src->volume != volume || dst->format != src->format ||
        !box_fits(src, box) || !region_fits(x, width, dst->width) ||
        !region_fits(y, height, dst->height) || !region_fits(z, depth, dst->depth))
        return E_INVALIDARG;

    const BYTE *first_src = pixel_at(src, box->Left, box->Top, box->Front);
    BYTE *first_dst = pixel_at(dst, x, y, z);
    const UINT row_bytes = width * src->bytes_per_element;
    const BYTE *end_src = pixel_at(src, box->Left, box->Bottom - 1, box->Back - 1) + row_bytes;
    BYTE *end_dst = pixel_at(dst, x, y + height - 1, z + depth - 1) + row_bytes;
    /* Aliased pitches can differ. Snapshot the source before any destination write. */
    BYTE *snapshot = NULL;
    const SIZE_T slice_bytes = (SIZE_T)row_bytes * height;
    if ((UINT_PTR)first_src < (UINT_PTR)end_dst && (UINT_PTR)first_dst < (UINT_PTR)end_src) {
        if (slice_bytes > (SIZE_T)-1 / depth)
            return E_OUTOFMEMORY;
        snapshot = HeapAlloc(GetProcessHeap(), 0, slice_bytes * depth);
        if (!snapshot)
            return E_OUTOFMEMORY;
        for (UINT slice = 0; slice < depth; ++slice)
            for (UINT row = 0; row < height; ++row)
                memcpy(snapshot + slice * slice_bytes + (SIZE_T)row * row_bytes,
                       pixel_at(src, box->Left, box->Top + row, box->Front + slice), row_bytes);
    }

    for (UINT slice = 0; slice < depth; ++slice) {
        for (UINT row = 0; row < height; ++row) {
            const BYTE *input = snapshot ? snapshot + slice * slice_bytes + (SIZE_T)row * row_bytes
                                         : pixel_at(src, box->Left, box->Top + row, box->Front + slice);
            memcpy(pixel_at(dst, x, y + row, z + slice), input, row_bytes);
        }
    }
    if (snapshot)
        HeapFree(GetProcessHeap(), 0, snapshot);
    return S_OK;
}

static HRESULT APIENTRY blt(HANDLE device, const D3DDDIARG_BLT *args)
{
    if (!args || args->SrcSubResourceIndex || args->DstSubResourceIndex)
        return E_INVALIDARG;
    const D3DDDIBOX box = rect_box(&args->SrcRect);
    const D3DDDIBOX dst = rect_box(&args->DstRect);
    if (args->Flags.Value || dst.Right - dst.Left != box.Right - box.Left ||
        dst.Bottom - dst.Top != box.Bottom - box.Top)
        return D3DERR_NOTAVAILABLE;
    return copy_box(device, args->hDstResource, args->hSrcResource, dst.Left, dst.Top, 0, &box, FALSE);
}

#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WIN8
/* These system-memory copies finish synchronously. There is no outstanding GPU
 * reader to wait on for NO_OVERWRITE or backing to rename for DISCARD. */
static BOOL supported_copy_flags(UINT flags)
{
    return flags == 0 || flags == D3DDDI_COPY_NO_OVERWRITE || flags == D3DDDI_COPY_DISCARD;
}

static HRESULT APIENTRY tex_blt1(HANDLE device, const D3DDDIARG_TEXBLT1 *args)
{
    if (!args || args->CubeMapFace)
        return E_INVALIDARG;
    if (!supported_copy_flags(args->CopyFlags))
        return D3DERR_NOTAVAILABLE;
    const D3DDDIBOX box = rect_box(&args->SrcRect);
    return copy_box(device, args->hDstResource, args->hSrcResource,
                    args->DstPoint.x, args->DstPoint.y, 0, &box, FALSE);
}

static HRESULT APIENTRY vol_blt1(HANDLE device, const D3DDDIARG_VOLUMEBLT1 *args)
{
    if (!args)
        return E_INVALIDARG;
    if (!supported_copy_flags(args->CopyFlags))
        return D3DERR_NOTAVAILABLE;
    return copy_box(device, args->hDstResource, args->hSrcResource,
                    args->DstX, args->DstY, args->DstZ, &args->SrcBox, TRUE);
}

static HRESULT APIENTRY buf_blt1(HANDLE device, const D3DDDIARG_BUFFERBLT1 *args)
{
    if (!args)
        return E_INVALIDARG;
    if (!supported_copy_flags(args->CopyFlags))
        return D3DERR_NOTAVAILABLE;
    const osvgpu_d3d9_resource *dst = find_resource(device, args->hDstResource);
    const osvgpu_d3d9_resource *src = find_resource(device, args->hSrcResource);
    if (!dst || !src || dst->locked || src->locked || !dst->buffer || !src->buffer ||
        !region_fits(args->SrcRange.Offset, args->SrcRange.Size, src->width) ||
        !region_fits(args->Offset, args->SrcRange.Size, dst->width))
        return E_INVALIDARG;
    memmove(dst->pixels + args->Offset, src->pixels + args->SrcRange.Offset, args->SrcRange.Size);
    return S_OK;
}
#endif

static HRESULT APIENTRY flush(HANDLE device)
{
    /* All supported transfers complete synchronously on the CPU. */
    return device ? S_OK : E_INVALIDARG;
}

#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM2_0
static HRESULT APIENTRY trim_residency_set(HANDLE device, D3DDDIARG_TRIMRESIDENCYSET *args)
{
    /* Borrowed system-memory backing never enters the GPU residency set. */
    return device && args ? S_OK : E_INVALIDARG;
}
#endif

HRESULT osvgpu_d3d9_create_device_state(D3DDDIARG_CREATEDEVICE *args)
{
    static const D3DDDI_DEVICEFUNCS funcs = {
        .pfnDestroyDevice = destroy_device,
        .pfnCreateResource = create_resource, .pfnDestroyResource = destroy_resource,
        .pfnLock = lock_resource, .pfnUnlock = unlock_resource, .pfnBlt = blt, .pfnFlush = flush,
#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WIN8
        .pfnCreateResource2 = create_resource2,
        .pfnTexBlt1 = tex_blt1, .pfnVolBlt1 = vol_blt1, .pfnBufBlt1 = buf_blt1,
#endif
#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM2_0
        .pfnTrimResidencySet = trim_residency_set,
#endif
    };
    D3DDDICB_CREATECONTEXT create = {0};

    if (args == NULL || args->hDevice == NULL || args->pDeviceFuncs == NULL ||
        args->pCallbacks == NULL || args->pCallbacks->pfnCreateContextCb == NULL ||
        args->pCallbacks->pfnDestroyContextCb == NULL)
        return E_INVALIDARG;
    if (args->Interface != 9)
        return D3DERR_NOTAVAILABLE;

    osvgpu_d3d9_device *device = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*device));
    if (device == NULL)
        return E_OUTOFMEMORY;

    device->runtime_device = args->hDevice;
    device->destroy_context = args->pCallbacks->pfnDestroyContextCb;

    HRESULT status = args->pCallbacks->pfnCreateContextCb(device->runtime_device, &create);
    if (FAILED(status) || create.hContext == NULL) {
        HeapFree(GetProcessHeap(), 0, device);
        return FAILED(status) ? status : E_FAIL;
    }

    device->context = create.hContext;
    *args->pDeviceFuncs = funcs;
    args->hDevice = device;
    return S_OK;
}
