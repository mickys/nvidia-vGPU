#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <string.h>
#include <d3dumddi.h>
#include <dxgiformat.h>
#include "osvgpu/umd_protocol.h"
#include "osvgpu/mip_layout.h"
#include "osvgpu/spirv_graphics.h"
#include "osvgpu/draw.h"
#include "osvgpu/texture.h"
#include "osvgpu/compiler.h"
#include "osvgpu/shader.h"
#include "../src/um/osvgpu_d3d9_combiner.h"

#ifndef OSVGPU_INTERNAL_D3D9_HAL
#define OSVGPU_INTERNAL_D3D9_HAL 0
#endif
#if OSVGPU_INTERNAL_D3D9_HAL
#define HAL_SWITCH "on"
#define X8_TARGET_FORMAT OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM
#else
#define HAL_SWITCH "off"
#define X8_TARGET_FORMAT OSVGPU_DXGI_FORMAT_BGRX8_UNORM
#endif

#define CHECK(test) do { \
    if (!(test)) { \
        fprintf(stderr, "line %d: %s failed\n", __LINE__, #test); \
        return 1; \
    } \
} while (0)

static int runtime_device;
static int runtime_context;
static unsigned creates, destroys;
static HRESULT create_status, destroy_status;
static BOOL omit_context;
static BOOL unexpected_callback;

static int runtime_target;
static unsigned allocations, deallocations, synchronous_deallocations;
static HRESULT allocate_status, deallocate_status;
static BOOL omit_allocation;
static const void *target_backing;
static const void *failed_target_backing;
static osvgpu_wddm_command commands[2];
static D3DDDI_ALLOCATIONLIST lists[2];
static unsigned renders, buffer_index;
static HRESULT render_status;
static UINT initial_command_size = sizeof(commands[0]), initial_list_size = 1;
static BOOL omit_command_buffer, omit_allocation_list, short_replacement;
static BOOL zero_next_command, zero_next_list;
static BOOL alpha_mode;
/* The depth surface: its own runtime handle and allocation 3. */
static int runtime_depth;
static int runtime_texture;
static unsigned depth_clears, depth_frees;
static osvgpu_wddm_command last_depth_clear;

/* A timestamp query's report buffer, allocation 5, and the "GPU" writing it. */
static void *report_pages;
static unsigned report_allocations, report_frees, time_packets;
static BOOL lose_report;
static const UINT64 gpu_time = 0x0123456789abcdefull;

static HRESULT APIENTRY render_target(HANDLE device, D3DDDICB_RENDER *args)
{
    ++renders;
    const struct osvgpu_wddm_timestamp *timing =
        (const struct osvgpu_wddm_timestamp *)&commands[buffer_index];
    if (timing->operation == OSVGPU_WDDM_COMMAND_TIMESTAMP) {
        const D3DDDI_ALLOCATIONLIST *used = &lists[buffer_index];
        if (args->CommandLength != sizeof(*timing) || args->NumAllocations != 1 ||
            used->hAllocation != 5 || used->Value != 1 || timing->reserved ||
            timing->magic != OSVGPU_WDDM_COMMAND_MAGIC || timing->size != sizeof(*timing) ||
            timing->version != OSVGPU_WDDM_COMMAND_VERSION || !timing->marker ||
            !report_pages ||
            ((const struct osvgpu_timestamp_report *)report_pages)->marker != ~timing->marker) {
            unexpected_callback = TRUE;
            return E_UNEXPECTED;
        }
        ++time_packets;
        if (!lose_report)
            *(struct osvgpu_timestamp_report *)report_pages =
                (struct osvgpu_timestamp_report){.marker = timing->marker,
                                                 .nanoseconds = gpu_time + time_packets};
        args->pNewCommandBuffer = &commands[1];
        args->NewCommandBufferSize = sizeof(commands[1]);
        args->pNewAllocationList = &lists[1];
        args->NewAllocationListSize = 1;
        buffer_index = 1;
        return S_OK;
    }
    const osvgpu_wddm_command *command = &commands[buffer_index];
    const osvgpu_wddm_rect_fill *rect = (const osvgpu_wddm_rect_fill *)command;
    const D3DDDI_ALLOCATIONLIST *list = &lists[buffer_index];
    const FLOAT expected[] = {0x12 / 255.0f, 0x78 / 255.0f, 0xe4 / 255.0f, 1.0f};
    if (command->operation == OSVGPU_WDDM_COMMAND_CLEAR_DEPTH) {
        if (args->CommandLength != sizeof(*command) || args->NumAllocations != 1 ||
            list->hAllocation != 3 || list->Value != 1 || command->width != 65 ||
            command->height != 9 ||
            (command->format != OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT &&
             command->format != OSVGPU_DXGI_FORMAT_D16_UNORM)) {
            unexpected_callback = TRUE;
            return E_UNEXPECTED;
        }
        ++depth_clears;
        last_depth_clear = *command;
        args->pNewCommandBuffer = &commands[1];
        args->NewCommandBufferSize = sizeof(commands[1]);
        args->pNewAllocationList = &lists[1];
        args->NewAllocationListSize = 1;
        buffer_index = 1;
        return S_OK;
    }
    if (alpha_mode) {
        const BOOL partial = rect->operation == OSVGPU_WDDM_COMMAND_FILL_RECT;
        const UINT color = partial ? 0x7bde2468u : 0x2913579bu;
        const FLOAT rgba[] = {0x13 / 255.0f, 0x57 / 255.0f,
                              0x9b / 255.0f, 0x29 / 255.0f};
        if (device != &runtime_device || args->hContext != &runtime_context ||
            args->NumAllocations != 1 || list->hAllocation != 2 || list->Value != 1 ||
            (partial ? (args->CommandLength != sizeof(*rect) ||
                        rect->left != 1 || rect->top != 2 || rect->right != 5 ||
                        rect->bottom != 6 || rect->color != color) :
                       (args->CommandLength != sizeof(*command) ||
                        command->format != OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM ||
                        memcmp(command->rgba, rgba, sizeof(rgba))))) {
            unexpected_callback = TRUE;
            return E_UNEXPECTED;
        }
        if (SUCCEEDED(render_status)) {
            for (UINT y = partial ? 2 : 0; y < (partial ? 6u : 9u); ++y)
                for (UINT x = partial ? 1 : 0; x < (partial ? 5u : 65u); ++x)
                    ((UINT *)((BYTE *)target_backing + y * 512))[x] = color;
        }
        args->pNewCommandBuffer = &commands[1];
        args->NewCommandBufferSize = sizeof(commands[1]);
        args->pNewAllocationList = &lists[1];
        args->NewAllocationListSize = 1;
        if (SUCCEEDED(render_status)) buffer_index = 1;
        return render_status;
    }
    if (device != &runtime_device || args->hContext != &runtime_context ||
        (rect->operation == OSVGPU_WDDM_COMMAND_FILL_RECT &&
         (args->CommandLength != sizeof(*rect) || rect->left != 0 || rect->top != 0 ||
          rect->right != 64 || rect->bottom != 9 || rect->color != 0xff1278e4u ||
          rect->magic != OSVGPU_WDDM_COMMAND_MAGIC ||
          rect->version != OSVGPU_WDDM_COMMAND_VERSION || rect->size != sizeof(*rect))) ||
        args->CommandOffset ||
        (rect->operation != OSVGPU_WDDM_COMMAND_FILL_RECT &&
         args->CommandLength != sizeof(*command)) ||
        args->NumAllocations != 1 || args->NumPatchLocations ||
        args->Flags.Value || args->BroadcastContextCount ||
        command->magic != OSVGPU_WDDM_COMMAND_MAGIC ||
        command->version != OSVGPU_WDDM_COMMAND_VERSION ||
        (rect->operation != OSVGPU_WDDM_COMMAND_FILL_RECT &&
         (command->size != sizeof(*command) || command->operation != OSVGPU_WDDM_COMMAND_CLEAR_TARGET ||
          command->allocation_index || command->reserved || command->width != 65 ||
          command->height != 9 || command->pitch != 512 ||
          command->format != X8_TARGET_FORMAT ||
          memcmp(command->rgba, expected, sizeof(expected)))) ||
        list->hAllocation != 2 || list->Value != 1) {
        unexpected_callback = TRUE;
        return E_UNEXPECTED;
    }

    /* Even a failing callback can write output fields. */
    args->pNewCommandBuffer = zero_next_command ? NULL : &commands[1];
    args->NewCommandBufferSize = zero_next_command ? 0 : short_replacement ? 1 : sizeof(commands[1]);
    args->pNewAllocationList = zero_next_list ? NULL : &lists[1];
    args->NewAllocationListSize = zero_next_list ? 0 : 1;
    if (SUCCEEDED(render_status))
        buffer_index = 1;
    return render_status;
}

/* As a HAL the table has no pfnCreateResource: the same request goes through
 * pfnCreateResource2. */
#ifdef OSVGPU_INDEX_PROBE
int check_index_callback(HANDLE device, const D3DDDI_DEVICEFUNCS *funcs);
#endif

static HRESULT create_resource(const D3DDDI_DEVICEFUNCS *funcs, HANDLE device,
                               D3DDDIARG_CREATERESOURCE *args)
{
#if OSVGPU_INTERNAL_D3D9_HAL
    D3DDDIARG_CREATERESOURCE2 live = {
        .Format = args->Format, .Pool = args->Pool,
        .MultisampleType = args->MultisampleType, .MultisampleQuality = args->MultisampleQuality,
        .pSurfList = args->pSurfList, .SurfCount = args->SurfCount,
        .MipLevels = args->MipLevels, .Fvf = args->Fvf, .VidPnSourceId = args->VidPnSourceId,
        .RefreshRate = args->RefreshRate, .hResource = args->hResource,
        .Flags = args->Flags, .Rotation = args->Rotation,
    };
    const HRESULT status = funcs->pfnCreateResource2(device, &live);
    args->hResource = live.hResource;
    return status;
#else
    return funcs->pfnCreateResource(device, args);
#endif
}

#if OSVGPU_INTERNAL_D3D9_HAL
static unsigned queue_creates, queue_destroys, residencies, paging_waits;
static HRESULT queue_status, resident_status, wait_status;
static UINT64 resident_fence, waited_fence;
static BOOL omit_queue;

static HRESULT APIENTRY create_queue(HANDLE device, D3DDDICB_CREATEPAGINGQUEUE *args)
{
    ++queue_creates;
    if (device != &runtime_device || args->Priority != D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL)
        return E_UNEXPECTED;
    if (!omit_queue) {
        args->hPagingQueue = 7;
        args->hSyncObject = 8;
    }
    return queue_status;
}

static HRESULT APIENTRY destroy_queue(HANDLE device, const D3DDDI_DESTROYPAGINGQUEUE *args)
{
    ++queue_destroys;
    return device == &runtime_device && args->hPagingQueue == 7 ? S_OK : E_UNEXPECTED;
}

static HRESULT APIENTRY make_resident(HANDLE device, D3DDDI_MAKERESIDENT *args)
{
    ++residencies;
    if (device != &runtime_device || args->hPagingQueue != 7 || args->NumAllocations != 1 ||
        !args->AllocationList || (args->AllocationList[0] != 2 && args->AllocationList[0] != 3 /* depth */ &&
         args->AllocationList[0] != 4 /* texture */ && args->AllocationList[0] != 5 /* report */ &&
         args->AllocationList[0] != 9))
        return E_UNEXPECTED;
    args->PagingFenceValue = resident_fence;
    return resident_status;
}

static HRESULT APIENTRY wait_paging(HANDLE device,
                                    const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *args)
{
    ++paging_waits;
    if (device != &runtime_device || args->ObjectCount != 1 || args->ObjectHandleArray[0] != 8)
        return E_UNEXPECTED;
    waited_fence = args->FenceValueArray[0];
    return wait_status;
}
#endif

static BOOL address_committed(const void *address)
{
    MEMORY_BASIC_INFORMATION info;
    return VirtualQuery(address, &info, sizeof(info)) && info.State == MEM_COMMIT;
}

static BOOL backing_committed(void)
{
    return address_committed(target_backing);
}

/* The target is 65x9, or, for a chain that starts a level down (card #204),
 * 32x4 with rows of 256 bytes. */
static BOOL half_target;

/* The last description a texture was allocated with, and its pages. */
static osvgpu_umd_resource_desc texture_allocation;
static BYTE *texture_pages;

#if OSVGPU_INTERNAL_D3D9_HAL
/* What the miniport would hold of each allocation a draw lists, by handle:
 * the numbers of the description the driver passed to pfnAllocateCb, at an
 * address of the test's, 16 MiB apart. draw_render gives these to the checks
 * the miniport runs on a draw packet. */
enum { RECORDS = 160 };
static struct osvgpu_draw_allocation records[RECORDS];

static void record_allocation(D3DKMT_HANDLE handle, const void *data, UINT size)
{
    const osvgpu_umd_resource_desc *desc = data;
    if (handle >= RECORDS)
        return;
    memset(&records[handle], 0, sizeof(records[handle]));
    if (!desc || (size && size != sizeof(*desc)) || desc->magic != OSVGPU_UMD_RESOURCE_MAGIC)
        return;
    records[handle] = (struct osvgpu_draw_allocation){
        0x10000000ull + handle * 0x1000000ull, desc->allocation_bytes, desc->flags,
        desc->width, desc->height, desc->pitch, desc->format};
}
#else
static void record_allocation(D3DKMT_HANDLE handle, const void *data, UINT size)
{
    (void)handle; (void)data; (void)size;
}
#endif

static HRESULT APIENTRY allocate_target(HANDLE device, D3DDDICB_ALLOCATE *args)
{
    ++allocations;
#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WIN7
    D3DDDI_ALLOCATIONINFO2 *info = args->pAllocationInfo2;
#else
    D3DDDI_ALLOCATIONINFO *info = args->pAllocationInfo;
#endif
    if (args->hResource == &runtime_depth && info && info->pPrivateDriverData) {
        const osvgpu_umd_resource_desc *z = info->pPrivateDriverData;
        struct osvgpu_mip_level level;
        if (z->flags != OSVGPU_UMD_RESOURCE_DEPTH ||
            (z->format != OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT && z->format != OSVGPU_DXGI_FORMAT_D16_UNORM) ||
            osvgpu_depth_layout_make(z->format, 65, 9, &level) ||
            z->width != 65 || z->height != 9 || z->pitch != level.row_bytes ||
            z->allocation_bytes < level.bytes || z->allocation_bytes % 4096u ||
            z->user_address != (UINT64)(ULONG_PTR)info->pSystemMem)
            return E_UNEXPECTED;
        info->hAllocation = 3;
        record_allocation(3, z, info->PrivateDriverDataSize);
        return S_OK;
    }
    if (args->hResource == &runtime_texture && info) {
        texture_pages = (BYTE *)(UINT_PTR)info->pSystemMem;
        if (info->pPrivateDriverData &&
            info->PrivateDriverDataSize == sizeof(texture_allocation))
            memcpy(&texture_allocation, info->pPrivateDriverData, sizeof(texture_allocation));
        info->hAllocation = 4;
        record_allocation(4, info->pPrivateDriverData, info->PrivateDriverDataSize);
        return S_OK;
    }
    if (!args->hResource) {
        const osvgpu_umd_resource_desc *report = info ? info->pPrivateDriverData : NULL;
        if (device != &runtime_device || args->NumAllocations != 1 || !report ||
            report->flags != OSVGPU_UMD_RESOURCE_BUFFER ||
            report->width < OSVGPU_TIMESTAMP_REPORT_BYTES || report->allocation_bytes != 4096 ||
            report->user_address != (UINT64)(ULONG_PTR)info->pSystemMem)
            return E_UNEXPECTED;
        ++report_allocations;
        report_pages = (void *)(UINT_PTR)info->pSystemMem;
        info->hAllocation = 5;
        record_allocation(5, report, info->PrivateDriverDataSize);
        return S_OK;
    }
    if (device != &runtime_device || args->hResource != &runtime_target ||
        args->NumAllocations != 1 || !info || !info->pSystemMem ||
        !info->pPrivateDriverData || info->PrivateDriverDataSize != sizeof(osvgpu_umd_resource_desc))
        return E_UNEXPECTED;
    const osvgpu_umd_resource_desc *desc = info->pPrivateDriverData;
    target_backing = info->pSystemMem;
    if (desc->magic != OSVGPU_UMD_RESOURCE_MAGIC || desc->version != OSVGPU_UMD_RESOURCE_VERSION ||
        desc->size != sizeof(*desc) || desc->flags ||
        desc->width != (half_target ? 32u : 65u) || desc->height != (half_target ? 4u : 9u) ||
        desc->pitch != (half_target ? 256u : 512u) ||
        desc->allocation_bytes != (half_target ? 4096u : 8192u) ||
        desc->format != (alpha_mode ? OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM :
                         X8_TARGET_FORMAT) ||
        desc->user_address != (UINT64)(ULONG_PTR)target_backing || !backing_committed())
        return E_UNEXPECTED;
    if (FAILED(allocate_status))
        return allocate_status;
    args->hKMResource = 1;
    if (!omit_allocation) {
        info->hAllocation = 2;
        record_allocation(2, desc, info->PrivateDriverDataSize);
    }
    return S_OK;
}

static HRESULT APIENTRY deallocate_target(HANDLE device, const D3DDDICB_DEALLOCATE *args)
{
    if (!args->hResource && args->NumAllocations == 1 && args->HandleList &&
        args->HandleList[0] == 5) {
        ++report_frees;
        return S_OK;
    }
    if (args->hResource == &runtime_depth) {
        ++depth_frees;
        return S_OK;
    }
    if (args->hResource == &runtime_texture)
        return S_OK;
    ++deallocations;
    if (device != &runtime_device || args->hResource != &runtime_target || args->NumAllocations ||
        args->HandleList || !backing_committed())
        return E_UNEXPECTED;
    return deallocate_status;
}

/* An allocation a submission has named is destroyed synchronously (card #62):
 * the call returns only after that work, so the pages are free to go then. */
static HRESULT APIENTRY deallocate_synchronously(HANDLE device, const D3DDDICB_DEALLOCATE2 *args)
{
    if (!args->hResource && args->NumAllocations == 1 && args->HandleList &&
        args->HandleList[0] == 5) {
        if (!args->Flags.SynchronousDestroy) return E_UNEXPECTED;
        ++report_frees;
        return S_OK;
    }
    if (args->hResource == &runtime_depth) {
        if (!args->Flags.SynchronousDestroy) return E_UNEXPECTED;
        ++depth_frees;
        return S_OK;
    }
    ++synchronous_deallocations;
    if (device != &runtime_device || args->hResource != &runtime_target || args->NumAllocations ||
        args->HandleList || !args->Flags.SynchronousDestroy || args->Flags.AssumeNotInUse ||
        !backing_committed())
        return E_UNEXPECTED;
    return deallocate_status;
}

static unsigned read_locks, read_unlocks;
static HRESULT read_lock_status, read_unlock_status;
static BOOL read_null_mapping;

static HRESULT APIENTRY lock_readback(HANDLE device, D3DDDICB_LOCK *args)
{
    ++read_locks;
    if (device != &runtime_device || args->hAllocation != 2 ||
        !args->Flags.LockEntire || !args->Flags.ReadOnly || args->Flags.WriteOnly)
        return E_UNEXPECTED;
    if (FAILED(read_lock_status))
        return read_lock_status;
    args->pData = read_null_mapping ? NULL : (void *)target_backing;
    return S_OK;
}

static HRESULT APIENTRY unlock_readback(HANDLE device, const D3DDDICB_UNLOCK *args)
{
    ++read_unlocks;
    if (device != &runtime_device || args->NumAllocations != 1 ||
        !args->phAllocations || args->phAllocations[0] != 2)
        return E_UNEXPECTED;
    return read_unlock_status;
}

static int check_alpha_fill(HANDLE device, const D3DDDI_DEVICEFUNCS *funcs)
{
    BYTE pixels[9 * 272];
    memset(pixels, 0xa5, sizeof(pixels));
    D3DDDI_SURFACEINFO gpu_surface = {.Width = 65, .Height = 9};
    D3DDDIARG_CREATERESOURCE gpu = {
        .hResource = &runtime_target, .Pool = D3DDDIPOOL_VIDEOMEMORY,
        .Format = D3DDDIFMT_A8R8G8B8, .pSurfList = &gpu_surface, .SurfCount = 1,
        .Flags = {.RenderTarget = 1, .NotLockable = 1},
    };
    alpha_mode = TRUE;
    gpu.Format = D3DDDIFMT_R5G6B5;
    CHECK(create_resource(funcs, device, &gpu) == D3DERR_NOTAVAILABLE);
    gpu.Format = D3DDDIFMT_A8R8G8B8;
    CHECK(create_resource(funcs, device, &gpu) == S_OK);
    D3DDDIARG_SETRENDERTARGET bind = {.hRenderTarget = gpu.hResource};
    CHECK(funcs->pfnSetRenderTarget(device, &bind) == S_OK);
    D3DDDIARG_CLEAR clear = {.Flags = D3DCLEAR_TARGET, .FillColor = 0x2913579bu};
    CHECK(funcs->pfnClear(device, &clear, 0, NULL) == S_OK);
    D3DDDIARG_COLORFILL fill = {
        .hResource = gpu.hResource, .DstRect = {1, 2, 5, 6}, .Color = 0x7bde2468u,
    };
    CHECK(funcs->pfnColorFill(device, &fill) == S_OK);
    D3DDDI_SURFACEINFO cpu_surface = {
        .Width = 65, .Height = 9, .pSysMem = pixels, .SysMemPitch = 272,
    };
    D3DDDIARG_CREATERESOURCE cpu = {
        .hResource = &cpu_surface, .Pool = D3DDDIPOOL_SYSTEMMEM,
        .Format = D3DDDIFMT_A8R8G8B8, .pSurfList = &cpu_surface, .SurfCount = 1,
    };
    CHECK(create_resource(funcs, device, &cpu) == S_OK);
    D3DDDIARG_BLT blt = {
        .hSrcResource = gpu.hResource, .hDstResource = cpu.hResource,
        .SrcRect = {0, 0, 65, 9}, .DstRect = {0, 0, 65, 9},
    };
    const unsigned prior_locks = read_locks, prior_unlocks = read_unlocks;
    CHECK(funcs->pfnBlt(device, &blt) == S_OK &&
          read_locks == prior_locks + 1 && read_unlocks == prior_unlocks + 1);
    for (UINT y = 0; y < 9; ++y) {
        for (UINT x = 0; x < 65; ++x)
            CHECK(((UINT *)(pixels + y * 272))[x] ==
                  (x >= 1 && x < 5 && y >= 2 && y < 6 ? 0x7bde2468u : 0x2913579bu));
        for (UINT pad = 260; pad < 272; ++pad)
            CHECK(pixels[y * 272 + pad] == 0xa5);
    }
    CHECK(funcs->pfnDestroyResource(device, cpu.hResource) == S_OK);
    CHECK(funcs->pfnDestroyResource(device, gpu.hResource) == S_OK);
    alpha_mode = FALSE;
    return 0;
}

static int check_readback(HANDLE device, const D3DDDI_DEVICEFUNCS *funcs)
{
    BYTE pixels[9 * 272];
    memset(pixels, 0xa5, sizeof(pixels));
    const D3DDDI_SURFACEINFO gpu_surface = {.Width = 65, .Height = 9};
    D3DDDIARG_CREATERESOURCE gpu = {
        .hResource = &runtime_target, .Pool = D3DDDIPOOL_VIDEOMEMORY,
        .Format = D3DDDIFMT_X8R8G8B8, .pSurfList = &gpu_surface, .SurfCount = 1,
        .Flags = {.RenderTarget = 1, .NotLockable = 1},
    };
    CHECK(create_resource(funcs, device, &gpu) == S_OK);
    D3DDDI_SURFACEINFO cpu_surface = {
        .Width = 65, .Height = 9, .pSysMem = pixels, .SysMemPitch = 272,
    };
    D3DDDIARG_CREATERESOURCE cpu = {
        .hResource = &cpu_surface, .Pool = D3DDDIPOOL_SYSTEMMEM,
        .Format = D3DDDIFMT_X8R8G8B8, .pSurfList = &cpu_surface, .SurfCount = 1,
    };
    CHECK(create_resource(funcs, device, &cpu) == S_OK);
    for (UINT row = 0; row < 9; ++row)
        for (UINT col = 0; col < 65; ++col)
            ((UINT *)((BYTE *)target_backing + row * 512))[col] = 0x12000000u | row * 256u | col;
    D3DDDIARG_BLT blt = {
        .hSrcResource = gpu.hResource, .hDstResource = cpu.hResource,
        .SrcRect = {0, 0, 65, 9}, .DstRect = {0, 0, 65, 9},
    };
    CHECK(funcs->pfnBlt(device, &blt) == S_OK && read_locks == 1 && read_unlocks == 1);
    for (UINT row = 0; row < 9; ++row) {
        for (UINT col = 0; col < 65; ++col)
            CHECK(((UINT *)(pixels + row * 272))[col] == (0x12000000u | row * 256u | col));
        for (UINT pad = 260; pad < 272; ++pad)
            CHECK(pixels[row * 272 + pad] == 0xa5);
    }
    blt.SrcRect = (RECT){63, 7, 65, 9};
    blt.DstRect = (RECT){1, 1, 3, 3};
    CHECK(funcs->pfnBlt(device, &blt) == S_OK &&
        ((UINT *)(pixels + 272))[1] == (0x12000000u | 7 * 256u | 63));
    D3DDDIARG_LOCK cpu_lock = {.hResource = cpu.hResource};
    D3DDDIARG_UNLOCK cpu_unlock = {.hResource = cpu.hResource};
    CHECK(funcs->pfnLock(device, &cpu_lock) == S_OK);
    CHECK(funcs->pfnBlt(device, &blt) == E_INVALIDARG);
    CHECK(funcs->pfnUnlock(device, &cpu_unlock) == S_OK);
    const unsigned prior_locks = read_locks, prior_unlocks = read_unlocks;
    blt.SrcRect.right = 66;
    CHECK(funcs->pfnBlt(device, &blt) != S_OK && read_locks == prior_locks);
    blt.SrcRect.right = 65;
    read_lock_status = E_ACCESSDENIED;
    CHECK(funcs->pfnBlt(device, &blt) == E_ACCESSDENIED &&
        read_locks == prior_locks + 1 && read_unlocks == prior_unlocks);
    read_lock_status = S_OK;
    read_null_mapping = TRUE;
    CHECK(funcs->pfnBlt(device, &blt) == E_FAIL && read_unlocks == prior_unlocks + 1);
    read_null_mapping = FALSE;
    read_unlock_status = E_ACCESSDENIED;
    CHECK(funcs->pfnBlt(device, &blt) == E_ACCESSDENIED && read_unlocks == prior_unlocks + 2);
    read_unlock_status = S_OK;
    CHECK(funcs->pfnDestroyResource(device, cpu.hResource) == S_OK);
    CHECK(funcs->pfnDestroyResource(device, gpu.hResource) == S_OK);
    CHECK(funcs->pfnBlt(device, &blt) == E_INVALIDARG && read_locks == prior_locks + 3);
    return 0;
}

#if OSVGPU_INTERNAL_D3D9_HAL
static unsigned video_locks, video_unlocks, video_write_locks;

static unsigned fail_lock_call; /* the 1-based lock_video call to fail, 0 = never */
static unsigned video_nowait_locks;
/* What the runtime says to a DonotWait lock while the GPU uses the allocation;
 * S_OK while it is idle. A lock without DonotWait waits and succeeds. */
static HRESULT video_busy_status;
static HRESULT APIENTRY lock_video(HANDLE device, D3DDDICB_LOCK *args)
{
    video_nowait_locks += args->Flags.DonotWait;
    /* A refused lock is not one of the locks counted below. */
    if (FAILED(video_busy_status) && args->Flags.DonotWait)
        return video_busy_status;
    ++video_locks;
    video_write_locks += !args->Flags.ReadOnly;
    if (device != &runtime_device || args->hAllocation != 2 || !args->Flags.LockEntire ||
        args->Flags.Discard) /* the driver keeps the contents */
        return E_UNEXPECTED;
    if (fail_lock_call == video_locks) {
        fail_lock_call = 0;
        return E_FAIL;
    }
    args->pData = (void *)target_backing;
    return S_OK;
}

static HRESULT APIENTRY unlock_video(HANDLE device, const D3DDDICB_UNLOCK *args)
{
    ++video_unlocks;
    return device == &runtime_device && args->NumAllocations == 1 && args->phAllocations &&
        args->phAllocations[0] == 2 ? S_OK : E_UNEXPECTED;
}

enum { chain = 7 }; /* 65x9 down to 1x1 */
static const UINT chain_offset[chain] = {0, 4608, 5632, 6144, 6400, 6656, 6912};

static UINT chain_width(UINT level) { return 65u >> level ? 65u >> level : 1u; }
static UINT chain_height(UINT level) { return 9u >> level ? 9u >> level : 1u; }
static UINT chain_pitch(UINT level) { return level ? 256u : 512u; }

static UINT video_texel(UINT level, UINT x, UINT y)
{
    return *(const UINT *)((const BYTE *)target_backing + chain_offset[level] +
                           y * chain_pitch(level) + x * 4);
}

#if OSVGPU_INTERNAL_D3D9_HAL
static UINT stored_texel(UINT offset, UINT pitch, UINT x, UINT y);

/* Whether the target's bytes from `at` up to `end` still hold the 0x5a fill. */
static BOOL still_filled(UINT at, UINT end)
{
    for (; at < end; ++at)
        if (((const BYTE *)target_backing)[at] != 0x5a)
            return FALSE;
    return TRUE;
}
#endif

#if OSVGPU_INTERNAL_D3D9_HAL
/* The levels copy_larger_chain asks for (card #231), with system-memory
 * resources on both sides. from is the whole 65x9 chain over texels. */
static int check_larger_chain_levels(HANDLE device, const D3DDDI_DEVICEFUNCS *funcs,
                                     HANDLE from, UINT (*texels)[9][65])
{
    static UINT low[3][8][32];
    D3DDDI_SURFACEINFO levels[3];
    for (UINT i = 0; i < 3; ++i)
        levels[i] = (D3DDDI_SURFACEINFO){.Width = chain_width(i + 1),
            .Height = chain_height(i + 1), .pSysMem = low[i],
            .SysMemPitch = sizeof(low[i][0])};
    /* A source of three levels: 65x9, 32x4 and 16x2. */
    D3DDDI_SURFACEINFO top[3];
    for (UINT i = 0; i < 3; ++i)
        top[i] = (D3DDDI_SURFACEINFO){.Width = chain_width(i), .Height = chain_height(i),
            .pSysMem = texels[i], .SysMemPitch = sizeof(texels[i][0])};
    D3DDDIARG_CREATERESOURCE cut = {.hResource = &top, .Pool = D3DDDIPOOL_SYSTEMMEM,
        .Format = D3DDDIFMT_A8R8G8B8, .pSurfList = top, .SurfCount = 3,
        .MipLevels = 3, .Flags = {.Texture = 1}};
    CHECK(create_resource(funcs, device, &cut) == S_OK);

    /* From 32x4 down it has two levels. A destination of three asks for one more
     * than there is: refused before anything is copied. */
    D3DDDIARG_CREATERESOURCE three = {.hResource = &levels, .Pool = D3DDDIPOOL_SYSTEMMEM,
        .Format = D3DDDIFMT_A8R8G8B8, .pSurfList = levels, .SurfCount = 3,
        .MipLevels = 3, .Flags = {.Texture = 1}};
    CHECK(create_resource(funcs, device, &three) == S_OK);
    memset(low, 0x5a, sizeof(low));
    D3DDDIARG_TEXBLT1 tex = {.hDstResource = three.hResource,
        .hSrcResource = cut.hResource, .SrcRect = {0, 0, 65, 9}};
    CHECK(funcs->pfnTexBlt1(device, &tex) == D3DERR_NOTAVAILABLE);
    CHECK(low[0][0][0] == 0x5a5a5a5au);
    /* The whole chain has them. */
    tex.hSrcResource = from;
    CHECK(funcs->pfnTexBlt1(device, &tex) == S_OK);
    for (UINT i = 0; i < 3; ++i)
        CHECK(low[i][0][0] == texels[i + 1][0][0] &&
              low[i][chain_height(i + 1) - 1][chain_width(i + 1) - 1] ==
                  texels[i + 1][chain_height(i + 1) - 1][chain_width(i + 1) - 1]);
    /* A locked smaller level ends the copy there, with the level above already
     * written. This is what the driver does now, not a requirement. */
    D3DDDIARG_LOCK lock = {.hResource = three.hResource, .SubResourceIndex = 1};
    const D3DDDIARG_UNLOCK unlock = {.hResource = three.hResource,
        .SubResourceIndex = 1};
    CHECK(funcs->pfnLock(device, &lock) == S_OK);
    memset(low, 0x5a, sizeof(low));
    CHECK(funcs->pfnTexBlt1(device, &tex) == E_INVALIDARG);
    CHECK(low[0][0][0] == texels[1][0][0] && low[1][0][0] == 0x5a5a5a5au &&
          low[2][0][0] == 0x5a5a5a5au);
    CHECK(funcs->pfnUnlock(device, &unlock) == S_OK);
    CHECK(funcs->pfnDestroyResource(device, three.hResource) == S_OK);

    /* Two levels are exactly what the three-level source has. */
    D3DDDIARG_CREATERESOURCE two = {.hResource = &levels, .Pool = D3DDDIPOOL_SYSTEMMEM,
        .Format = D3DDDIFMT_A8R8G8B8, .pSurfList = levels, .SurfCount = 2,
        .MipLevels = 2, .Flags = {.Texture = 1}};
    CHECK(create_resource(funcs, device, &two) == S_OK);
    memset(low, 0x5a, sizeof(low));
    tex = (D3DDDIARG_TEXBLT1){.hDstResource = two.hResource,
        .hSrcResource = cut.hResource, .SrcRect = {0, 0, 65, 9}};
    CHECK(funcs->pfnTexBlt1(device, &tex) == S_OK);
    CHECK(low[0][3][31] == texels[1][3][31] && low[1][1][15] == texels[2][1][15] &&
          low[2][0][0] == 0x5a5a5a5au);
    CHECK(funcs->pfnDestroyResource(device, two.hResource) == S_OK);

    /* A level with the destination's width and another height is not its size.
     * (The 30x4 surface above is the other way round.) */
    D3DDDI_SURFACEINFO tall = {.Width = 32, .Height = 8, .pSysMem = low[0],
        .SysMemPitch = sizeof(low[0][0])};
    D3DDDIARG_CREATERESOURCE high = {.hResource = &tall, .Pool = D3DDDIPOOL_SYSTEMMEM,
        .Format = D3DDDIFMT_A8R8G8B8, .pSurfList = &tall, .SurfCount = 1};
    CHECK(create_resource(funcs, device, &high) == S_OK);
    memset(low, 0x5a, sizeof(low));
    tex = (D3DDDIARG_TEXBLT1){.hDstResource = high.hResource, .hSrcResource = from,
        .SrcRect = {0, 0, 65, 9}};
    CHECK(funcs->pfnTexBlt1(device, &tex) == D3DERR_NOTAVAILABLE);
    CHECK(low[0][0][0] == 0x5a5a5a5au);
    CHECK(funcs->pfnDestroyResource(device, high.hResource) == S_OK);

    /* Another format fails as the same-size copy does, with copy_box's answer. */
    D3DDDIARG_CREATERESOURCE opaque = {.hResource = &levels, .Pool = D3DDDIPOOL_SYSTEMMEM,
        .Format = D3DDDIFMT_X8R8G8B8, .pSurfList = levels, .SurfCount = 2,
        .MipLevels = 2, .Flags = {.Texture = 1}};
    CHECK(create_resource(funcs, device, &opaque) == S_OK);
    memset(low, 0x5a, sizeof(low));
    tex = (D3DDDIARG_TEXBLT1){.hDstResource = opaque.hResource, .hSrcResource = from,
        .SrcRect = {0, 0, 65, 9}};
    CHECK(funcs->pfnTexBlt1(device, &tex) == E_INVALIDARG);
    CHECK(low[0][0][0] == 0x5a5a5a5au && low[1][0][0] == 0x5a5a5a5au);
    CHECK(funcs->pfnDestroyResource(device, opaque.hResource) == S_OK);

    /* An opened surface, whose record has no level count (card #266), is taken
     * as one level: the copy goes on to copy_box, which refuses an opened
     * destination. Taken as no level, the call would report success having
     * copied nothing. 32x4 is the source's level 1. */
    const osvgpu_umd_standard_desc shared = {
        .magic = OSVGPU_WDDM_STANDARD_MAGIC, .version = OSVGPU_WDDM_PRIMARY_VERSION,
        .size = sizeof(shared), .width = 32, .height = 4, .pitch = 256,
        .format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM, .allocation_bytes = 4096,
    };
#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM2_0
    D3DDDI_OPENALLOCATIONINFO2 info = {
#else
    D3DDDI_OPENALLOCATIONINFO info = {
#endif
        .hAllocation = 9, .pPrivateDriverData = (void *)&shared,
        .PrivateDriverDataSize = sizeof(shared),
    };
    int runtime_surface;
    D3DDDIARG_OPENRESOURCE open = {.NumAllocations = 1, .hResource = &runtime_surface};
#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM2_0
    open.pOpenAllocationInfo2 = &info;
#else
    open.pOpenAllocationInfo = &info;
#endif
    CHECK(funcs->pfnOpenResource(device, &open) == S_OK);
    tex = (D3DDDIARG_TEXBLT1){.hDstResource = open.hResource, .hSrcResource = from,
        .SrcRect = {0, 0, 65, 9}};
    CHECK(funcs->pfnTexBlt1(device, &tex) == D3DERR_NOTAVAILABLE);
    CHECK(funcs->pfnDestroyResource(device, open.hResource) == S_OK);
    CHECK(funcs->pfnDestroyResource(device, cut.hResource) == S_OK);
    puts("D3D9 larger-chain UpdateTexture: level count, sizes, locked and other-format "
         "levels and an opened destination passed");
    return 0;
}
#endif

/* A mipmapped texture: one video allocation holds the levels one after another.
 * Runs on the device and with the lock mocks of check_video_surface. */
static int check_mip_chain(HANDLE device, const D3DDDI_DEVICEFUNCS *funcs)
{
    static UINT texels[chain][9][65], back[9][65];
    D3DDDI_SURFACEINFO system[chain], local[chain];
    for (UINT i = 0; i < chain; ++i) {
        local[i] = (D3DDDI_SURFACEINFO){.Width = chain_width(i), .Height = chain_height(i)};
        system[i] = local[i];
        system[i].pSysMem = texels[i];
        system[i].SysMemPitch = sizeof(texels[i][0]);
        for (UINT y = 0; y < 9; ++y)
            for (UINT x = 0; x < 65; ++x)
                texels[i][y][x] = ((i + 1u) << 24) | (y << 8) | x;
    }
    D3DDDIARG_CREATERESOURCE video = {.hResource = &runtime_target,
        .Pool = D3DDDIPOOL_VIDEOMEMORY, .Format = D3DDDIFMT_A8R8G8B8, .pSurfList = local,
        .SurfCount = chain, .MipLevels = chain, .Flags = {.Texture = 1, .NotLockable = 1}};
    video.MipLevels = 2;
    CHECK(create_resource(funcs, device, &video) == D3DERR_NOTAVAILABLE);
    video.MipLevels = chain;
    local[2].Width = 17;
    CHECK(create_resource(funcs, device, &video) == D3DERR_NOTAVAILABLE);
    local[2].Width = chain_width(2);
    video.Flags.RenderTarget = 1;
    CHECK(create_resource(funcs, device, &video) == D3DERR_NOTAVAILABLE);
    video.Flags.RenderTarget = 0;
    /* Every level of a dynamic chain can be locked, at its own offset. */
    video.Flags = (D3DDDI_RESOURCEFLAGS){.Texture = 1, .Dynamic = 1};
    CHECK(create_resource(funcs, device, &video) == S_OK);
    D3DDDIARG_LOCK level_lock = {.hResource = video.hResource, .SubResourceIndex = 2};
    const D3DDDIARG_UNLOCK level_unlock = {.hResource = video.hResource,
        .SubResourceIndex = 2};
    CHECK(funcs->pfnLock(device, &level_lock) == S_OK && level_lock.pSurfData ==
          (BYTE *)target_backing + chain_offset[2] && level_lock.Pitch == chain_pitch(2));
    CHECK(funcs->pfnUnlock(device, &level_unlock) == S_OK);
    /* DoNotWait (card #332): the runtime is asked not to wait, and what it says
     * reaches the caller, for a busy allocation the "still drawing" result
     * (D3DERR_ and D3DDDIERR_WASSTILLDRAWING are one number); the level stays
     * unlocked. So does another failure. */
    unsigned no_wait = video_nowait_locks;
    level_lock.Flags.DoNotWait = 1;
    CHECK(funcs->pfnLock(device, &level_lock) == S_OK &&
          video_nowait_locks == no_wait + 1 && level_lock.pSurfData ==
          (BYTE *)target_backing + chain_offset[2]);
    CHECK(funcs->pfnUnlock(device, &level_unlock) == S_OK);
    C_ASSERT(D3DERR_WASSTILLDRAWING == D3DDDIERR_WASSTILLDRAWING);
    const HRESULT busy[] = {D3DERR_WASSTILLDRAWING, E_ACCESSDENIED};
    for (UINT i = 0; i < 2; ++i) {
        video_busy_status = busy[i];
        CHECK(funcs->pfnLock(device, &level_lock) == busy[i]);
        CHECK(funcs->pfnUnlock(device, &level_unlock) == E_INVALIDARG);
    }
    /* A read-only lock asks the same way (card #348): idle it is handed out,
     * busy the caller hears of it and the level stays unlocked. */
    level_lock.Flags = (D3DDDI_LOCKFLAGS){.ReadOnly = 1, .DoNotWait = 1};
    video_busy_status = S_OK;
    no_wait = video_nowait_locks;
    CHECK(funcs->pfnLock(device, &level_lock) == S_OK && video_nowait_locks == no_wait + 1);
    CHECK(funcs->pfnUnlock(device, &level_unlock) == S_OK);
    video_busy_status = D3DERR_WASSTILLDRAWING;
    CHECK(funcs->pfnLock(device, &level_lock) == D3DERR_WASSTILLDRAWING);
    CHECK(funcs->pfnUnlock(device, &level_unlock) == E_INVALIDARG);
    /* Still busy: without DoNotWait the lock waits, and so does one that also
     * says Discard, which the runtime would not refuse. */
    video_busy_status = D3DERR_WASSTILLDRAWING;
    no_wait = video_nowait_locks;
    level_lock.Flags = (D3DDDI_LOCKFLAGS){0};
    CHECK(funcs->pfnLock(device, &level_lock) == S_OK && video_nowait_locks == no_wait);
    CHECK(funcs->pfnUnlock(device, &level_unlock) == S_OK);
    level_lock.Flags = (D3DDDI_LOCKFLAGS){.DoNotWait = 1, .Discard = 1};
    CHECK(funcs->pfnLock(device, &level_lock) == S_OK && video_nowait_locks == no_wait);
    CHECK(funcs->pfnUnlock(device, &level_unlock) == S_OK);
    video_busy_status = S_OK;
    CHECK(funcs->pfnDestroyResource(device, video.hResource) == S_OK);
    video.hResource = &runtime_target;
    video.Flags = (D3DDDI_RESOURCEFLAGS){.Texture = 1, .NotLockable = 1};
    CHECK(create_resource(funcs, device, &video) == S_OK);

    D3DDDIARG_CREATERESOURCE cpu = {.hResource = &system, .Pool = D3DDDIPOOL_SYSTEMMEM,
        .Format = D3DDDIFMT_A8R8G8B8, .pSurfList = system, .SurfCount = chain,
        .MipLevels = chain, .Flags = {.Texture = 1}};
    CHECK(create_resource(funcs, device, &cpu) == S_OK);
    const HANDLE from = cpu.hResource;

    /* Every level has its own memory; the chain ends after the last one. */
    D3DDDIARG_LOCK lock = {.hResource = from, .SubResourceIndex = 3};
    D3DDDIARG_UNLOCK unlock = {.hResource = from, .SubResourceIndex = 3};
    CHECK(funcs->pfnLock(device, &lock) == S_OK && lock.pSurfData == texels[3] &&
        lock.Pitch == sizeof(texels[3][0]));
    CHECK(funcs->pfnUnlock(device, &unlock) == S_OK);
    lock.SubResourceIndex = chain;
    CHECK(funcs->pfnLock(device, &lock) == E_INVALIDARG);
    lock = (D3DDDIARG_LOCK){.hResource = video.hResource, .SubResourceIndex = 1};
    CHECK(funcs->pfnLock(device, &lock) == D3DERR_NOTAVAILABLE);

    /* UpdateTexture: one TexBlt copies every level. */
    D3DDDIARG_TEXBLT1 tex = {.hDstResource = video.hResource, .hSrcResource = from,
        .SrcRect = {0, 0, 65, 9}};
    unsigned locks = video_locks, writes = video_write_locks;
    no_wait = video_nowait_locks;
    CHECK(funcs->pfnTexBlt1(device, &tex) == S_OK && video_locks == locks + chain &&
        video_write_locks == writes + chain && video_unlocks == video_locks);
    /* The driver's own locks, as for this copy, always wait (card #332). */
    CHECK(video_nowait_locks == no_wait);
    for (UINT i = 0; i < chain; ++i)
        for (UINT y = 0; y < chain_height(i); ++y)
            for (UINT x = 0; x < chain_width(i); ++x)
                CHECK(video_texel(i, x, y) == texels[i][y][x]);

    /* A partial TexBlt covers the same area of each level, rounded outwards. */
    for (UINT i = 0; i < chain; ++i)
        for (UINT y = 0; y < 9; ++y)
            for (UINT x = 0; x < 65; ++x)
                texels[i][y][x] |= 0x80000000u;
    tex.SrcRect = (RECT){3, 1, 11, 5};
    tex.DstPoint = (POINT){3, 1};
    CHECK(funcs->pfnTexBlt1(device, &tex) == S_OK);
    for (UINT i = 0; i < chain; ++i)
        for (UINT y = 0; y < chain_height(i); ++y)
            for (UINT x = 0; x < chain_width(i); ++x) {
                const BOOL inside = x >= 3u >> i && x < (11u + (1u << i) - 1u) >> i &&
                    y >= 1u >> i && y < (5u + (1u << i) - 1u) >> i;
                CHECK(video_texel(i, x, y) == (inside ? texels[i][y][x] :
                      texels[i][y][x] & ~0x80000000u));
            }

    /* Two levels of one allocation share one lock. */
    D3DDDIARG_BLT blt = {.hSrcResource = video.hResource, .hDstResource = video.hResource,
        .SrcSubResourceIndex = 1, .SrcRect = {0, 0, 4, 2}, .DstRect = {20, 6, 24, 8}};
    locks = video_locks;
    /* That lock is the copy's source lock, and it waits too (card #348): the
     * runtime, busy, would refuse one that did not. */
    video_busy_status = D3DERR_WASSTILLDRAWING;
    no_wait = video_nowait_locks;
    CHECK(funcs->pfnBlt(device, &blt) == S_OK && video_locks == locks + 1 &&
          video_nowait_locks == no_wait);
    video_busy_status = S_OK;
    for (UINT y = 0; y < 2; ++y)
        for (UINT x = 0; x < 4; ++x)
            CHECK(video_texel(0, 20 + x, 6 + y) == video_texel(1, x, y));

    /* One level back to a plain system-memory surface. */
    D3DDDI_SURFACEINFO to = {.Width = 16, .Height = 2, .pSysMem = back,
        .SysMemPitch = sizeof(back[0])};
    D3DDDIARG_CREATERESOURCE readback = {.hResource = &to, .Pool = D3DDDIPOOL_SYSTEMMEM,
        .Format = D3DDDIFMT_A8R8G8B8, .pSurfList = &to, .SurfCount = 1};
    CHECK(create_resource(funcs, device, &readback) == S_OK);
    blt = (D3DDDIARG_BLT){.hSrcResource = video.hResource, .hDstResource = readback.hResource,
        .SrcSubResourceIndex = 2, .SrcRect = {0, 0, 16, 2}, .DstRect = {0, 0, 16, 2}};
    /* Here the one lock is of the source alone: the destination is in system
     * memory. It waits (card #348). */
    video_busy_status = D3DERR_WASSTILLDRAWING;
    no_wait = video_nowait_locks;
    locks = video_locks;
    CHECK(funcs->pfnBlt(device, &blt) == S_OK && video_locks == locks + 1 &&
          video_nowait_locks == no_wait);
    video_busy_status = S_OK;
    for (UINT y = 0; y < 2; ++y)
        for (UINT x = 0; x < 16; ++x)
            CHECK(back[y][x] == video_texel(2, x, y));
    blt.SrcSubResourceIndex = chain;
    CHECK(funcs->pfnBlt(device, &blt) == E_INVALIDARG);

    /* A destination with more levels than the source is not handled. */
    tex = (D3DDDIARG_TEXBLT1){.hDstResource = video.hResource,
        .hSrcResource = readback.hResource, .SrcRect = {0, 0, 16, 2}};
    CHECK(funcs->pfnTexBlt1(device, &tex) == D3DERR_NOTAVAILABLE);

    const unsigned released = deallocations;
    CHECK(funcs->pfnDestroyResource(device, readback.hResource) == S_OK);
    CHECK(funcs->pfnDestroyResource(device, video.hResource) == S_OK &&
        deallocations == released + 1);

#if OSVGPU_INTERNAL_D3D9_HAL
    /* A source chain that starts larger (card #204): a destination of its second
     * level's size takes that level and those below, from the source's whole
     * level 0 and the origin, as d3d9.dll passes it. */
    D3DDDI_SURFACEINFO smaller[chain - 1];
    for (UINT i = 0; i < chain - 1; ++i)
        smaller[i] = (D3DDDI_SURFACEINFO){.Width = chain_width(i + 1),
            .Height = chain_height(i + 1)};
    D3DDDIARG_CREATERESOURCE half = {.hResource = &runtime_target,
        .Pool = D3DDDIPOOL_VIDEOMEMORY, .Format = D3DDDIFMT_A8R8G8B8, .pSurfList = smaller,
        .SurfCount = chain - 1, .MipLevels = chain - 1,
        .Flags = {.Texture = 1, .NotLockable = 1}};
    half_target = TRUE;
    CHECK(create_resource(funcs, device, &half) == S_OK);
    half_target = FALSE;
    memset((void *)target_backing, 0x5a, 4096);
    tex = (D3DDDIARG_TEXBLT1){.hDstResource = half.hResource, .hSrcResource = from,
        .SrcRect = {0, 0, 65, 9}};
    CHECK(funcs->pfnTexBlt1(device, &tex) == S_OK);
    UINT at = 0; /* every level of the 32x4 chain has rows of 256 bytes */
    for (UINT i = 0; i < chain - 1; ++i) {
        for (UINT y = 0; y < chain_height(i + 1); ++y)
            for (UINT x = 0; x < chain_width(i + 1); ++x)
                CHECK(stored_texel(at, 256, x, y) == texels[i + 1][y][x]);
        at += 256u * chain_height(i + 1);
    }
    /* A part of the source, or a destination point, stays refused. */
    memset((void *)target_backing, 0x5a, 4096);
    tex.SrcRect = (RECT){0, 0, 32, 4};
    CHECK(funcs->pfnTexBlt1(device, &tex) == D3DERR_NOTAVAILABLE);
    tex.SrcRect = (RECT){2, 0, 65, 9};
    CHECK(funcs->pfnTexBlt1(device, &tex) == D3DERR_NOTAVAILABLE);
    tex.SrcRect = (RECT){0, 0, 65, 9};
    tex.DstPoint = (POINT){1, 0};
    CHECK(funcs->pfnTexBlt1(device, &tex) == D3DERR_NOTAVAILABLE);
    /* Each of the other values alone (card #231). */
    tex.DstPoint = (POINT){0, 1};
    CHECK(funcs->pfnTexBlt1(device, &tex) == D3DERR_NOTAVAILABLE);
    tex.DstPoint = (POINT){0, 0};
    /* The last two go past the source, to the right and below (card #266). */
    static const RECT one_off[] = {{0, 1, 65, 9}, {0, 0, 64, 9}, {0, 0, 65, 8},
                                   {0, 0, 66, 9}, {0, 0, 65, 10}};
    for (UINT i = 0; i < 5; ++i) {
        tex.SrcRect = one_off[i];
        CHECK(funcs->pfnTexBlt1(device, &tex) == D3DERR_NOTAVAILABLE);
    }
    CHECK(stored_texel(0, 256, 0, 0) == 0x5a5a5a5au);

    /* A LockCb failure at a smaller level (from the #231 review's untested
     * list): the copy returns the lock's status, with the level above written
     * and the failed level and those below untouched. These cases record what
     * the driver does now; they are not requirements. */
    memset((void *)target_backing, 0x5a, 4096);
    const unsigned locks_before = video_locks, unlocks_before = video_unlocks;
    fail_lock_call = video_locks + 2;
    tex = (D3DDDIARG_TEXBLT1){.hDstResource = half.hResource,
        .hSrcResource = from, .SrcRect = {0, 0, 65, 9}};
    CHECK(funcs->pfnTexBlt1(device, &tex) == E_FAIL);
    /* Two lock calls, and one unlock for the one that mapped. */
    CHECK(video_locks == locks_before + 2 && video_unlocks == unlocks_before + 1);
    for (UINT y = 0; y < 4; ++y)
        for (UINT x = 0; x < 32; ++x)
            CHECK(stored_texel(0, 256, x, y) == texels[1][y][x]);
    CHECK(still_filled(1024, 4096)); /* level 1 starts at byte 1024 */
    /* The mock counts the failed call too. Later checks compare the lock and
     * unlock counts, so take it out. */
    --video_locks;

    /* A locked source level (the same list): destination level 0 takes source
     * level 1, then the locked source level 2 is refused. */
    memset((void *)target_backing, 0x5a, 4096);
    D3DDDIARG_LOCK src_lock = {.hResource = from, .SubResourceIndex = 2};
    D3DDDIARG_UNLOCK src_unlock = {.hResource = from, .SubResourceIndex = 2};
    CHECK(funcs->pfnLock(device, &src_lock) == S_OK);
    CHECK(funcs->pfnTexBlt1(device, &tex) == E_INVALIDARG);
    for (UINT y = 0; y < 4; ++y)
        for (UINT x = 0; x < 32; ++x)
            CHECK(stored_texel(0, 256, x, y) == texels[1][y][x]);
    CHECK(still_filled(1024, 4096));
    CHECK(funcs->pfnUnlock(device, &src_unlock) == S_OK);
    CHECK(funcs->pfnDestroyResource(device, half.hResource) == S_OK);

    /* Locked levels in same-size copies (the same list), in the destination and
     * in the source. These copies go level by level too: a locked level 0 is
     * refused with nothing written, a locked level 2 after levels 0 and 1 were
     * written. */
    D3DDDI_SURFACEINFO full[chain];
    for (UINT i = 0; i < chain; ++i)
        full[i] = (D3DDDI_SURFACEINFO){.Width = chain_width(i),
            .Height = chain_height(i)};
    D3DDDIARG_CREATERESOURCE same = {.hResource = &runtime_target,
        .Pool = D3DDDIPOOL_VIDEOMEMORY, .Format = D3DDDIFMT_A8R8G8B8,
        .pSurfList = full, .SurfCount = chain, .MipLevels = chain,
        .Flags = {.Texture = 1, .Dynamic = 1}};
    CHECK(create_resource(funcs, device, &same) == S_OK);
    tex = (D3DDDIARG_TEXBLT1){.hDstResource = same.hResource,
        .hSrcResource = from, .SrcRect = {0, 0, 65, 9}};
    const HANDLE locked_in[2] = {same.hResource, from};
    for (UINT side = 0; side < 2; ++side)
        for (UINT level = 0; level <= 2; level += 2) {
            const D3DDDIARG_UNLOCK level_done = {.hResource = locked_in[side],
                .SubResourceIndex = level};
            D3DDDIARG_LOCK level_held = {.hResource = locked_in[side],
                .SubResourceIndex = level};
            memset((void *)target_backing, 0x5a, 8192);
            CHECK(funcs->pfnLock(device, &level_held) == S_OK);
            CHECK(funcs->pfnTexBlt1(device, &tex) == E_INVALIDARG);
            for (UINT i = 0; i < level; ++i)
                for (UINT y = 0; y < chain_height(i); ++y)
                    for (UINT x = 0; x < chain_width(i); ++x)
                        CHECK(video_texel(i, x, y) == texels[i][y][x]);
            CHECK(still_filled(chain_offset[level], 8192));
            CHECK(funcs->pfnUnlock(device, &level_done) == S_OK);
        }
    CHECK(video_unlocks == video_locks);
    CHECK(funcs->pfnDestroyResource(device, same.hResource) == S_OK);

    /* A destination whose size is none of the source's levels is refused. */
    static UINT other[4][30];
    D3DDDI_SURFACEINFO odd_size = {.Width = 30, .Height = 4, .pSysMem = other,
        .SysMemPitch = sizeof(other[0])};
    D3DDDIARG_CREATERESOURCE odd = {.hResource = &odd_size, .Pool = D3DDDIPOOL_SYSTEMMEM,
        .Format = D3DDDIFMT_A8R8G8B8, .pSurfList = &odd_size, .SurfCount = 1};
    CHECK(create_resource(funcs, device, &odd) == S_OK);
    tex = (D3DDDIARG_TEXBLT1){.hDstResource = odd.hResource, .hSrcResource = from,
        .SrcRect = {0, 0, 65, 9}};
    CHECK(funcs->pfnTexBlt1(device, &tex) == D3DERR_NOTAVAILABLE);
    CHECK(funcs->pfnDestroyResource(device, odd.hResource) == S_OK);
    CHECK(check_larger_chain_levels(device, funcs, from, texels) == 0);
#endif
    CHECK(funcs->pfnDestroyResource(device, from) == S_OK);
    return 0;
}

static unsigned query_signals;
static HRESULT query_signal_status;
static HANDLE query_event; /* The driver's, to be set when the "GPU" gets there. */

static HRESULT APIENTRY signal_query(HANDLE device,
                                     const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECT2 *args)
{
    ++query_signals;
    if (device != &runtime_device || !args || !args->hContext || args->ObjectCount ||
        !args->Flags.EnqueueCpuEvent || !args->CpuEventHandle)
        return E_UNEXPECTED;
    if (SUCCEEDED(query_signal_status))
        query_event = args->CpuEventHandle;
    return query_signal_status;
}

/* Event queries: not ready until the context signals, once per End. */
static int check_queries(HANDLE device, const D3DDDI_DEVICEFUNCS *funcs)
{
    D3DDDIARG_CREATEQUERY create = {.QueryType = D3DDDIQUERYTYPE_VCACHE};
    CHECK(funcs->pfnCreateQuery(device, &create) == D3DERR_NOTAVAILABLE);
    create.QueryType = D3DDDIQUERYTYPE_EVENT;
    CHECK(funcs->pfnCreateQuery(device, &create) == S_OK && create.hQuery);
    const HANDLE query = create.hQuery;

    BOOL data = 0x5a;
    const D3DDDIARG_GETQUERYDATA get = {.hQuery = query, .pData = &data};
    CHECK(funcs->pfnGetQueryData(device, &get) == E_FAIL && data == 0x5a);

    D3DDDIARG_ISSUEQUERY issue = {.hQuery = query, .Flags = {.Begin = 1}};
    const unsigned before = query_signals;
    CHECK(funcs->pfnIssueQuery(device, &issue) == E_INVALIDARG && query_signals == before);
    issue.Flags.Value = 0;
    issue.Flags.End = 1;
    CHECK(funcs->pfnIssueQuery(device, &issue) == S_OK && query_signals == before + 1);
    CHECK(funcs->pfnGetQueryData(device, &get) == S_FALSE && data == 0x5a);
    CHECK(SetEvent(query_event));
    CHECK(funcs->pfnGetQueryData(device, &get) == S_OK && data == TRUE);
    const D3DDDIARG_GETQUERYDATA no_data = {.hQuery = query};
    CHECK(funcs->pfnGetQueryData(device, &no_data) == S_OK);

    /* The signal of the earlier End does not satisfy the next one. */
    data = 0x5a;
    CHECK(funcs->pfnIssueQuery(device, &issue) == S_OK && query_signals == before + 2);
    CHECK(funcs->pfnGetQueryData(device, &get) == S_FALSE && data == 0x5a);

    query_signal_status = E_FAIL;
    CHECK(funcs->pfnIssueQuery(device, &issue) == E_FAIL);
    CHECK(funcs->pfnGetQueryData(device, &get) == E_FAIL && data == 0x5a);
    query_signal_status = S_OK;

    CHECK(funcs->pfnDestroyQuery(device, query) == S_OK);
    CHECK(funcs->pfnDestroyQuery(device, query) == E_INVALIDARG);
    CHECK(funcs->pfnIssueQuery(device, &issue) == E_INVALIDARG);
    CHECK(funcs->pfnGetQueryData(device, &get) == E_INVALIDARG);
    /* One is left, with its event, for DestroyDevice. */
    CHECK(funcs->pfnCreateQuery(device, &create) == S_OK);
    issue.hQuery = create.hQuery;
    CHECK(funcs->pfnIssueQuery(device, &issue) == S_OK);
    return 0;
}

/* The B8G8R8A8 texel a narrow texel widens to, worked out apart from the driver. */
static UINT widened_reference(D3DDDIFORMAT format, const BYTE *narrow)
{
    if (format == D3DDDIFMT_L8)
        return 0xff000000u | narrow[0] * 0x010101u;
    if (format == D3DDDIFMT_A8)
        return (UINT)narrow[0] << 24;
    const UINT packed = narrow[0] | (UINT)narrow[1] << 8;
    if (format == D3DDDIFMT_R5G6B5)
        return 0xff000000u | ((((packed >> 11) * 527u + 23u) >> 6) << 16) |
            (((((packed >> 5) & 63u) * 259u + 33u) >> 6) << 8) |
            (((packed & 31u) * 527u + 23u) >> 6);
    if (format == D3DDDIFMT_A4R4G4B4) {
        UINT expected = 0;
        for (UINT n = 0; n < 4; ++n) {
            const UINT nibble = (packed >> (4u * n)) & 15u;
            expected |= (nibble << 4 | nibble) << (8u * n);
        }
        return expected;
    }
    if (format == D3DDDIFMT_A8L8) {
        const UINT l = narrow[0];
        return (UINT)narrow[1] << 24 | l << 16 | l << 8 | l;
    }
    const BOOL clear = format == D3DDDIFMT_A1R5G5B5 && !(narrow[1] & 0x80u);
    return (clear ? 0 : 0xff000000u) |
        (((((packed >> 10) & 31u) * 527u + 23u) >> 6) << 16) |
        (((((packed >> 5) & 31u) * 527u + 23u) >> 6) << 8) |
        (((packed & 31u) * 527u + 23u) >> 6);
}

static UINT stored_texel(UINT offset, UINT pitch, UINT x, UINT y)
{
    UINT stored;
    memcpy(&stored, (const BYTE *)target_backing + offset + y * pitch + x * 4, 4);
    return stored;
}

/* A byte pattern that differs between neighbours, rows and writes. */
static BYTE narrow_byte(UINT x, UINT y, UINT salt)
{
    return (BYTE)(x * 11u + y * 37u + salt);
}

/* A lockable narrow texture: locks hand out the application's texels, and a
 * writing unlock widens the locked area into video memory. */
static int check_dynamic_widened(HANDLE device, const D3DDDI_DEVICEFUNCS *funcs,
                                 D3DDDIFORMAT format, UINT bytes, HANDLE system_texture,
                                 const BYTE *system_rows, UINT system_pitch)
{
    enum { sentinel = 0x5a };
    const UINT pitch = (65u * bytes + 3u) & ~3u;
    D3DDDI_SURFACEINFO local = {.Width = 65, .Height = 9};
    D3DDDIARG_CREATERESOURCE video = {.hResource = &runtime_target,
        .Pool = D3DDDIPOOL_VIDEOMEMORY, .Format = format, .pSurfList = &local, .SurfCount = 1,
        .Flags = {.Texture = 1, .Dynamic = 1}};
    CHECK(create_resource(funcs, device, &video) == S_OK);

    D3DDDIARG_LOCK lock = {.hResource = video.hResource, .Flags = {.Discard = 1}};
    const D3DDDIARG_UNLOCK unlock = {.hResource = video.hResource};
    unsigned locks = video_locks, writes = video_write_locks;
    CHECK(funcs->pfnLock(device, &lock) == S_OK && lock.Pitch == pitch && lock.pSurfData &&
          video_locks == locks);
    BYTE *const base = lock.pSurfData;
    CHECK(base < (BYTE *)target_backing || base >= (BYTE *)target_backing + 9 * 512);
    for (UINT y = 0; y < 9; ++y)
        for (UINT x = 0; x < 65u * bytes; ++x)
            base[y * pitch + x] = narrow_byte(x, y, 1);
    CHECK(funcs->pfnUnlock(device, &unlock) == S_OK && video_locks == locks + 1 &&
          video_write_locks == writes + 1 && video_unlocks == video_locks);
    for (UINT y = 0; y < 9; ++y)
        for (UINT x = 0; x < 65; ++x)
            CHECK(stored_texel(0, 512, x, y) ==
                  widened_reference(format, base + y * pitch + x * bytes));

    /* A rectangle: the pointer is its first texel and only it reaches video. */
    memset((void *)target_backing, sentinel, 9 * 512);
    lock = (D3DDDIARG_LOCK){.hResource = video.hResource, .Area = {3, 2, 8, 5},
        .Flags = {.AreaValid = 1}};
    CHECK(funcs->pfnLock(device, &lock) == S_OK && lock.Pitch == pitch &&
          lock.pSurfData == base + 2 * pitch + 3 * bytes);
    CHECK(funcs->pfnLock(device, &lock) == E_INVALIDARG);
    for (UINT y = 0; y < 3; ++y)
        for (UINT x = 0; x < 5u * bytes; ++x)
            ((BYTE *)lock.pSurfData)[y * pitch + x] = narrow_byte(x, y, 90);
    CHECK(funcs->pfnUnlock(device, &unlock) == S_OK);
    for (UINT y = 0; y < 9; ++y)
        for (UINT x = 0; x < 65; ++x)
            CHECK(stored_texel(0, 512, x, y) ==
                  (x >= 3 && x < 8 && y >= 2 && y < 5 ?
                   widened_reference(format, base + y * pitch + x * bytes) :
                   sentinel * 0x01010101u));
    lock.Area = (RECT){3, 2, 66, 5};
    CHECK(funcs->pfnLock(device, &lock) == E_INVALIDARG);

    /* A read-only lock writes nothing, and reads what was written before. */
    lock = (D3DDDIARG_LOCK){.hResource = video.hResource, .Flags = {.ReadOnly = 1}};
    locks = video_locks;
    CHECK(funcs->pfnLock(device, &lock) == S_OK && lock.pSurfData == base);
    for (UINT x = 0; x < 5u * bytes; ++x)
        CHECK(base[2 * pitch + 3 * bytes + x] == narrow_byte(x, 0, 90));
    CHECK(base[0] == narrow_byte(0, 0, 1));
    CHECK(funcs->pfnUnlock(device, &unlock) == S_OK && video_locks == locks);

    /* UpdateTexture fills video memory and what a later lock reads. */
    D3DDDIARG_TEXBLT1 upload = {.hDstResource = video.hResource,
        .hSrcResource = system_texture, .SrcRect = {0, 0, 65, 9}};
    CHECK(funcs->pfnTexBlt1(device, &upload) == S_OK);
    lock = (D3DDDIARG_LOCK){.hResource = video.hResource, .Flags = {.ReadOnly = 1}};
    CHECK(funcs->pfnLock(device, &lock) == S_OK);
    for (UINT y = 0; y < 9; ++y) {
        CHECK(!memcmp(base + y * pitch, system_rows + y * system_pitch, 65u * bytes));
        for (UINT x = 0; x < 65; ++x)
            CHECK(stored_texel(0, 512, x, y) ==
                  widened_reference(format, base + y * pitch + x * bytes));
    }
    /* No copy into a locked texture. */
    CHECK(funcs->pfnTexBlt1(device, &upload) == E_INVALIDARG);
    CHECK(funcs->pfnUnlock(device, &unlock) == S_OK);

    /* UpdateSurface of a part, to another place. */
    D3DDDIARG_BLT part = {.hSrcResource = system_texture, .hDstResource = video.hResource,
        .SrcRect = {0, 0, 4, 2}, .DstRect = {20, 6, 24, 8}};
    CHECK(funcs->pfnBlt(device, &part) == S_OK);
    lock = (D3DDDIARG_LOCK){.hResource = video.hResource, .Flags = {.ReadOnly = 1}};
    CHECK(funcs->pfnLock(device, &lock) == S_OK);
    for (UINT y = 0; y < 2; ++y)
        CHECK(!memcmp(base + (6 + y) * pitch + 20 * bytes, system_rows + y * system_pitch,
                      4u * bytes));
    CHECK(!memcmp(base + 5 * pitch, system_rows + 5 * system_pitch, 65u * bytes));
    CHECK(funcs->pfnUnlock(device, &unlock) == S_OK);
    CHECK(funcs->pfnDestroyResource(device, video.hResource) == S_OK);

    /* A level of a dynamic chain, at its own place; destroyed while locked. */
    D3DDDI_SURFACEINFO chain[2] = {{.Width = 65, .Height = 9}, {.Width = 32, .Height = 4}};
    video = (D3DDDIARG_CREATERESOURCE){.hResource = &runtime_target,
        .Pool = D3DDDIPOOL_VIDEOMEMORY, .Format = format, .pSurfList = chain, .SurfCount = 2,
        .MipLevels = 2, .Flags = {.Texture = 1, .Dynamic = 1}};
    CHECK(create_resource(funcs, device, &video) == S_OK);
    const UINT second_pitch = (32u * bytes + 3u) & ~3u;
    lock = (D3DDDIARG_LOCK){.hResource = video.hResource, .SubResourceIndex = 1};
    const D3DDDIARG_UNLOCK second_unlock = {.hResource = video.hResource,
        .SubResourceIndex = 1};
    memset((void *)target_backing, sentinel, 10 * 512 + 4 * 256);
    CHECK(funcs->pfnLock(device, &lock) == S_OK && lock.Pitch == second_pitch);
    BYTE *const second = lock.pSurfData;
    for (UINT y = 0; y < 4; ++y)
        for (UINT x = 0; x < 32u * bytes; ++x)
            second[y * second_pitch + x] = narrow_byte(x, y, 200);
    CHECK(funcs->pfnUnlock(device, &second_unlock) == S_OK);
    for (UINT y = 0; y < 4; ++y)
        for (UINT x = 0; x < 32; ++x)
            CHECK(stored_texel(9 * 512, 256, x, y) ==
                  widened_reference(format, second + y * second_pitch + x * bytes));
    CHECK(stored_texel(0, 512, 0, 0) == sentinel * 0x01010101u);
    lock.SubResourceIndex = 0;
    CHECK(funcs->pfnLock(device, &lock) == S_OK &&
          lock.Pitch == ((65u * bytes + 3u) & ~3u));
    CHECK(funcs->pfnUnlock(device, &unlock) == S_OK);

    /* A DoNotWait lock is answered from the shadow, with the runtime busy and
     * no runtime lock. The unlock's lock, which writes the texels to video
     * memory, is the driver's own and waits (card #348). */
    video_busy_status = D3DERR_WASSTILLDRAWING;
    const unsigned no_wait = video_nowait_locks;
    locks = video_locks;
    lock = (D3DDDIARG_LOCK){.hResource = video.hResource, .Flags = {.DoNotWait = 1}};
    CHECK(funcs->pfnLock(device, &lock) == S_OK && lock.pSurfData && video_locks == locks);
    for (UINT y = 0; y < 9; ++y)
        for (UINT x = 0; x < 65u * bytes; ++x)
            ((BYTE *)lock.pSurfData)[y * pitch + x] = narrow_byte(x, y, 41);
    CHECK(funcs->pfnUnlock(device, &unlock) == S_OK && video_locks == locks + 1 &&
          video_nowait_locks == no_wait);
    video_busy_status = S_OK;
    for (UINT y = 0; y < 9; ++y)
        for (UINT x = 0; x < 65; ++x)
            CHECK(stored_texel(0, 512, x, y) ==
                  widened_reference(format, (BYTE *)lock.pSurfData + y * pitch + x * bytes));
    CHECK(funcs->pfnDestroyResource(device, video.hResource) == S_OK);
    return 0;
}

/* Textures of 8 and 16 bit texels: narrow in system memory, B8G8R8A8 in video
 * memory, widened by the copy. Runs on the device of check_video_surface. */
static int check_widened_textures(HANDLE device, const D3DDDI_DEVICEFUNCS *funcs)
{
    static const struct { D3DDDIFORMAT format; UINT bytes; } cases[] = {
        {D3DDDIFMT_L8, 1}, {D3DDDIFMT_A8, 1}, {D3DDDIFMT_R5G6B5, 2},
        {D3DDDIFMT_A1R5G5B5, 2}, {D3DDDIFMT_X1R5G5B5, 2}, {D3DDDIFMT_A4R4G4B4, 2},
        {D3DDDIFMT_A8L8, 2},
    };
    static BYTE texels[9][65 * 2], copy[9][65 * 2];
    for (UINT i = 0; i < ARRAYSIZE(cases); ++i) {
        for (UINT y = 0; y < 9; ++y)
            for (UINT x = 0; x < sizeof(texels[0]); ++x)
                texels[y][x] = (BYTE)(x * 7u + y * 29u + i);
        D3DDDI_SURFACEINFO system = {.Width = 65, .Height = 9, .pSysMem = texels,
            .SysMemPitch = sizeof(texels[0])};
        D3DDDIARG_CREATERESOURCE cpu = {.hResource = &system, .Pool = D3DDDIPOOL_SYSTEMMEM,
            .Format = cases[i].format, .pSurfList = &system, .SurfCount = 1,
            .Flags = {.Texture = 1}};
        CHECK(create_resource(funcs, device, &cpu) == S_OK);
        D3DDDI_SURFACEINFO local = {.Width = 65, .Height = 9};
        D3DDDIARG_CREATERESOURCE video = {.hResource = &runtime_target,
            .Pool = D3DDDIPOOL_VIDEOMEMORY, .Format = cases[i].format, .pSurfList = &local,
            .SurfCount = 1};
        /* Not as an offscreen plain surface, a render target or a lockable texture. */
        CHECK(create_resource(funcs, device, &video) == D3DERR_NOTAVAILABLE);
        video.Flags = (D3DDDI_RESOURCEFLAGS){.RenderTarget = 1, .NotLockable = 1};
        CHECK(create_resource(funcs, device, &video) == D3DERR_NOTAVAILABLE);
        CHECK(!check_dynamic_widened(device, funcs, cases[i].format, cases[i].bytes,
                                     cpu.hResource, &texels[0][0], sizeof(texels[0])));
        video.hResource = &runtime_target;
        video.Flags = (D3DDDI_RESOURCEFLAGS){.Texture = 1, .NotLockable = 1};
        CHECK(create_resource(funcs, device, &video) == S_OK);

        D3DDDIARG_TEXBLT1 upload = {.hDstResource = video.hResource,
            .hSrcResource = cpu.hResource, .SrcRect = {0, 0, 65, 9}};
        CHECK(funcs->pfnTexBlt1(device, &upload) == S_OK);
        for (UINT y = 0; y < 9; ++y)
            for (UINT x = 0; x < 65; ++x) {
                UINT stored;
                memcpy(&stored, (const BYTE *)target_backing + y * 512 + x * 4, 4);
                CHECK(stored == widened_reference(cases[i].format, &texels[y][x * cases[i].bytes]));
            }

        /* No copy back into narrow texels, and no stretch across the two sizes. */
        D3DDDI_SURFACEINFO other = system;
        other.pSysMem = copy;
        D3DDDIARG_CREATERESOURCE second = cpu;
        second.hResource = &other;
        second.pSurfList = &other;
        CHECK(create_resource(funcs, device, &second) == S_OK);
        D3DDDIARG_BLT blt = {.hSrcResource = video.hResource, .hDstResource = second.hResource,
            .SrcRect = {0, 0, 65, 9}, .DstRect = {0, 0, 65, 9}};
        CHECK(funcs->pfnBlt(device, &blt) == D3DERR_NOTAVAILABLE);
        blt = (D3DDDIARG_BLT){.hSrcResource = cpu.hResource, .hDstResource = video.hResource,
            .SrcRect = {0, 0, 4, 2}, .DstRect = {0, 0, 8, 4}};
        CHECK(funcs->pfnBlt(device, &blt) == D3DERR_NOTAVAILABLE);
        /* Between two system surfaces the texels are copied as they are. */
        blt = (D3DDDIARG_BLT){.hSrcResource = cpu.hResource, .hDstResource = second.hResource,
            .SrcRect = {0, 0, 65, 9}, .DstRect = {0, 0, 65, 9}};
        CHECK(funcs->pfnBlt(device, &blt) == S_OK);
        for (UINT y = 0; y < 9; ++y)
            CHECK(!memcmp(copy[y], texels[y], 65u * cases[i].bytes));

        CHECK(funcs->pfnDestroyResource(device, second.hResource) == S_OK);
        CHECK(funcs->pfnDestroyResource(device, cpu.hResource) == S_OK);
        CHECK(funcs->pfnDestroyResource(device, video.hResource) == S_OK);
    }
    return 0;
}

/* A 5 or 6 bit channel as the nearest of 255ths, worked out without a division. */
static UINT five(UINT v) { return (v * 527u + 23u) >> 6; }
static UINT six(UINT v) { return (v * 259u + 33u) >> 6; }
static UINT opaque565(UINT packed)
{
    return 0xff000000u | five(packed >> 11) << 16 | six((packed >> 5) & 63u) << 8 |
        five(packed & 31u);
}

enum { dxt_columns = 17, dxt_rows = 3 }; /* blocks of a 65x9 surface */

/* A block of one colour: the first end point, which every index names, above the
 * second, so that DXT1 has four colours. The alpha is seventeen times a nibble,
 * which DXT3 and DXT5 both hold exactly. Returns the texel it unpacks to. */
static UINT solid_block(D3DDDIFORMAT format, BYTE *block, UINT id)
{
    const UINT size = format == D3DDDIFMT_DXT1 ? 8u : 16u;
    const UINT colour = (0x0841u + id * 0x0123u) & 0xffffu, nibble = (id * 7u + 3u) & 15u;
    BYTE *const ends = block + size - 8u;
    memset(block, 0, size);
    ends[0] = (BYTE)colour;
    ends[1] = (BYTE)(colour >> 8);
    if (format == D3DDDIFMT_DXT3)
        memset(block, (int)(nibble * 17u), 8);
    if (format == D3DDDIFMT_DXT5)
        block[0] = (BYTE)(nibble * 17u); /* Above the second alpha, 0. */
    const UINT full = opaque565(colour);
    return format == D3DDDIFMT_DXT1 ? full : (full & 0x00ffffffu) | (nibble * 17u) << 24;
}

/* Whether the video level at `offset` shows block `ids[row][column]` inside the
 * rectangle and the sentinel everywhere else of its width x height. */
static int video_shows(D3DDDIFORMAT format, UINT offset, UINT pitch, UINT width, UINT height,
                       RECT inside, UINT ids[3][17])
{
    BYTE block[16];
    for (UINT y = 0; y < height; ++y)
        for (UINT x = 0; x < width; ++x) {
            const BOOL in = (LONG)x >= inside.left && (LONG)x < inside.right &&
                (LONG)y >= inside.top && (LONG)y < inside.bottom;
            const UINT expected = in ? solid_block(format, block, ids[y / 4u][x / 4u]) :
                0x5a5a5a5au;
            if (stored_texel(offset, pitch, x, y) != expected) {
                fprintf(stderr, "video texel %u,%u is %08x, expected %08x\n", x, y,
                        stored_texel(offset, pitch, x, y), expected);
                return 0;
            }
        }
    return 1;
}

/* Whether the application's blocks are the ones named. */
static int blocks_are(D3DDDIFORMAT format, const BYTE *base, UINT pitch, UINT columns,
                      UINT rows, UINT ids[3][17])
{
    const UINT size = format == D3DDDIFMT_DXT1 ? 8u : 16u;
    BYTE block[16];
    for (UINT by = 0; by < rows; ++by)
        for (UINT bx = 0; bx < columns; ++bx) {
            solid_block(format, block, ids[by][bx]);
            if (memcmp(base + by * pitch + bx * size, block, size)) {
                fprintf(stderr, "block %u,%u is not block %u\n", bx, by, ids[by][bx]);
                return 0;
            }
        }
    return 1;
}

/* Dynamic and lockable DXT textures (card #164): a lock hands out the
 * application's blocks, a writing unlock unpacks the locked rectangle into video
 * memory, and copies keep both. */
static int check_dynamic_blocks(HANDLE device, const D3DDDI_DEVICEFUNCS *funcs,
                                D3DDDIFORMAT format)
{
    const UINT size = format == D3DDDIFMT_DXT1 ? 8u : 16u;
    const UINT pitch = dxt_columns * size;
    static BYTE source[dxt_rows * dxt_columns * 16];
    UINT ids[3][17], source_ids[3][17];
    D3DDDI_SURFACEINFO local = {.Width = 65, .Height = 9};
    D3DDDIARG_CREATERESOURCE video = {.hResource = &runtime_target,
        .Pool = D3DDDIPOOL_VIDEOMEMORY, .Format = format, .pSurfList = &local, .SurfCount = 1,
        .Flags = {.Texture = 1, .RenderTarget = 1}};
    CHECK(create_resource(funcs, device, &video) == D3DERR_NOTAVAILABLE);
    video.hResource = &runtime_target;
    video.Flags = (D3DDDI_RESOURCEFLAGS){.Texture = 1, .Dynamic = 1, .NotLockable = 1};
    CHECK(create_resource(funcs, device, &video) == D3DERR_NOTAVAILABLE);
    video.hResource = &runtime_target;
    video.Flags = (D3DDDI_RESOURCEFLAGS){.Texture = 1}; /* Lockable, not dynamic. */
    CHECK(create_resource(funcs, device, &video) == S_OK);
    CHECK(funcs->pfnDestroyResource(device, video.hResource) == S_OK);
    video.hResource = &runtime_target;
    video.Flags = (D3DDDI_RESOURCEFLAGS){.Texture = 1, .Dynamic = 1};
    CHECK(create_resource(funcs, device, &video) == S_OK);

    /* The whole surface: 17 by 3 blocks, the last column and row cut off. */
    D3DDDIARG_LOCK lock = {.hResource = video.hResource, .Flags = {.Discard = 1}};
    const D3DDDIARG_UNLOCK unlock = {.hResource = video.hResource};
    unsigned locks = video_locks, writes = video_write_locks;
    CHECK(funcs->pfnLock(device, &lock) == S_OK && lock.Pitch == pitch &&
          lock.SlicePitch == pitch * dxt_rows && lock.pSurfData && video_locks == locks);
    BYTE *const base = lock.pSurfData;
    CHECK(base < (BYTE *)target_backing || base >= (BYTE *)target_backing + 9 * 512);
    for (UINT by = 0; by < dxt_rows; ++by)
        for (UINT bx = 0; bx < dxt_columns; ++bx) {
            ids[by][bx] = by * dxt_columns + bx;
            solid_block(format, base + by * pitch + bx * size, ids[by][bx]);
        }
    memset((void *)target_backing, 0x5a, 9 * 512);
    CHECK(funcs->pfnUnlock(device, &unlock) == S_OK && video_locks == locks + 1 &&
          video_write_locks == writes + 1 && video_unlocks == video_locks);
    CHECK(video_shows(format, 0, 512, 65, 9, (RECT){0, 0, 65, 9}, ids));

    /* A rectangle on block edges, ending at the surface's lower edge. */
    memset((void *)target_backing, 0x5a, 9 * 512);
    lock = (D3DDDIARG_LOCK){.hResource = video.hResource, .Area = {4, 4, 12, 9},
        .Flags = {.AreaValid = 1}};
    CHECK(funcs->pfnLock(device, &lock) == S_OK && lock.Pitch == pitch &&
          lock.pSurfData == base + pitch + size);
    for (UINT by = 1; by < 3; ++by)
        for (UINT bx = 1; bx < 3; ++bx) {
            ids[by][bx] = 100u + by * 2u + bx;
            solid_block(format, base + by * pitch + bx * size, ids[by][bx]);
        }
    CHECK(funcs->pfnUnlock(device, &unlock) == S_OK);
    CHECK(video_shows(format, 0, 512, 65, 9, (RECT){4, 4, 12, 9}, ids));

    /* Rectangles that cut a block are refused and leave nothing locked. */
    static const RECT cut[] = {{3, 0, 8, 4}, {0, 2, 8, 8}, {0, 0, 6, 4}, {0, 0, 8, 6}};
    for (UINT i = 0; i < ARRAYSIZE(cut); ++i) {
        lock = (D3DDDIARG_LOCK){.hResource = video.hResource, .Area = cut[i],
            .Flags = {.AreaValid = 1}};
        CHECK(funcs->pfnLock(device, &lock) == E_INVALIDARG);
    }
    lock = (D3DDDIARG_LOCK){.hResource = video.hResource, .Flags = {.ReadOnly = 1}};
    locks = video_locks;
    CHECK(funcs->pfnLock(device, &lock) == S_OK && lock.pSurfData == base);
    CHECK(blocks_are(format, base, pitch, dxt_columns, dxt_rows, ids));
    CHECK(funcs->pfnUnlock(device, &unlock) == S_OK && video_locks == locks);

    /* As with the narrow formats (card #348), for a block-compressed one (card
     * #361): a DoNotWait lock is answered from the shadow with the runtime busy,
     * and the unlock's own lock, which unpacks the blocks into video memory,
     * waits. */
    video_busy_status = D3DERR_WASSTILLDRAWING;
    const unsigned no_wait = video_nowait_locks;
    locks = video_locks;
    lock = (D3DDDIARG_LOCK){.hResource = video.hResource, .Flags = {.DoNotWait = 1}};
    CHECK(funcs->pfnLock(device, &lock) == S_OK && lock.pSurfData == base &&
          video_locks == locks);
    for (UINT by = 0; by < dxt_rows; ++by)
        for (UINT bx = 0; bx < dxt_columns; ++bx) {
            ids[by][bx] = 130u + by * dxt_columns + bx;
            solid_block(format, base + by * pitch + bx * size, ids[by][bx]);
        }
    memset((void *)target_backing, 0x5a, 9 * 512);
    CHECK(funcs->pfnUnlock(device, &unlock) == S_OK && video_locks == locks + 1 &&
          video_nowait_locks == no_wait);
    video_busy_status = S_OK;
    CHECK(video_shows(format, 0, 512, 65, 9, (RECT){0, 0, 65, 9}, ids));

    /* UpdateTexture from system blocks fills video memory and the later lock. */
    for (UINT by = 0; by < dxt_rows; ++by)
        for (UINT bx = 0; bx < dxt_columns; ++bx) {
            source_ids[by][bx] = 200u + by * dxt_columns + bx;
            solid_block(format, source + by * pitch + bx * size, source_ids[by][bx]);
        }
    D3DDDI_SURFACEINFO system = {.Width = 65, .Height = 9, .pSysMem = source,
        .SysMemPitch = pitch};
    D3DDDIARG_CREATERESOURCE cpu = {.hResource = &system, .Pool = D3DDDIPOOL_SYSTEMMEM,
        .Format = format, .pSurfList = &system, .SurfCount = 1, .Flags = {.Texture = 1}};
    CHECK(create_resource(funcs, device, &cpu) == S_OK);
    D3DDDIARG_TEXBLT1 upload = {.hDstResource = video.hResource,
        .hSrcResource = cpu.hResource, .SrcRect = {0, 0, 65, 9}};
    memset((void *)target_backing, 0x5a, 9 * 512);
    CHECK(funcs->pfnTexBlt1(device, &upload) == S_OK);
    memcpy(ids, source_ids, sizeof(ids));
    CHECK(video_shows(format, 0, 512, 65, 9, (RECT){0, 0, 65, 9}, ids));
    lock = (D3DDDIARG_LOCK){.hResource = video.hResource, .Flags = {.ReadOnly = 1}};
    CHECK(funcs->pfnLock(device, &lock) == S_OK);
    CHECK(blocks_are(format, base, pitch, dxt_columns, dxt_rows, ids));
    CHECK(funcs->pfnTexBlt1(device, &upload) == E_INVALIDARG); /* While locked. */
    CHECK(funcs->pfnUnlock(device, &unlock) == S_OK);

    /* UpdateSurface of two blocks to another place. */
    D3DDDIARG_BLT part = {.hSrcResource = cpu.hResource, .hDstResource = video.hResource,
        .SrcRect = {0, 0, 8, 4}, .DstRect = {16, 4, 24, 8}};
    memset((void *)target_backing, 0x5a, 9 * 512);
    CHECK(funcs->pfnBlt(device, &part) == S_OK);
    ids[1][4] = source_ids[0][0];
    ids[1][5] = source_ids[0][1];
    CHECK(video_shows(format, 0, 512, 65, 9, (RECT){16, 4, 24, 8}, ids));

    /* A rectangle that cuts blocks moves the whole blocks it touches. */
    upload.SrcRect = (RECT){3, 1, 10, 6};
    upload.DstPoint = (POINT){3, 1};
    memset((void *)target_backing, 0x5a, 9 * 512);
    CHECK(funcs->pfnTexBlt1(device, &upload) == S_OK);
    for (UINT by = 0; by < 2; ++by)
        for (UINT bx = 0; bx < 3; ++bx)
            ids[by][bx] = source_ids[by][bx];
    CHECK(video_shows(format, 0, 512, 65, 9, (RECT){0, 0, 12, 8}, ids));
    /* Not where source and destination lie differently within their blocks. */
    part = (D3DDDIARG_BLT){.hSrcResource = cpu.hResource, .hDstResource = video.hResource,
        .SrcRect = {0, 0, 8, 4}, .DstRect = {2, 0, 10, 4}};
    memset((void *)target_backing, 0x5a, 9 * 512);
    CHECK(funcs->pfnBlt(device, &part) == E_INVALIDARG);
    CHECK(video_shows(format, 0, 512, 65, 9, (RECT){0, 0, 0, 0}, ids));
    /* Nor where it would leave part of a block inside the destination: a source
     * of 6x6 texels ends partway through its last blocks, across and down. */
    static BYTE small_blocks[2 * 2 * 16];
    for (UINT by = 0; by < 2; ++by)
        for (UINT bx = 0; bx < 2; ++bx)
            solid_block(format, small_blocks + by * 2u * size + bx * size, 400u + by * 2u + bx);
    D3DDDI_SURFACEINFO small = {.Width = 6, .Height = 6, .pSysMem = small_blocks,
        .SysMemPitch = 2 * size};
    D3DDDIARG_CREATERESOURCE odd = {.hResource = &small, .Pool = D3DDDIPOOL_SYSTEMMEM,
        .Format = format, .pSurfList = &small, .SurfCount = 1, .Flags = {.Texture = 1}};
    CHECK(create_resource(funcs, device, &odd) == S_OK);
    static const RECT partly[] = {{0, 0, 6, 4}, {0, 0, 4, 6}}; /* across, down */
    for (UINT i = 0; i < ARRAYSIZE(partly); ++i) {
        part = (D3DDDIARG_BLT){.hSrcResource = odd.hResource,
            .hDstResource = video.hResource, .SrcRect = partly[i], .DstRect = partly[i]};
        CHECK(funcs->pfnBlt(device, &part) == E_INVALIDARG);
        CHECK(video_shows(format, 0, 512, 65, 9, (RECT){0, 0, 0, 0}, ids));
    }
    CHECK(funcs->pfnDestroyResource(device, odd.hResource) == S_OK);
    lock = (D3DDDIARG_LOCK){.hResource = video.hResource, .Flags = {.ReadOnly = 1}};
    CHECK(funcs->pfnLock(device, &lock) == S_OK);
    CHECK(blocks_are(format, base, pitch, dxt_columns, dxt_rows, ids));
    CHECK(funcs->pfnUnlock(device, &unlock) == S_OK);
    CHECK(funcs->pfnDestroyResource(device, cpu.hResource) == S_OK);
    CHECK(funcs->pfnDestroyResource(device, video.hResource) == S_OK);

    /* A chain of 65x9, 32x4 and 16x2 texels: a level of its own, and an
     * UpdateTexture of one rectangle, which cuts the lower levels' blocks. */
    D3DDDI_SURFACEINFO chain[3] = {{.Width = 65, .Height = 9}, {.Width = 32, .Height = 4},
        {.Width = 16, .Height = 2}};
    static const UINT offsets[3] = {0, 9 * 512, 9 * 512 + 4 * 256};
    static const UINT columns[3] = {17, 8, 4}, rows[3] = {3, 1, 1};
    video = (D3DDDIARG_CREATERESOURCE){.hResource = &runtime_target,
        .Pool = D3DDDIPOOL_VIDEOMEMORY, .Format = format, .pSurfList = chain, .SurfCount = 3,
        .MipLevels = 3, .Flags = {.Texture = 1, .Dynamic = 1}};
    CHECK(create_resource(funcs, device, &video) == S_OK);
    static BYTE levels[3][3 * 17 * 16];
    UINT level_ids[3][3][17] = {{{0}}};
    D3DDDI_SURFACEINFO system_chain[3];
    for (UINT i = 0; i < 3; ++i) {
        for (UINT by = 0; by < rows[i]; ++by)
            for (UINT bx = 0; bx < columns[i]; ++bx) {
                level_ids[i][by][bx] = 300u + i * 60u + by * 17u + bx;
                solid_block(format, levels[i] + by * columns[i] * size + bx * size,
                            level_ids[i][by][bx]);
            }
        system_chain[i] = (D3DDDI_SURFACEINFO){.Width = chain[i].Width,
            .Height = chain[i].Height, .pSysMem = levels[i], .SysMemPitch = columns[i] * size};
    }
    cpu = (D3DDDIARG_CREATERESOURCE){.hResource = system_chain, .Pool = D3DDDIPOOL_SYSTEMMEM,
        .Format = format, .pSurfList = system_chain, .SurfCount = 3, .MipLevels = 3,
        .Flags = {.Texture = 1}};
    CHECK(create_resource(funcs, device, &cpu) == S_OK);

    lock = (D3DDDIARG_LOCK){.hResource = video.hResource, .SubResourceIndex = 2};
    const D3DDDIARG_UNLOCK third = {.hResource = video.hResource, .SubResourceIndex = 2};
    memset((void *)target_backing, 0x5a, 9 * 512 + 6 * 256);
    CHECK(funcs->pfnLock(device, &lock) == S_OK && lock.Pitch == 4 * size &&
          lock.SlicePitch == 4 * size);
    UINT last[3][17] = {{70, 71, 72, 73}};
    for (UINT bx = 0; bx < 4; ++bx)
        solid_block(format, (BYTE *)lock.pSurfData + bx * size, last[0][bx]);
    CHECK(funcs->pfnUnlock(device, &third) == S_OK);
    CHECK(video_shows(format, offsets[2], 256, 16, 2, (RECT){0, 0, 16, 2}, last));
    CHECK(stored_texel(offsets[1], 256, 0, 0) == 0x5a5a5a5au);
    CHECK(stored_texel(0, 512, 0, 0) == 0x5a5a5a5au);

    /* Level 0 takes two blocks. Level 1's rectangle, texels 4,2 to 8,4, and
     * level 2's, texels 2,1 to 4,2, each cut one block, which moves whole. */
    upload = (D3DDDIARG_TEXBLT1){.hDstResource = video.hResource,
        .hSrcResource = cpu.hResource, .SrcRect = {8, 4, 16, 8}, .DstPoint = {8, 4}};
    memset((void *)target_backing, 0x5a, 9 * 512 + 6 * 256);
    CHECK(funcs->pfnTexBlt1(device, &upload) == S_OK);
    CHECK(video_shows(format, 0, 512, 65, 9, (RECT){8, 4, 16, 8}, level_ids[0]));
    CHECK(video_shows(format, offsets[1], 256, 32, 4, (RECT){4, 0, 8, 4}, level_ids[1]));
    CHECK(video_shows(format, offsets[2], 256, 16, 2, (RECT){0, 0, 4, 2}, level_ids[2]));
    static const UINT moved[3] = {0, 1, 0};
    for (UINT i = 1; i < 3; ++i) {
        lock = (D3DDDIARG_LOCK){.hResource = video.hResource, .SubResourceIndex = i,
            .Flags = {.ReadOnly = 1}};
        const D3DDDIARG_UNLOCK done = {.hResource = video.hResource, .SubResourceIndex = i};
        CHECK(funcs->pfnLock(device, &lock) == S_OK);
        UINT got[3][17] = {{level_ids[i][0][moved[i]]}};
        CHECK(blocks_are(format, (const BYTE *)lock.pSurfData + moved[i] * size, lock.Pitch,
                         1, 1, got));
        CHECK(funcs->pfnUnlock(device, &done) == S_OK);
    }
    lock = (D3DDDIARG_LOCK){.hResource = video.hResource};
    CHECK(funcs->pfnLock(device, &lock) == S_OK);
    CHECK(funcs->pfnDestroyResource(device, video.hResource) == S_OK); /* While locked. */

    /* The same chain into a dynamic one that starts a level down (card #204):
     * video texels and the blocks a later lock reads. */
    video = (D3DDDIARG_CREATERESOURCE){.hResource = &runtime_target,
        .Pool = D3DDDIPOOL_VIDEOMEMORY, .Format = format, .pSurfList = &chain[1],
        .SurfCount = 2, .MipLevels = 2, .Flags = {.Texture = 1, .Dynamic = 1}};
    half_target = TRUE;
    CHECK(create_resource(funcs, device, &video) == S_OK);
    half_target = FALSE;
    upload = (D3DDDIARG_TEXBLT1){.hDstResource = video.hResource,
        .hSrcResource = cpu.hResource, .SrcRect = {0, 0, 65, 9}};
    memset((void *)target_backing, 0x5a, 6 * 256);
    CHECK(funcs->pfnTexBlt1(device, &upload) == S_OK);
    CHECK(video_shows(format, 0, 256, 32, 4, (RECT){0, 0, 32, 4}, level_ids[1]));
    CHECK(video_shows(format, 4 * 256, 256, 16, 2, (RECT){0, 0, 16, 2}, level_ids[2]));
    for (UINT i = 0; i < 2; ++i) {
        lock = (D3DDDIARG_LOCK){.hResource = video.hResource, .SubResourceIndex = i,
            .Flags = {.ReadOnly = 1}};
        const D3DDDIARG_UNLOCK done = {.hResource = video.hResource, .SubResourceIndex = i};
        CHECK(funcs->pfnLock(device, &lock) == S_OK);
        CHECK(blocks_are(format, lock.pSurfData, lock.Pitch, columns[i + 1], rows[i + 1],
                         level_ids[i + 1]));
        CHECK(funcs->pfnUnlock(device, &done) == S_OK);
    }
    CHECK(funcs->pfnDestroyResource(device, video.hResource) == S_OK);
    CHECK(funcs->pfnDestroyResource(device, cpu.hResource) == S_OK);
    return 0;
}

/* DXT1, DXT3 and DXT5: 4x4 blocks in system memory, decoded into video memory. */
static int check_block_textures(HANDLE device, const D3DDDI_DEVICEFUNCS *funcs)
{
    static const D3DDDIFORMAT formats[] = {D3DDDIFMT_DXT1, D3DDDIFMT_DXT3, D3DDDIFMT_DXT5};
    /* The two alpha ramps of DXT5, worked out by hand. */
    static const BYTE falling[8] = {255, 0, 219, 182, 146, 109, 73, 36};
    static const BYTE rising[8] = {10, 210, 50, 90, 130, 170, 0, 255};
    static BYTE blocks[dxt_rows][dxt_columns * 16];
    for (UINT n = 0; n < ARRAYSIZE(formats); ++n) {
        const D3DDDIFORMAT format = formats[n];
        const UINT size = format == D3DDDIFMT_DXT1 ? 8u : 16u;
        memset(blocks, 0, sizeof(blocks));
        for (UINT by = 0; by < dxt_rows; ++by)
            for (UINT bx = 0; bx < dxt_columns; ++bx) {
                BYTE *block = blocks[by] + bx * size;
                /* Each block's first colour names it; the second is black, so
                 * DXT1 takes four colours. Columns 0 to 3 take indices 0 to 3. */
                const UINT first = ((bx + 1u) << 11) | ((by * 20u + 1u) << 5) | (bx & 31u);
                BYTE *colour = block + size - 8u;
                colour[0] = (BYTE)first;
                colour[1] = (BYTE)(first >> 8);
                memset(colour + 4, 0xe4, 4);
                if (format == D3DDDIFMT_DXT3)
                    for (UINT i = 0; i < 8; ++i)
                        block[i] = (BYTE)((2u * i) | (2u * i + 1u) << 4);
                if (format == D3DDDIFMT_DXT5) {
                    UINT64 bits = 0;
                    for (UINT i = 0; i < 16; ++i)
                        bits |= (UINT64)(i & 7u) << (3u * i);
                    block[0] = bx & 1u ? 10 : 255;
                    block[1] = bx & 1u ? 210 : 0;
                    for (UINT i = 0; i < 6; ++i)
                        block[2 + i] = (BYTE)(bits >> (8u * i));
                }
            }
        D3DDDI_SURFACEINFO system = {.Width = 65, .Height = 9, .pSysMem = blocks,
            .SysMemPitch = sizeof(blocks[0])};
        D3DDDIARG_CREATERESOURCE cpu = {.hResource = &system, .Pool = D3DDDIPOOL_SYSTEMMEM,
            .Format = format, .pSurfList = &system, .SurfCount = 1, .Flags = {.Texture = 1}};
        system.SysMemPitch = dxt_columns * size - 1u;
        CHECK(create_resource(funcs, device, &cpu) == E_INVALIDARG);
        system.SysMemPitch = sizeof(blocks[0]);
        CHECK(create_resource(funcs, device, &cpu) == S_OK);
        D3DDDIARG_LOCK area = {.hResource = cpu.hResource, .Area = {4, 4, 8, 8},
            .Flags = {.AreaValid = 1}};
        CHECK(funcs->pfnLock(device, &area) == D3DERR_NOTAVAILABLE);

        CHECK(!check_dynamic_blocks(device, funcs, format));
        D3DDDI_SURFACEINFO local = {.Width = 65, .Height = 9};
        D3DDDIARG_CREATERESOURCE video = {.hResource = &runtime_target,
            .Pool = D3DDDIPOOL_VIDEOMEMORY, .Format = format, .pSurfList = &local,
            .SurfCount = 1, .Flags = {.Texture = 1, .NotLockable = 1}};
        CHECK(create_resource(funcs, device, &video) == S_OK);

        /* The whole surface, then a rectangle that starts inside a block. */
        for (UINT pass = 0; pass < 2; ++pass) {
            const RECT rect = pass ? (RECT){3, 1, 62, 8} : (RECT){0, 0, 65, 9};
            for (UINT y = 0; y < 9; ++y)
                memset((BYTE *)target_backing + y * 512, 0x5a, 65 * 4);
            D3DDDIARG_TEXBLT1 upload = {.hDstResource = video.hResource,
                .hSrcResource = cpu.hResource, .SrcRect = rect,
                .DstPoint = {rect.left, rect.top}};
            CHECK(funcs->pfnTexBlt1(device, &upload) == S_OK);
            for (UINT y = 0; y < 9; ++y)
                for (UINT x = 0; x < 65; ++x) {
                    const UINT bx = x / 4u, at = 4u * (y & 3u) + (x & 3u);
                    const UINT first = ((bx + 1u) << 11) | (((y / 4u) * 20u + 1u) << 5) |
                        (bx & 31u);
                    const UINT full = opaque565(first);
                    UINT expected = full;
                    if ((x & 3u) == 1u) expected = 0xff000000u;
                    if ((x & 3u) >= 2u) {
                        const UINT weight = (x & 3u) == 2u ? 2u : 1u;
                        expected = 0xff000000u;
                        for (UINT shift = 0; shift < 24; shift += 8)
                            expected |= (((full >> shift) & 255u) * weight + 1u) / 3u << shift;
                    }
                    if (format == D3DDDIFMT_DXT3)
                        expected = (expected & 0x00ffffffu) | (at * 17u) << 24;
                    if (format == D3DDDIFMT_DXT5)
                        expected = (expected & 0x00ffffffu) |
                            (UINT)(bx & 1u ? rising : falling)[at & 7u] << 24;
                    if (x < (UINT)rect.left || x >= (UINT)rect.right ||
                        y < (UINT)rect.top || y >= (UINT)rect.bottom)
                        expected = 0x5a5a5a5au;
                    UINT stored;
                    memcpy(&stored, (const BYTE *)target_backing + y * 512 + x * 4, 4);
                    CHECK(stored == expected);
                }
        }

        /* DXT1 with the first colour not above the second: three colours, and
         * the fourth entry transparent. DXT3 and DXT5 keep four. */
        BYTE *colour = blocks[0] + size - 8u;
        colour[0] = 0x1f; colour[1] = 0x00; /* blue */
        colour[2] = 0x00; colour[3] = 0xf8; /* red */
        D3DDDIARG_TEXBLT1 one = {.hDstResource = video.hResource,
            .hSrcResource = cpu.hResource, .SrcRect = {0, 0, 4, 1}};
        CHECK(funcs->pfnTexBlt1(device, &one) == S_OK);
        const UINT *row = target_backing;
        if (format == D3DDDIFMT_DXT1)
            CHECK(row[0] == 0xff0000ffu && row[1] == 0xffff0000u && row[2] == 0xff7f007fu &&
                  row[3] == 0);
        else
            CHECK((row[0] & 0xffffffu) == 0x0000ffu && (row[1] & 0xffffffu) == 0xff0000u &&
                  (row[2] & 0xffffffu) == 0x5500aau && (row[3] & 0xffffffu) == 0xaa0055u);

        /* No copy that would keep the blocks. */
        D3DDDI_SURFACEINFO other = system;
        static BYTE copy[sizeof(blocks)];
        other.pSysMem = copy;
        D3DDDIARG_CREATERESOURCE second = cpu;
        second.hResource = &other;
        second.pSurfList = &other;
        CHECK(create_resource(funcs, device, &second) == S_OK);
        D3DDDIARG_BLT blt = {.hSrcResource = cpu.hResource, .hDstResource = second.hResource,
            .SrcRect = {0, 0, 8, 8}, .DstRect = {0, 0, 8, 8}};
        CHECK(funcs->pfnBlt(device, &blt) == D3DERR_NOTAVAILABLE);
        blt.DstRect = (RECT){0, 0, 16, 8};
        CHECK(funcs->pfnBlt(device, &blt) == D3DERR_NOTAVAILABLE);

        CHECK(funcs->pfnDestroyResource(device, second.hResource) == S_OK);
        CHECK(funcs->pfnDestroyResource(device, cpu.hResource) == S_OK);
        CHECK(funcs->pfnDestroyResource(device, video.hResource) == S_OK);
    }
    return 0;
}

/* The timestamp queries: the frequency, the disjoint flag, and a time that the
 * GPU writes into the query's report. */
static int check_timestamps(HANDLE device, const D3DDDI_DEVICEFUNCS *funcs)
{
    D3DDDIARG_CREATEQUERY create = {.QueryType = D3DDDIQUERYTYPE_TIMESTAMPFREQ};
    CHECK(funcs->pfnCreateQuery(device, &create) == S_OK);
    const HANDLE frequency = create.hQuery;
    create.QueryType = D3DDDIQUERYTYPE_TIMESTAMPDISJOINT;
    CHECK(funcs->pfnCreateQuery(device, &create) == S_OK);
    const HANDLE disjoint = create.hQuery;
    create.QueryType = D3DDDIQUERYTYPE_TIMESTAMP;
    CHECK(funcs->pfnCreateQuery(device, &create) == S_OK);
    const HANDLE stamp = create.hQuery;

    UINT64 value = 7;
    D3DDDIARG_GETQUERYDATA get = {.hQuery = frequency, .pData = &value};
    D3DDDIARG_ISSUEQUERY issue = {.hQuery = frequency, .Flags = {.End = 1}};
    CHECK(funcs->pfnIssueQuery(device, &issue) == S_OK && SetEvent(query_event));
    CHECK(funcs->pfnGetQueryData(device, &get) == S_OK && value == 1000000000u);

    /* Only the disjoint query has a beginning, and it signals nothing. */
    const unsigned signals = query_signals;
    issue = (D3DDDIARG_ISSUEQUERY){.hQuery = disjoint, .Flags = {.Begin = 1}};
    CHECK(funcs->pfnIssueQuery(device, &issue) == S_OK && query_signals == signals);
    issue.hQuery = stamp;
    CHECK(funcs->pfnIssueQuery(device, &issue) == E_INVALIDARG);
    BOOL broken = 0x5a;
    issue = (D3DDDIARG_ISSUEQUERY){.hQuery = disjoint, .Flags = {.End = 1}};
    CHECK(funcs->pfnIssueQuery(device, &issue) == S_OK && SetEvent(query_event));
    get = (D3DDDIARG_GETQUERYDATA){.hQuery = disjoint, .pData = &broken};
    CHECK(funcs->pfnGetQueryData(device, &get) == S_OK && broken == FALSE);

    /* A time: one report buffer for the query, a packet for each End. */
    issue.hQuery = stamp;
    get = (D3DDDIARG_GETQUERYDATA){.hQuery = stamp, .pData = &value};
    for (UINT round = 1; round <= 2; ++round) {
        value = 7;
        CHECK(funcs->pfnIssueQuery(device, &issue) == S_OK && report_allocations == 1 &&
              time_packets == round);
        CHECK(funcs->pfnGetQueryData(device, &get) == S_FALSE && value == 7);
        CHECK(SetEvent(query_event));
        CHECK(funcs->pfnGetQueryData(device, &get) == S_OK && value == gpu_time + round);
    }
    /* The context passed but no report came: an error, never an old time. */
    lose_report = TRUE;
    value = 7;
    CHECK(funcs->pfnIssueQuery(device, &issue) == S_OK && SetEvent(query_event));
    CHECK(funcs->pfnGetQueryData(device, &get) == E_FAIL && value == 7);
    lose_report = FALSE;

    const unsigned frees = report_frees;
    CHECK(funcs->pfnDestroyQuery(device, stamp) == S_OK && report_frees == frees + 1);
    CHECK(funcs->pfnDestroyQuery(device, disjoint) == S_OK);
    CHECK(funcs->pfnDestroyQuery(device, frequency) == S_OK && report_frees == frees + 1);
    return 0;
}

/* An offscreen plain surface in video memory: Lock, UpdateSurface into it,
 * a copy inside it, and a copy back to system memory. */
static int check_video_surface(D3DDDI_ADAPTERFUNCS *adapter, HANDLE adapter_handle,
    D3DDDIARG_CREATEDEVICE *args, D3DDDI_DEVICECALLBACKS *callbacks, D3DDDI_DEVICEFUNCS *funcs)
{
    callbacks->pfnLockCb = lock_video;
    callbacks->pfnSignalSynchronizationObject2Cb = signal_query;
    callbacks->pfnUnlockCb = unlock_video;
    args->hDevice = &runtime_device;
    alpha_mode = TRUE;
    CHECK(adapter->pfnCreateDevice(adapter_handle, args) == S_OK);
    const D3DDDI_SURFACEINFO video_surface = {.Width = 65, .Height = 9};
    D3DDDIARG_CREATERESOURCE video = {
        .hResource = &runtime_target, .Pool = D3DDDIPOOL_VIDEOMEMORY,
        .Format = D3DDDIFMT_A8R8G8B8, .pSurfList = &video_surface, .SurfCount = 1,
    };
    video.Format = D3DDDIFMT_R5G6B5;
    CHECK(create_resource(funcs, args->hDevice, &video) == D3DERR_NOTAVAILABLE);
    video.Format = D3DDDIFMT_A8R8G8B8;
    video.Flags.CpuOptimized = 1;
    CHECK(create_resource(funcs, args->hDevice, &video) == D3DERR_NOTAVAILABLE);
    video.Flags.CpuOptimized = 0;
    video.Flags.Texture = 1; /* A one-level texture is the same surface. */
    CHECK(create_resource(funcs, args->hDevice, &video) == S_OK);
    static UINT source[9][65], result[9][65];
    for (UINT y = 0; y < 9; ++y)
        for (UINT x = 0; x < 65; ++x) {
            source[y][x] = 0x40000000u | (y << 8) | x;
            result[y][x] = 0xa5a5a5a5u;
        }
    D3DDDI_SURFACEINFO from = {.Width = 65, .Height = 9, .pSysMem = source, .SysMemPitch = 260};
    D3DDDI_SURFACEINFO to = {.Width = 65, .Height = 9, .pSysMem = result, .SysMemPitch = 260};
    D3DDDIARG_CREATERESOURCE cpu = {.hResource = &from, .Pool = D3DDDIPOOL_SYSTEMMEM,
        .Format = D3DDDIFMT_A8R8G8B8, .pSurfList = &from, .SurfCount = 1};
    CHECK(create_resource(funcs, args->hDevice, &cpu) == S_OK);
    const HANDLE from_handle = cpu.hResource;
    cpu.hResource = &to;
    cpu.pSurfList = &to;
    CHECK(create_resource(funcs, args->hDevice, &cpu) == S_OK);
    const HANDLE to_handle = cpu.hResource;

    /* A write lock of part of the video surface goes through LockCb. */
    D3DDDIARG_LOCK lock = {.hResource = video.hResource, .Area = {3, 2, 8, 5},
        .Flags = {.AreaValid = 1}};
    D3DDDIARG_UNLOCK unlock = {.hResource = video.hResource};
    CHECK(funcs->pfnLock(args->hDevice, &lock) == S_OK && video_locks == 1 &&
        video_write_locks == 1 && lock.Pitch == 512 &&
        (const BYTE *)lock.pSurfData == (const BYTE *)target_backing + 2 * 512 + 3 * 4);
    CHECK(funcs->pfnLock(args->hDevice, &lock) == E_INVALIDARG && video_locks == 1);
    CHECK(funcs->pfnUnlock(args->hDevice, &unlock) == S_OK && video_unlocks == 1);

    /* UpdateSurface: system memory into video memory. */
    D3DDDIARG_BLT blt = {.hSrcResource = from_handle, .hDstResource = video.hResource,
        .SrcRect = {0, 0, 65, 9}, .DstRect = {0, 0, 65, 9}};
    CHECK(funcs->pfnBlt(args->hDevice, &blt) == S_OK && video_locks == 2 && video_unlocks == 2);
    for (UINT y = 0; y < 9; ++y)
        CHECK(!memcmp((const BYTE *)target_backing + y * 512, source[y], 260));

    /* StretchRect inside one allocation, with a point filter: one lock. */
    blt = (D3DDDIARG_BLT){.hSrcResource = video.hResource, .hDstResource = video.hResource,
        .SrcRect = {0, 0, 4, 2}, .DstRect = {10, 5, 14, 7}, .Flags = {.Point = 1}};
    CHECK(funcs->pfnBlt(args->hDevice, &blt) == S_OK && video_locks == 3 && video_unlocks == 3 &&
        video_write_locks == 3);

    /* And back, through a read-only lock. */
    blt = (D3DDDIARG_BLT){.hSrcResource = video.hResource, .hDstResource = to_handle,
        .SrcRect = {0, 0, 65, 9}, .DstRect = {0, 0, 65, 9}};
    CHECK(funcs->pfnBlt(args->hDevice, &blt) == S_OK && video_locks == 4 &&
        video_write_locks == 3);
    for (UINT y = 0; y < 9; ++y)
        for (UINT x = 0; x < 65; ++x) {
            const BOOL copied = x >= 10 && x < 14 && y >= 5 && y < 7;
            CHECK(result[y][x] == (copied ? source[y - 5][x - 10] : source[y][x]));
        }

    /* A linear stretch between two system surfaces stays refused. */
    blt = (D3DDDIARG_BLT){.hSrcResource = from_handle, .hDstResource = to_handle,
        .SrcRect = {0, 0, 6, 3}, .DstRect = {20, 6, 22, 7}, .Flags = {.Linear = 1}};
    CHECK(funcs->pfnBlt(args->hDevice, &blt) == D3DERR_NOTAVAILABLE && video_locks == 4);
    blt = (D3DDDIARG_BLT){.hSrcResource = video.hResource, .hDstResource = video.hResource,
        .SrcRect = {0, 0, 6, 3}, .DstRect = {20, 6, 22, 7}};
    /* A point stretch takes the texel under each destination pixel's centre:
     * of 6x3 into 2x1, texels (1, 1) and (4, 1). One allocation, one lock. */
    blt.Flags = (D3DDDI_BLTFLAGS){.Point = 1};
    CHECK(funcs->pfnBlt(args->hDevice, &blt) == S_OK && video_locks == 5 && video_unlocks == 5 &&
        video_write_locks == 4);
    const UINT *stretched = (const UINT *)((const BYTE *)target_backing + 6 * 512);
    CHECK(stretched[20] == source[1][1] && stretched[21] == source[1][4] &&
        stretched[19] == source[6][19] && stretched[22] == source[6][22]);
    /* Into system memory, 2x2 into 4x4 repeats each texel twice. */
    blt = (D3DDDIARG_BLT){.hSrcResource = video.hResource, .hDstResource = to_handle,
        .SrcRect = {30, 1, 32, 3}, .DstRect = {40, 2, 44, 6}};
    CHECK(funcs->pfnBlt(args->hDevice, &blt) == S_OK && video_locks == 6 &&
        video_write_locks == 4);
    for (UINT y = 0; y < 4; ++y)
        for (UINT x = 0; x < 4; ++x)
            CHECK(result[2 + y][40 + x] == source[1 + y / 2][30 + x / 2]);
    /* A linear stretch maps pixel centres: two texels across four pixels are
     * taken a quarter before the first, at a quarter and three quarters of the
     * way, and a quarter past the second. The outer two blend with the texels
     * beside the rectangle. Values by hand. Rows 0, 7 and 8 are not looked at
     * below. */
    UINT *const first_row = (UINT *)(UINT_PTR)target_backing;
    UINT *const seventh = (UINT *)((BYTE *)first_row + 7 * 512);
    UINT *const eighth = (UINT *)((BYTE *)first_row + 8 * 512);
    seventh[39] = 0x00000000u;
    seventh[40] = 0x00102030u;
    seventh[41] = 0xff90a0b0u;
    seventh[42] = 0xffffffffu;
    first_row[54] = 0x11111111u;
    blt = (D3DDDIARG_BLT){.hSrcResource = video.hResource, .hDstResource = video.hResource,
        .SrcRect = {40, 7, 42, 8}, .DstRect = {50, 0, 54, 1}, .Flags = {.Linear = 1}};
    CHECK(funcs->pfnBlt(args->hDevice, &blt) == S_OK && video_locks == 7 && video_unlocks == 7);
    CHECK(first_row[50] == 0x000c1824u && first_row[51] == 0x40304050u &&
          first_row[52] == 0xbf708090u && first_row[53] == 0xffacb8c4u &&
          first_row[54] == 0x11111111u);
    /* At the surface's edge there is nothing outside to blend with. */
    seventh[0] = 0x00102030u;
    seventh[1] = 0xff90a0b0u;
    blt = (D3DDDIARG_BLT){.hSrcResource = video.hResource, .hDstResource = video.hResource,
        .SrcRect = {0, 7, 2, 8}, .DstRect = {60, 0, 64, 1}, .Flags = {.Linear = 1}};
    CHECK(funcs->pfnBlt(args->hDevice, &blt) == S_OK && video_locks == 8);
    CHECK(first_row[60] == 0x00102030u && first_row[61] == 0x40304050u);
    /* Halving 4x2 takes the mean of each 2x2 block, rounded to nearest. */
    for (UINT x = 0; x < 4; ++x) {
        seventh[40 + x] = 0x04040404u * (x + 1u);
        eighth[40 + x] = 0x04040404u * (x + 1u) + 0x02020202u;
    }
    blt = (D3DDDIARG_BLT){.hSrcResource = video.hResource, .hDstResource = video.hResource,
        .SrcRect = {40, 7, 44, 9}, .DstRect = {56, 0, 58, 1}, .Flags = {.Linear = 1}};
    CHECK(funcs->pfnBlt(args->hDevice, &blt) == S_OK && video_locks == 9);
    CHECK(first_row[56] == 0x07070707u && first_row[57] == 0x0f0f0f0fu);
    /* Format-converting StretchRect between A8R8G8B8 and X8R8G8B8, with point
     * and linear filters. RGB is preserved; X8 source alpha becomes 0xFF in an
     * A8 destination. */
    static UINT x8_result[9][65], x8_source[9][65];
    memset(x8_result, 0xa5, sizeof(x8_result));
    for (UINT y = 0; y < 9; ++y)
        for (UINT x = 0; x < 65; ++x)
            x8_source[y][x] = 0x50000000u | (y << 8) | x;
    D3DDDI_SURFACEINFO x8_surface = {
        .Width = 65, .Height = 9, .pSysMem = x8_result, .SysMemPitch = sizeof(x8_result[0]),
    };
    D3DDDIARG_CREATERESOURCE x8_cpu = {
        .hResource = &x8_surface, .Pool = D3DDDIPOOL_SYSTEMMEM,
        .Format = D3DDDIFMT_X8R8G8B8, .pSurfList = &x8_surface, .SurfCount = 1,
    };
    CHECK(create_resource(funcs, args->hDevice, &x8_cpu) == S_OK);
    D3DDDI_SURFACEINFO x8_from = {
        .Width = 65, .Height = 9, .pSysMem = x8_source, .SysMemPitch = sizeof(x8_source[0]),
    };
    D3DDDIARG_CREATERESOURCE x8_src = {
        .hResource = &x8_from, .Pool = D3DDDIPOOL_SYSTEMMEM,
        .Format = D3DDDIFMT_X8R8G8B8, .pSurfList = &x8_from, .SurfCount = 1,
    };
    CHECK(create_resource(funcs, args->hDevice, &x8_src) == S_OK);

    const unsigned x8_locks = video_locks, x8_writes = video_write_locks;
    /* A8 to X8, point filter. */
    blt = (D3DDDIARG_BLT){.hSrcResource = video.hResource, .hDstResource = x8_cpu.hResource,
        .SrcRect = {0, 0, 4, 2}, .DstRect = {10, 5, 18, 9}, .Flags = {.Point = 1}};
    CHECK(funcs->pfnBlt(args->hDevice, &blt) == S_OK && video_locks == x8_locks + 1 &&
        video_write_locks == x8_writes);
    for (UINT y = 0; y < 4; ++y)
        for (UINT x = 0; x < 8; ++x)
            CHECK(x8_result[5 + y][10 + x] == source[y / 2][x / 2]);
    /* A8 to X8, linear filter: two texels across four pixels, blended as
     * between like formats. Values by hand. */
    blt = (D3DDDIARG_BLT){.hSrcResource = video.hResource, .hDstResource = x8_cpu.hResource,
        .SrcRect = {40, 7, 42, 8}, .DstRect = {50, 0, 54, 1}, .Flags = {.Linear = 1}};
    CHECK(funcs->pfnBlt(args->hDevice, &blt) == S_OK && video_locks == x8_locks + 2);
    CHECK(x8_result[0][49] == 0xa5a5a5a5u && x8_result[0][50] == 0x03030303u &&
          x8_result[0][51] == 0x05050505u && x8_result[0][52] == 0x07070707u &&
          x8_result[0][53] == 0x09090909u && x8_result[0][54] == 0xa5a5a5a5u);

    /* X8 to A8, point filter: alpha becomes 0xFF. */
    blt = (D3DDDIARG_BLT){.hSrcResource = x8_src.hResource, .hDstResource = video.hResource,
        .SrcRect = {0, 0, 4, 2}, .DstRect = {10, 5, 18, 9}, .Flags = {.Point = 1}};
    CHECK(funcs->pfnBlt(args->hDevice, &blt) == S_OK && video_locks == x8_locks + 3 &&
        video_write_locks == x8_writes + 1);
    blt = (D3DDDIARG_BLT){.hSrcResource = video.hResource, .hDstResource = to_handle,
        .SrcRect = {0, 0, 65, 9}, .DstRect = {0, 0, 65, 9}};
    CHECK(funcs->pfnBlt(args->hDevice, &blt) == S_OK);
    for (UINT y = 0; y < 4; ++y)
        for (UINT x = 0; x < 8; ++x)
            CHECK(result[5 + y][10 + x] ==
                  (0xFF000000u | (x8_source[y / 2][x / 2] & 0x00ffffffu)));
    /* X8 to A8, linear filter: alpha becomes 0xFF. */
    blt = (D3DDDIARG_BLT){.hSrcResource = x8_src.hResource, .hDstResource = video.hResource,
        .SrcRect = {40, 7, 42, 8}, .DstRect = {50, 0, 54, 1}, .Flags = {.Linear = 1}};
    CHECK(funcs->pfnBlt(args->hDevice, &blt) == S_OK && video_locks == x8_locks + 5 &&
        video_write_locks == x8_writes + 2);
    blt = (D3DDDIARG_BLT){.hSrcResource = video.hResource, .hDstResource = to_handle,
        .SrcRect = {50, 0, 54, 1}, .DstRect = {50, 0, 54, 1}};
    CHECK(funcs->pfnBlt(args->hDevice, &blt) == S_OK);
    CHECK(result[0][50] == 0xff000728u && result[0][51] == 0xff000728u &&
          result[0][52] == 0xff000729u && result[0][53] == 0xff000729u);

    /* Equal sizes convert too, with either filter or none, pixel for pixel:
     * X8 to A8 gets alpha one, A8 to X8 keeps the bytes. */
    static const D3DDDI_BLTFLAGS equal_flags[3] = {{.Value = 0}, {.Point = 1},
        {.Linear = 1}};
    for (UINT i = 0; i < 3; ++i) {
        /* The whole surface first holds the A8 source, so that each setting's
         * copy is seen on its own and every pixel beside it can be checked
         * (card #319, asked for in #119's review). */
        blt = (D3DDDIARG_BLT){.hSrcResource = from_handle, .hDstResource = video.hResource,
            .SrcRect = {0, 0, 65, 9}, .DstRect = {0, 0, 65, 9}};
        CHECK(funcs->pfnBlt(args->hDevice, &blt) == S_OK);
        blt = (D3DDDIARG_BLT){.hSrcResource = x8_src.hResource,
            .hDstResource = video.hResource, .SrcRect = {3, 1, 11, 6},
            .DstRect = {20, 2, 28, 7}, .Flags = equal_flags[i]};
        CHECK(funcs->pfnBlt(args->hDevice, &blt) == S_OK);
        memset(result, 0, sizeof(result));
        blt = (D3DDDIARG_BLT){.hSrcResource = video.hResource, .hDstResource = to_handle,
            .SrcRect = {0, 0, 65, 9}, .DstRect = {0, 0, 65, 9}};
        CHECK(funcs->pfnBlt(args->hDevice, &blt) == S_OK);
        for (UINT y = 0; y < 9; ++y)
            for (UINT x = 0; x < 65; ++x)
                CHECK(result[y][x] == (x >= 20 && x < 28 && y >= 2 && y < 7 ?
                      (0xFF000000u | (x8_source[1 + y - 2][3 + x - 20] & 0x00ffffffu)) :
                      source[y][x]));

        memset(x8_result, 0xa5, sizeof(x8_result));
        blt = (D3DDDIARG_BLT){.hSrcResource = video.hResource,
            .hDstResource = x8_cpu.hResource, .SrcRect = {20, 2, 28, 7},
            .DstRect = {1, 3, 9, 8}, .Flags = equal_flags[i]};
        CHECK(funcs->pfnBlt(args->hDevice, &blt) == S_OK);
        for (UINT y = 0; y < 9; ++y)
            for (UINT x = 0; x < 65; ++x)
                CHECK(x8_result[y][x] == (x >= 1 && x < 9 && y >= 3 && y < 8 ?
                      result[2 + y - 3][20 + x - 1] : 0xa5a5a5a5u));
    }
    /* X8 to A8 between two system surfaces, at equal sizes, with each flag
     * setting: alpha one inside, nothing written beside it (card #319). */
    for (UINT i = 0; i < 3; ++i) {
        memset(result, 0xa5, sizeof(result));
        blt = (D3DDDIARG_BLT){.hSrcResource = x8_src.hResource, .hDstResource = to_handle,
            .SrcRect = {3, 1, 11, 6}, .DstRect = {20, 2, 28, 7}, .Flags = equal_flags[i]};
        CHECK(funcs->pfnBlt(args->hDevice, &blt) == S_OK);
        for (UINT y = 0; y < 9; ++y)
            for (UINT x = 0; x < 65; ++x)
                CHECK(result[y][x] == (x >= 20 && x < 28 && y >= 2 && y < 7 ?
                      (0xFF000000u | (x8_source[1 + y - 2][3 + x - 20] & 0x00ffffffu)) :
                      0xa5a5a5a5u));
    }
    /* Between two system surfaces as well. */
    memset(x8_result, 0xa5, sizeof(x8_result));
    blt = (D3DDDIARG_BLT){.hSrcResource = from_handle, .hDstResource = x8_cpu.hResource,
        .SrcRect = {5, 2, 9, 4}, .DstRect = {0, 0, 4, 2}};
    CHECK(funcs->pfnBlt(args->hDevice, &blt) == S_OK);
    for (UINT y = 0; y < 2; ++y)
        for (UINT x = 0; x < 4; ++x)
            CHECK(x8_result[y][x] == source[2 + y][5 + x]);

    CHECK(funcs->pfnDestroyResource(args->hDevice, x8_cpu.hResource) == S_OK);
    CHECK(funcs->pfnDestroyResource(args->hDevice, x8_src.hResource) == S_OK);
    D3DDDIARG_COLORFILL fill = {.hResource = video.hResource, .DstRect = {1, 2, 5, 6},
        .Color = 0x7bde2468u};
    const unsigned before = renders;
    CHECK(funcs->pfnColorFill(args->hDevice, &fill) == S_OK && renders == before + 1);
    CHECK(((const UINT *)((const BYTE *)target_backing + 2 * 512))[1] == 0x7bde2468u);
    CHECK(funcs->pfnDestroyResource(args->hDevice, from_handle) == S_OK);
    CHECK(funcs->pfnDestroyResource(args->hDevice, to_handle) == S_OK);
    CHECK(funcs->pfnDestroyResource(args->hDevice, video.hResource) == S_OK);
    /* What d3d9.dll sends for a default-pool texture. NotLockable without
     * Texture is not a surface it asks for. */
    video.hResource = &runtime_target;
    video.Flags = (D3DDDI_RESOURCEFLAGS){.NotLockable = 1};
    CHECK(create_resource(funcs, args->hDevice, &video) == D3DERR_NOTAVAILABLE);
    video.Flags.Texture = 1;
    CHECK(create_resource(funcs, args->hDevice, &video) == S_OK);
    D3DDDIARG_LOCK denied = {.hResource = video.hResource};
    const unsigned locks = video_locks;
    CHECK(funcs->pfnLock(args->hDevice, &denied) == D3DERR_NOTAVAILABLE && video_locks == locks);
    CHECK(funcs->pfnDestroyResource(args->hDevice, video.hResource) == S_OK);
    /* A render target that is also a texture is a render target's surface. */
    video.hResource = &runtime_target;
    video.Flags = (D3DDDI_RESOURCEFLAGS){.RenderTarget = 1, .Texture = 1};
    CHECK(create_resource(funcs, args->hDevice, &video) == S_OK);
    const D3DDDIARG_SETRENDERTARGET into_texture = {.hRenderTarget = video.hResource};
    CHECK(funcs->pfnSetRenderTarget(args->hDevice, &into_texture) == S_OK);
    D3DDDIARG_LOCK unlockable = {.hResource = video.hResource};
    CHECK(funcs->pfnLock(args->hDevice, &unlockable) == D3DERR_NOTAVAILABLE);
    CHECK(funcs->pfnDestroyResource(args->hDevice, video.hResource) == S_OK);
    video.hResource = &runtime_target;
    video.Flags = (D3DDDI_RESOURCEFLAGS){.Texture = 1, .NotLockable = 1};
    CHECK(create_resource(funcs, args->hDevice, &video) == S_OK);
    /* Only a dynamic texture takes a discard. */
    denied.Flags.Discard = 1;
    CHECK(funcs->pfnLock(args->hDevice, &denied) == E_INVALIDARG && video_locks == locks);
    CHECK(funcs->pfnDestroyResource(args->hDevice, video.hResource) == S_OK);
    /* A dynamic default-pool texture is locked for writing, discard or not. */
    video.hResource = &runtime_target;
    video.Flags = (D3DDDI_RESOURCEFLAGS){.Dynamic = 1};
    CHECK(create_resource(funcs, args->hDevice, &video) == D3DERR_NOTAVAILABLE);
    video.Flags.Texture = 1;
    CHECK(create_resource(funcs, args->hDevice, &video) == S_OK);
    D3DDDIARG_LOCK discard = {.hResource = video.hResource, .Flags = {.Discard = 1}};
    const D3DDDIARG_UNLOCK discarded = {.hResource = video.hResource};
    const unsigned writes = video_write_locks;
    CHECK(funcs->pfnLock(args->hDevice, &discard) == S_OK && video_locks == locks + 1 &&
          video_write_locks == writes + 1 && discard.pSurfData == target_backing &&
          discard.Pitch == 512);
    CHECK(funcs->pfnUnlock(args->hDevice, &discarded) == S_OK);
    discard.Flags = (D3DDDI_LOCKFLAGS){.NoOverwrite = 1};
    CHECK(funcs->pfnLock(args->hDevice, &discard) == E_INVALIDARG);
    CHECK(funcs->pfnDestroyResource(args->hDevice, video.hResource) == S_OK);
    /* A DoNotWait lock of a plain offscreen surface, neither a texture nor
     * dynamic, asks the runtime not to wait as well (card #348). */
    video.hResource = &runtime_target;
    video.Flags = (D3DDDI_RESOURCEFLAGS){0};
    CHECK(create_resource(funcs, args->hDevice, &video) == S_OK);
    D3DDDIARG_LOCK hurried = {.hResource = video.hResource, .Flags = {.DoNotWait = 1}};
    const D3DDDIARG_UNLOCK hurried_done = {.hResource = video.hResource};
    const unsigned asked = video_nowait_locks;
    CHECK(funcs->pfnLock(args->hDevice, &hurried) == S_OK &&
          video_nowait_locks == asked + 1 && hurried.pSurfData == target_backing);
    CHECK(funcs->pfnUnlock(args->hDevice, &hurried_done) == S_OK);
    video_busy_status = D3DERR_WASSTILLDRAWING;
    CHECK(funcs->pfnLock(args->hDevice, &hurried) == D3DERR_WASSTILLDRAWING);
    CHECK(funcs->pfnUnlock(args->hDevice, &hurried_done) == E_INVALIDARG);
    video_busy_status = S_OK;
    CHECK(funcs->pfnDestroyResource(args->hDevice, video.hResource) == S_OK);
    puts("D3D9 DoNotWait: a copy's source locks and the converted-format write back wait; "
         "read-only and plain offscreen surface locks ask not to wait passed");
    CHECK(check_mip_chain(args->hDevice, funcs) == 0);
    CHECK(check_widened_textures(args->hDevice, funcs) == 0);
    CHECK(check_block_textures(args->hDevice, funcs) == 0);
    CHECK(check_queries(args->hDevice, funcs) == 0);
    CHECK(check_timestamps(args->hDevice, funcs) == 0);
    CHECK(funcs->pfnDestroyDevice(args->hDevice) == S_OK);
    alpha_mode = FALSE;
    return 0;
}
#endif

#if OSVGPU_INTERNAL_D3D9_HAL
/* A V3 declaration, both shader object types, constants, and a clipped
 * indexed draw through the exported callbacks. The application frame probes
 * use software vertex processing and cannot verify this vertex DDI path. */
static int check_shader_pair(HANDLE device, const D3DDDI_DEVICEFUNCS *funcs)
{
    const UINT vs_code[] = {
        0xfffe0300, 0x0200001f, 0x80000000, 0x900f0000, /* dcl_position v0 */
        0x0200001f, 0x80000005, 0x900f0001, /* dcl_texcoord v1 */
        0x0200001f, 0x80000000, 0xe00f0000, /* dcl_position o0 */
        0x0200001f, 0x80000005, 0xe0030001, /* dcl_texcoord o1.xy */
        0x03000005, 0xe00f0000, 0x90e40000, 0xa0e40001, /* mul o0,v0,c1 */
        0x03000011, 0xe0030001, 0x90e40001, 0xa0e40001, 0xffff, /* dst o1.xy,v1,c1 */
    };
    const UINT ps_code[] = {
        0xffff0300, 0x0200001f, 0x80000005, 0x90030000, /* dcl_texcoord v0.xy */
        0x0200001f, 0x90000000, 0xa00f0800, /* dcl_2d s0 */
        0x03000042, 0x800f0000, 0x90e40000, 0xa0c60800, /* texld r0,v0,s0.zyxw */
        0x03000005, 0x800f0800, 0x80e40000, 0xa0e40002, 0xffff, /* mul oC0,r0,c2 */
    };
    D3DDDIARG_CREATEVERTEXSHADERFUNC vs = {.Size = sizeof(vs_code)};
    D3DDDIARG_CREATEPIXELSHADER ps = {.CodeSize = sizeof(ps_code)};
    CHECK(funcs->pfnCreateVertexShaderFunc(device, &vs, vs_code) == S_OK);
    CHECK(funcs->pfnCreatePixelShader(device, &ps, ps_code) == S_OK);
    CHECK(funcs->pfnSetVertexShaderFunc(device, vs.ShaderHandle) == S_OK);
    CHECK(funcs->pfnSetPixelShader(device, ps.ShaderHandle) == S_OK);
    const float color[4] = {0, 1, 0, 1}, scale[4] = {1, 1, 1, 1};
    const D3DDDIARG_SETPIXELSHADERCONST tint = {.Register = 2, .Count = 1};
    const D3DDDIARG_SETVERTEXSHADERCONST transform = {.Register = 1, .Count = 1};
    CHECK(funcs->pfnSetPixelShaderConst(device, &tint, color) == S_OK);
    CHECK(funcs->pfnSetVertexShaderConst(device, &transform, scale) == S_OK);
    const D3DDDIVERTEXELEMENT input[] = {
        {0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITION, 0},
        {0, 20, D3DDECLTYPE_FLOAT2, 0, D3DDECLUSAGE_TEXCOORD, 0},
    };
    D3DDDIARG_CREATEVERTEXSHADERDECL decl = {.NumVertexElements = ARRAYSIZE(input)};
    CHECK(funcs->pfnCreateVertexShaderDecl(device, &decl, input) == S_OK);
    CHECK(funcs->pfnSetVertexShaderDecl(device, decl.ShaderHandle) == S_OK);
    const WORD indices[] = {2, 1, 0};
    D3DDDIARG_DRAWINDEXEDPRIMITIVE2 tri = {.PrimitiveType = D3DPT_TRIANGLELIST,
        .NumVertices = 3, .PrimitiveCount = 1};
    CHECK(funcs->pfnDrawIndexedPrimitive2(device, &tri, sizeof(WORD), indices, NULL) == S_OK);
    CHECK(funcs->pfnDeleteVertexShaderDecl(device, decl.ShaderHandle) == S_OK);
    CHECK(funcs->pfnDeleteVertexShaderFunc(device, vs.ShaderHandle) == S_OK);
    CHECK(funcs->pfnDeletePixelShader(device, ps.ShaderHandle) == S_OK);
    return 0;
}

/* One texture stage: which draws sample, and what is refused. Everything is
 * clipped away, so nothing is compiled or submitted. The caller has set a
 * viewport outside the target. */
static int check_texture_stage(HANDLE device, const D3DDDI_DEVICEFUNCS *funcs,
                               HANDLE target, HANDLE plain_decl, HANDLE plain_stream)
{
    CHECK(funcs->pfnSetTexture && funcs->pfnSetTextureStageState);
    const D3DDDI_SURFACEINFO surface = {.Width = 65, .Height = 9};
    D3DDDIARG_CREATERESOURCE texture = {
        .hResource = &runtime_texture, .Pool = D3DDDIPOOL_LOCALVIDMEM,
        .Format = D3DDDIFMT_A8R8G8B8, .pSurfList = &surface, .SurfCount = 1,
        .Flags = {.Texture = 1, .NotLockable = 1},
    };
    CHECK(create_resource(funcs, device, &texture) == S_OK);

    const D3DDDIVERTEXELEMENT elements[] = {
        {0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITIONT, 0},
        {0, 20, D3DDECLTYPE_FLOAT2, 0, D3DDECLUSAGE_TEXCOORD, 0},
        {0, 16, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 0},
    };
    D3DDDIARG_CREATEVERTEXSHADERDECL declaration = {.NumVertexElements = 3};
    CHECK(funcs->pfnCreateVertexShaderDecl(device, &declaration, elements) == S_OK);
    BYTE vertices[84] = {0};
    D3DDDI_SURFACEINFO memory = {
        .Width = sizeof(vertices), .Height = 1, .pSysMem = vertices,
        .SysMemPitch = sizeof(vertices),
    };
    D3DDDIARG_CREATERESOURCE stream = {
        .hResource = &memory, .Pool = D3DDDIPOOL_SYSTEMMEM,
        .Format = D3DDDIFMT_VERTEXDATA, .pSurfList = &memory, .SurfCount = 1,
        .Flags = {.VertexBuffer = 1},
    };
    CHECK(create_resource(funcs, device, &stream) == S_OK);
    D3DDDIARG_SETSTREAMSOURCE source = {.hVertexBuffer = stream.hResource, .Stride = 28};
    CHECK(funcs->pfnSetStreamSource(device, &source) == S_OK);
    CHECK(funcs->pfnSetVertexShaderDecl(device, declaration.ShaderHandle) == S_OK);

    const D3DDDIARG_DRAWPRIMITIVE2 draw = {
        .PrimitiveType = D3DPT_TRIANGLELIST, .PrimitiveCount = 1};
    CHECK(funcs->pfnSetTexture(device, 0, &runtime_context) == E_INVALIDARG);
    CHECK(funcs->pfnSetTexture(device, 0, texture.hResource) == S_OK);
    CHECK(check_shader_pair(device, funcs) == 0);
    CHECK(funcs->pfnSetVertexShaderDecl(device, declaration.ShaderHandle) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK); /* the default stage */
    const struct {
        UINT stage;
        D3DDDITEXTURESTAGESTATETYPE state;
        DWORD value, restored;
        HRESULT result;
    } states[] = {
        {0, D3DDDITSS_COLOROP, D3DTOP_SELECTARG1, D3DTOP_MODULATE, S_OK},
        {0, D3DDDITSS_COLOROP, D3DTOP_SELECTARG2, D3DTOP_MODULATE, S_OK},
        {0, D3DDDITSS_COLOROP, D3DTOP_ADD, D3DTOP_MODULATE, S_OK},
        {0, D3DDDITSS_COLOROP, D3DTOP_DOTPRODUCT3, D3DTOP_MODULATE, S_OK},
        {0, D3DDDITSS_COLOROP, D3DTOP_PREMODULATE, D3DTOP_MODULATE, D3DERR_NOTAVAILABLE},
        {0, D3DDDITSS_COLOROP, D3DTOP_BUMPENVMAP, D3DTOP_MODULATE, D3DERR_NOTAVAILABLE},
        {0, D3DDDITSS_ALPHAOP, D3DTOP_DOTPRODUCT3, D3DTOP_SELECTARG1, D3DERR_NOTAVAILABLE},
        {0, D3DDDITSS_COLORARG1, D3DTA_TEXTURE | D3DTA_COMPLEMENT, D3DTA_TEXTURE, S_OK},
        {0, D3DDDITSS_COLORARG2, D3DTA_TEXTURE, D3DTA_CURRENT, S_OK},
        {0, D3DDDITSS_COLORARG2, D3DTA_TFACTOR, D3DTA_CURRENT, S_OK},
        /* D3DRS_SPECULARENABLE adds the specular colour; naming it is not covered. */
        {0, D3DDDITSS_COLORARG2, D3DTA_SPECULAR, D3DTA_CURRENT, D3DERR_NOTAVAILABLE},
        {0, D3DDDITSS_COLORARG2, D3DTA_TEMP, D3DTA_CURRENT, D3DERR_NOTAVAILABLE},
        {0, D3DDDITSS_COLORARG2, D3DTA_CONSTANT, D3DTA_CURRENT, D3DERR_NOTAVAILABLE},
        {0, D3DDDITSS_ALPHAOP, D3DTOP_MODULATE, D3DTOP_SELECTARG1, S_OK},
        {0, D3DDDITSS_ALPHAOP, D3DTOP_DISABLE, D3DTOP_SELECTARG1, S_OK},
        {0, D3DDDITSS_MINFILTER, D3DTEXF_LINEAR, D3DTEXF_POINT, S_OK},
        {0, D3DDDITSS_MAGFILTER, D3DTEXF_ANISOTROPIC, D3DTEXF_POINT, D3DERR_NOTAVAILABLE},
        {0, D3DDDITSS_ADDRESSU, D3DTADDRESS_MIRROR, D3DTADDRESS_WRAP, S_OK},
        {0, D3DDDITSS_ADDRESSV, D3DTADDRESS_BORDER, D3DTADDRESS_WRAP, D3DERR_NOTAVAILABLE},
        {0, D3DDDITSS_TEXCOORDINDEX, 1, 0, D3DERR_NOTAVAILABLE},
        {0, D3DDDITSS_TEXTURETRANSFORMFLAGS, D3DTTFF_COUNT2, 0, D3DERR_NOTAVAILABLE},
        {1, D3DDDITSS_COLOROP, D3DTOP_MODULATE, D3DTOP_DISABLE,
         S_OK},
    };
    for (UINT i = 0; i < sizeof(states) / sizeof(states[0]); ++i) {
        D3DDDIARG_TEXTURESTAGESTATE state = {states[i].stage, states[i].state,
                                             states[i].value};
        CHECK(funcs->pfnSetTextureStageState(device, &state) == S_OK);
        if (funcs->pfnDrawPrimitive2(device, &draw) != states[i].result) {
            fprintf(stderr, "texture stage case %u\n", i);
            return 1;
        }
        state.Value = states[i].restored;
        CHECK(funcs->pfnSetTextureStageState(device, &state) == S_OK);
    }
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    /* Only level 0 is sampled. A texture of one level has nothing else to ask
     * for; a chain may neither filter between its levels nor name a smaller one
     * as the largest used. */
    D3DDDIARG_TEXTURESTAGESTATE largest = {0, D3DDDITSS_MAXMIPLEVEL, 3};
    CHECK(funcs->pfnSetTextureStageState(device, &largest) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    const D3DDDI_SURFACEINFO chain_surfaces[3] = {
        {.Width = 65, .Height = 9}, {.Width = 32, .Height = 4}, {.Width = 16, .Height = 2}};
    CHECK(funcs->pfnDestroyResource(device, texture.hResource) == S_OK);
    D3DDDIARG_CREATERESOURCE chained = texture;
    chained.hResource = &runtime_texture;
    chained.pSurfList = chain_surfaces;
    chained.SurfCount = chained.MipLevels = 3;
    CHECK(create_resource(funcs, device, &chained) == S_OK);
    CHECK(funcs->pfnSetTexture(device, 0, chained.hResource) == S_OK);
    for (UINT level = 0; level <= 3; ++level) {
        largest.Value = level;
        CHECK(funcs->pfnSetTextureStageState(device, &largest) == S_OK);
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) ==
              (level ? D3DERR_NOTAVAILABLE : S_OK));
    }
    /* A stage that samples nothing does not care. */
    D3DDDIARG_TEXTURESTAGESTATE unsampled = {0, D3DDDITSS_COLOROP, D3DTOP_DISABLE};
    CHECK(funcs->pfnSetTextureStageState(device, &unsampled) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    unsampled.Value = D3DTOP_MODULATE;
    CHECK(funcs->pfnSetTextureStageState(device, &unsampled) == S_OK);
    largest.Value = 0;
    CHECK(funcs->pfnSetTextureStageState(device, &largest) == S_OK);
    D3DDDIARG_TEXTURESTAGESTATE between = {0, D3DDDITSS_MIPFILTER, D3DTEXF_POINT};
    CHECK(funcs->pfnSetTextureStageState(device, &between) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == D3DERR_NOTAVAILABLE);
    between.Value = D3DTEXF_NONE;
    CHECK(funcs->pfnSetTextureStageState(device, &between) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(funcs->pfnDestroyResource(device, chained.hResource) == S_OK);
    texture.hResource = &runtime_texture;
    CHECK(create_resource(funcs, device, &texture) == S_OK);
    CHECK(funcs->pfnSetTexture(device, 0, texture.hResource) == S_OK);
    /* A combiner that reads no texture samples none, so the sampler states do
     * not matter to it. */
    D3DDDIARG_TEXTURESTAGESTATE only_factor[] = {
        {0, D3DDDITSS_COLOROP, D3DTOP_SELECTARG1},
        {0, D3DDDITSS_COLORARG1, D3DTA_TFACTOR},
        {0, D3DDDITSS_ALPHAARG1, D3DTA_DIFFUSE},
        {0, D3DDDITSS_MAGFILTER, D3DTEXF_ANISOTROPIC},
    };
    for (UINT i = 0; i < sizeof(only_factor) / sizeof(only_factor[0]); ++i)
        CHECK(funcs->pfnSetTextureStageState(device, &only_factor[i]) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    only_factor[2].Value = D3DTA_TEXTURE; /* its alpha is sampled again */
    CHECK(funcs->pfnSetTextureStageState(device, &only_factor[2]) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == D3DERR_NOTAVAILABLE);
    only_factor[0].Value = D3DTOP_MODULATE;
    only_factor[1].Value = D3DTA_TEXTURE;
    only_factor[2].Value = D3DTA_TEXTURE;
    only_factor[3].Value = D3DTEXF_POINT;
    for (UINT i = 0; i < sizeof(only_factor) / sizeof(only_factor[0]); ++i)
        CHECK(funcs->pfnSetTextureStageState(device, &only_factor[i]) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    /* A textured line is refused. */
    const D3DDDIARG_DRAWPRIMITIVE2 line = {.PrimitiveType = D3DPT_LINELIST,
                                           .PrimitiveCount = 1};
    CHECK(funcs->pfnDrawPrimitive2(device, &line) == D3DERR_NOTAVAILABLE);
    /* Sampling the surface that is drawn into is refused. */
    CHECK(funcs->pfnSetTexture(device, 0, target) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == D3DERR_NOTAVAILABLE);
    CHECK(funcs->pfnSetTexture(device, 0, texture.hResource) == S_OK);

    /* Without a texture coordinate only a stage that samples nothing draws. */
    source = (D3DDDIARG_SETSTREAMSOURCE){.hVertexBuffer = plain_stream, .Stride = 20};
    CHECK(funcs->pfnSetStreamSource(device, &source) == S_OK);
    CHECK(funcs->pfnSetVertexShaderDecl(device, plain_decl) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == D3DERR_NOTAVAILABLE);
    D3DDDIARG_TEXTURESTAGESTATE disabled = {0, D3DDDITSS_COLOROP, D3DTOP_DISABLE};
    CHECK(funcs->pfnSetTextureStageState(device, &disabled) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    disabled.Value = D3DTOP_MODULATE;
    CHECK(funcs->pfnSetTextureStageState(device, &disabled) == S_OK);
    /* What d3d9.dll declares for untextured vertices it transformed: a diffuse
     * colour and a one-float coordinate set that no draw reads. A second colour
     * is skipped only while specular is off. A one-float set cannot be sampled. */
    const D3DDDIVERTEXELEMENT transformed[] = {
        {0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITIONT, 0},
        {0, 16, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 0},
        {0, 20, D3DDECLTYPE_FLOAT1, 0, D3DDECLUSAGE_TEXCOORD, 0},
        {0, 24, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 1},
    };
    D3DDDIARG_CREATEVERTEXSHADERDECL runtime_decl = {.NumVertexElements = 4};
    CHECK(funcs->pfnCreateVertexShaderDecl(device, &runtime_decl, transformed) == S_OK);
    CHECK(funcs->pfnSetVertexShaderDecl(device, runtime_decl.ShaderHandle) == S_OK);
    source = (D3DDDIARG_SETSTREAMSOURCE){.hVertexBuffer = stream.hResource, .Stride = 28};
    CHECK(funcs->pfnSetStreamSource(device, &source) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == D3DERR_NOTAVAILABLE); /* sampling */
    disabled.Value = D3DTOP_DISABLE;
    CHECK(funcs->pfnSetTextureStageState(device, &disabled) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    D3DDDIARG_RENDERSTATE specular = {.State = D3DDDIRS_SPECULARENABLE, .Value = 1};
    CHECK(funcs->pfnSetRenderState(device, &specular) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK); /* the colour is read */
    specular.Value = 0;
    CHECK(funcs->pfnSetRenderState(device, &specular) == S_OK);
    disabled.Value = D3DTOP_MODULATE;
    CHECK(funcs->pfnSetTextureStageState(device, &disabled) == S_OK);
    CHECK(funcs->pfnDeleteVertexShaderDecl(device, runtime_decl.ShaderHandle) == S_OK);
    source = (D3DDDIARG_SETSTREAMSOURCE){.hVertexBuffer = plain_stream, .Stride = 20};
    CHECK(funcs->pfnSetStreamSource(device, &source) == S_OK);
    CHECK(funcs->pfnSetVertexShaderDecl(device, plain_decl) == S_OK);

    /* Destroying the bound texture unbinds it. */
    CHECK(funcs->pfnDestroyResource(device, texture.hResource) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);

    /* DrawPrimitiveUP's vertices stay in application memory. */
    CHECK(funcs->pfnSetStreamSourceUm);
    const D3DDDIARG_SETSTREAMSOURCEUM second = {.Stream = 1, .Stride = 28};
    CHECK(funcs->pfnSetStreamSourceUm(device, &second, vertices) == S_OK);
    CHECK(funcs->pfnSetStreamSourceUm(device, &second, NULL) == S_OK);
    const D3DDDIARG_SETSTREAMSOURCEUM user = {.Stride = 28};
    CHECK(funcs->pfnSetStreamSourceUm(device, &user, vertices) == S_OK);
    CHECK(funcs->pfnSetVertexShaderDecl(device, declaration.ShaderHandle) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    const D3DDDIARG_DRAWPRIMITIVE numbered = {.PrimitiveType = D3DPT_TRIANGLELIST,
        .PrimitiveCount = 1};
    CHECK(funcs->pfnDrawPrimitive && funcs->pfnDrawPrimitive(device, &numbered, NULL) == S_OK);
    /* A fan of one triangle names three vertices; of two, a fourth. */
    D3DDDIARG_DRAWPRIMITIVE2 fan = {.PrimitiveType = D3DPT_TRIANGLEFAN, .PrimitiveCount = 1};
    source = (D3DDDIARG_SETSTREAMSOURCE){.hVertexBuffer = stream.hResource, .Stride = 28};
    CHECK(funcs->pfnSetStreamSource(device, &source) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &fan) == S_OK);
    fan.PrimitiveCount = 2;
    CHECK(funcs->pfnDrawPrimitive2(device, &fan) == E_INVALIDARG);
    CHECK(funcs->pfnSetStreamSourceUm(device, &user, vertices) == S_OK);
    /* In a vertex buffer of three, a first vertex of one runs past the end. */
    source = (D3DDDIARG_SETSTREAMSOURCE){.hVertexBuffer = stream.hResource, .Stride = 28};
    CHECK(funcs->pfnSetStreamSource(device, &source) == S_OK);
    CHECK(funcs->pfnDrawPrimitive(device, &numbered, NULL) == S_OK);
    const D3DDDIARG_DRAWPRIMITIVE past = {.PrimitiveType = D3DPT_TRIANGLELIST,
        .VStart = 1, .PrimitiveCount = 1};
    CHECK(funcs->pfnDrawPrimitive(device, &past, NULL) == E_INVALIDARG);
    CHECK(funcs->pfnSetStreamSourceUm(device, &user, vertices) == S_OK);
    CHECK(funcs->pfnSetStreamSourceUm(device, &user, NULL) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == E_INVALIDARG); /* no stream left */

    CHECK(funcs->pfnDeleteVertexShaderDecl(device, declaration.ShaderHandle) == S_OK);
    CHECK(funcs->pfnDestroyResource(device, stream.hResource) == S_OK);
    return 0;
}
#endif

static int check_render_target(HANDLE device, const D3DDDI_DEVICEFUNCS *funcs, HANDLE cpu_resource)
{
    const D3DDDI_SURFACEINFO surface = {.Width = 65, .Height = 9};
    D3DDDIARG_CREATERESOURCE target = {
        .hResource = &runtime_target, .Pool = D3DDDIPOOL_VIDEOMEMORY,
        .Format = D3DDDIFMT_X8R8G8B8, .pSurfList = &surface, .SurfCount = 1,
        .Flags.RenderTarget = 1,
        .Flags.NotLockable = 1,
    };
    target.Flags.NotLockable = 0;
    CHECK(create_resource(funcs, device, &target) == D3DERR_NOTAVAILABLE);
    CHECK(target.hResource == &runtime_target && allocations == 0);
    target.Flags.NotLockable = 1;
    allocate_status = E_OUTOFMEMORY;
    CHECK(create_resource(funcs, device, &target) == E_OUTOFMEMORY);
    CHECK(target.hResource == &runtime_target && allocations == 1 && deallocations == 0);
    CHECK(target_backing && !backing_committed());
    allocate_status = S_OK;
    omit_allocation = TRUE;
    CHECK(create_resource(funcs, device, &target) == E_FAIL);
    CHECK(target.hResource == &runtime_target && allocations == 2 && deallocations == 1);
    CHECK(!backing_committed());

    deallocate_status = E_ACCESSDENIED;
    CHECK(create_resource(funcs, device, &target) == E_FAIL);
    CHECK(target.hResource == &runtime_target && allocations == 3 && deallocations == 2);
    CHECK(backing_committed());
    failed_target_backing = target_backing;
    deallocate_status = S_OK;

    omit_allocation = FALSE;
    CHECK(create_resource(funcs, device, &target) == S_OK);
    CHECK(target.hResource != &runtime_target && allocations == 4 && backing_committed());
    D3DDDIARG_SETRENDERTARGET bind = {.hRenderTarget = target.hResource};
    D3DDDIARG_CLEAR clear = {.Flags = D3DCLEAR_TARGET, .FillColor = 0x341278e4};
    const RECT whole = {0, 0, 65, 9};
    const RECT partial = {0, 0, 64, 9};
#if OSVGPU_INTERNAL_D3D9_HAL
    const D3DDDIARG_SETRENDERTARGET unbind = {0};
    CHECK(funcs->pfnSetRenderTarget(device, &unbind) == S_OK);
#endif
    CHECK(funcs->pfnClear(device, &clear, 0, NULL) == E_INVALIDARG);
    CHECK(funcs->pfnSetRenderTarget(device, &bind) == S_OK);
    bind.SubResourceIndex = 1;
    CHECK(funcs->pfnSetRenderTarget(device, &bind) == E_INVALIDARG);
    bind.SubResourceIndex = 0;
    bind.RenderTargetIndex = 1;
    CHECK(funcs->pfnSetRenderTarget(device, &bind) == E_INVALIDARG);
    bind.RenderTargetIndex = 0;
    bind.hRenderTarget = cpu_resource;
    CHECK(funcs->pfnSetRenderTarget(device, &bind) == E_INVALIDARG);
    bind.hRenderTarget = &runtime_target;
    CHECK(funcs->pfnSetRenderTarget(device, &bind) == E_INVALIDARG);
    CHECK(funcs->pfnClear(device, NULL, 0, NULL) == E_INVALIDARG);
    CHECK(funcs->pfnClear(device, &clear, 1, NULL) == E_INVALIDARG);
    CHECK(funcs->pfnClear(device, &clear, 1, &partial) == D3DERR_NOTAVAILABLE);
    clear.Flags |= D3DCLEAR_ZBUFFER;
    CHECK(funcs->pfnClear(device, &clear, 0, NULL) == D3DERR_NOTAVAILABLE);
    clear.Flags = D3DCLEAR_TARGET;
    CHECK(renders == 0);
    render_status = E_ACCESSDENIED;
    CHECK(funcs->pfnClear(device, &clear, 0, NULL) == E_ACCESSDENIED && renders == 1);
    render_status = S_OK;
    CHECK(funcs->pfnClear(device, &clear, 1, &whole) == S_OK && renders == 2);
    CHECK(funcs->pfnClear(device, &clear, 0, NULL) == S_OK && renders == 3);
    bind.hRenderTarget = NULL;
    CHECK(funcs->pfnSetRenderTarget(device, &bind) == S_OK);
    CHECK(funcs->pfnClear(device, &clear, 0, NULL) == E_INVALIDARG && renders == 3);
    D3DDDIARG_COLORFILL fill = {
        .hResource = target.hResource, .DstRect = {0, 0, 65, 9}, .Color = 0x341278e4,
    };
    CHECK(funcs->pfnColorFill(device, NULL) == E_INVALIDARG);
    fill.DstRect.right = 64;
    fill.DstRect.left = -1;
    CHECK(funcs->pfnColorFill(device, &fill) == E_INVALIDARG && renders == 3);
    fill.DstRect.left = 64;
    CHECK(funcs->pfnColorFill(device, &fill) == E_INVALIDARG && renders == 3);
    fill.DstRect.left = 0;
    fill.DstRect.bottom = 10;
    CHECK(funcs->pfnColorFill(device, &fill) == E_INVALIDARG && renders == 3);
    fill.DstRect.bottom = 9;
    render_status = E_ACCESSDENIED;
    CHECK(funcs->pfnColorFill(device, &fill) == E_ACCESSDENIED && renders == 4);
    render_status = S_OK;
    CHECK(funcs->pfnColorFill(device, &fill) == S_OK && renders == 5);
    fill.DstRect.right = 66;
    CHECK(funcs->pfnColorFill(device, &fill) == E_INVALIDARG && renders == 5);
    fill.DstRect.right = 65;
    fill.SubResourceIndex = 1;
    CHECK(funcs->pfnColorFill(device, &fill) == D3DERR_NOTAVAILABLE && renders == 5);
    fill.SubResourceIndex = 0;
    CHECK(funcs->pfnColorFill(device, &fill) == S_OK && renders == 6);
    CHECK(funcs->pfnClear(device, &clear, 0, NULL) == E_INVALIDARG && renders == 6);
    bind.hRenderTarget = target.hResource;
    CHECK(funcs->pfnSetRenderTarget(device, &bind) == S_OK);
    D3DDDIARG_LOCK lock = {.hResource = target.hResource};
    CHECK(funcs->pfnLock(device, &lock) == D3DERR_NOTAVAILABLE && !lock.pSurfData);
#if !OSVGPU_INTERNAL_D3D9_HAL /* The HAL copies between video surfaces. */
    D3DDDIARG_BLT blt = {
        .hSrcResource = target.hResource, .hDstResource = target.hResource,
        .SrcRect = {0, 0, 1, 1}, .DstRect = {0, 0, 1, 1},
    };
    CHECK(funcs->pfnBlt(device, &blt) == D3DERR_NOTAVAILABLE);
#endif
    deallocate_status = E_ACCESSDENIED;
    CHECK(funcs->pfnDestroyResource(device, target.hResource) == E_ACCESSDENIED);
    CHECK(deallocations == 2 && synchronous_deallocations == 1 && backing_committed());
    deallocate_status = S_OK;
    CHECK(funcs->pfnClear(device, &clear, 0, NULL) == S_OK && renders == 7);
    short_replacement = TRUE;
    CHECK(funcs->pfnClear(device, &clear, 0, NULL) == S_OK && renders == 8);
    CHECK(funcs->pfnClear(device, &clear, 0, NULL) == D3DERR_NOTAVAILABLE && renders == 8);
    CHECK(funcs->pfnDestroyResource(device, target.hResource) == S_OK);
    CHECK(funcs->pfnClear(device, &clear, 0, NULL) == E_INVALIDARG && renders == 8);
    CHECK(funcs->pfnSetRenderTarget(device, &bind) == E_INVALIDARG);
    CHECK(funcs->pfnDestroyResource(device, target.hResource) == E_INVALIDARG);
    CHECK(deallocations == 2 && synchronous_deallocations == 2 && !backing_committed());

#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WIN8
    D3DDDIARG_CREATERESOURCE2 live = {
        .hResource = &runtime_target, .Pool = D3DDDIPOOL_VIDEOMEMORY,
        .Format = D3DDDIFMT_X8R8G8B8, .pSurfList = &surface, .SurfCount = 1,
        .Flags.RenderTarget = 1,
        .Flags.NotLockable = 1,
    };
    CHECK(funcs->pfnCreateResource2(device, &live) == S_OK && live.hResource != &runtime_target);
#else
    target.hResource = &runtime_target;
    CHECK(create_resource(funcs, device, &target) == S_OK);
#endif
    CHECK(allocations == 5 && backing_committed());
    return 0;
}

#if OSVGPU_INTERNAL_D3D9_HAL && D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WIN8
/* The flip chain's back buffer (card #210), with callbacks of its own. */
static int runtime_flip;
static unsigned flip_allocations, flip_frees, flip_waited_frees;
static HRESULT flip_allocate_status;
static BOOL flip_omit_allocation;

static HRESULT APIENTRY flip_allocate(HANDLE device, D3DDDICB_ALLOCATE *args)
{
#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WIN7
    D3DDDI_ALLOCATIONINFO2 *info = args->pAllocationInfo2;
#else
    D3DDDI_ALLOCATIONINFO *info = args->pAllocationInfo;
#endif
    ++flip_allocations;
    if (device != &runtime_device || args->hResource != &runtime_flip ||
        args->NumAllocations != 1 || !info || info->pSystemMem || !info->pPrivateDriverData ||
        info->PrivateDriverDataSize != sizeof(osvgpu_umd_resource_desc))
        return E_UNEXPECTED;
    /* What the miniport needs to back it with VidMm's pages, and an opener to
     * read it: the plain linear description with no address. */
    const osvgpu_umd_resource_desc *desc = info->pPrivateDriverData;
    if (desc->magic != OSVGPU_UMD_RESOURCE_MAGIC ||
        desc->version != OSVGPU_UMD_RESOURCE_VERSION || desc->size != sizeof(*desc) ||
        desc->flags || desc->format != OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM ||
        desc->width != 65 || desc->height != 9 || desc->pitch != 512 ||
        desc->allocation_bytes != 8192 || desc->user_address || desc->gpu_virtual_address ||
        desc->shared_format)
        return E_UNEXPECTED;
    if (FAILED(flip_allocate_status))
        return flip_allocate_status;
    args->hKMResource = 1;
    if (!flip_omit_allocation)
        info->hAllocation = 2;
    return S_OK;
}

static HRESULT APIENTRY flip_deallocate(HANDLE device, const D3DDDICB_DEALLOCATE *args)
{
    if (device != &runtime_device || args->hResource != &runtime_flip || args->NumAllocations ||
        args->HandleList)
        return E_UNEXPECTED;
    ++flip_frees;
    return S_OK;
}

static HRESULT APIENTRY flip_deallocate2(HANDLE device, const D3DDDICB_DEALLOCATE2 *args)
{
    if (device != &runtime_device || args->hResource != &runtime_flip || args->NumAllocations ||
        args->HandleList || !args->Flags.SynchronousDestroy)
        return E_UNEXPECTED;
    ++flip_waited_frees;
    return S_OK;
}

/* Presents of that buffer (card #269): its lock, which waits for the drawing,
 * and the present callback. */
static unsigned flip_locks, flip_unlocks, flip_presents, flip_waits_seen;
static HRESULT flip_lock_status, flip_present_status;
static BYTE flip_pages[8192];

static HRESULT APIENTRY flip_lock(HANDLE device, D3DDDICB_LOCK *args)
{
    if (device != &runtime_device || args->hAllocation != 2 || !args->Flags.LockEntire ||
        !args->Flags.ReadOnly || args->Flags.DonotWait || args->Flags.Discard)
        return E_UNEXPECTED;
    if (FAILED(flip_lock_status))
        return flip_lock_status;
    ++flip_locks;
    args->pData = flip_pages;
    return S_OK;
}

static HRESULT APIENTRY flip_unlock(HANDLE device, const D3DDDICB_UNLOCK *args)
{
    if (device != &runtime_device || args->NumAllocations != 1 || !args->phAllocations ||
        args->phAllocations[0] != 2)
        return E_UNEXPECTED;
    ++flip_unlocks;
    return S_OK;
}

static HRESULT APIENTRY flip_present(HANDLE device, D3DDDICB_PRESENT *args)
{
    ++flip_presents;
    /* The buffer alone, no destination, and only after a lock of it came back. */
    if (device != &runtime_device || args->hContext != &runtime_context ||
        args->hSrcAllocation != 2 || args->hDstAllocation || args->BroadcastContextCount)
        unexpected_callback = TRUE;
    flip_waits_seen += flip_locks == flip_unlocks && flip_unlocks == flip_presents;
    return flip_present_status;
}

static int check_flip_back_buffer(D3DDDI_ADAPTERFUNCS *adapter, HANDLE adapter_handle,
    D3DDDIARG_CREATEDEVICE *args, D3DDDI_DEVICECALLBACKS *callbacks, D3DDDI_DEVICEFUNCS *funcs)
{
    const D3DDDI_SURFACEINFO surfaces[2] = {{.Width = 65, .Height = 9},
                                            {.Width = 32, .Height = 4}};
    const D3DDDIARG_CLEAR clear = {.Flags = D3DCLEAR_TARGET, .FillColor = 0x341278e4};
    const D3DDDIARG_CREATERESOURCE2 seen = {
        .Format = D3DDDIFMT_X8R8G8B8, .Pool = D3DDDIPOOL_LOCALVIDMEM,
        .pSurfList = surfaces, .SurfCount = 1, .hResource = &runtime_flip,
        .Flags = {.RenderTarget = 1, .NotLockable = 1, .SharedResource = 1, .Texture = 1},
        .Flags2 = {.Value = 0x8},
    };
    /* The words card #169 read on a guest. */
    CHECK(seen.Flags.Value == 0x00010881u);
    const D3DDDI_DEVICECALLBACKS kept = *callbacks;
    callbacks->pfnAllocateCb = flip_allocate;
    callbacks->pfnDeallocateCb = flip_deallocate;
    callbacks->pfnDeallocate2Cb = flip_deallocate2;
    callbacks->pfnLockCb = flip_lock;
    callbacks->pfnUnlockCb = flip_unlock;
    callbacks->pfnPresentCb = flip_present;
    render_status = allocate_status = deallocate_status = S_OK;
    omit_allocation = alpha_mode = FALSE;
    initial_command_size = sizeof(commands[0]);
    initial_list_size = 1;
    omit_command_buffer = omit_allocation_list = zero_next_command = zero_next_list = FALSE;
    short_replacement = FALSE;
    buffer_index = 0;
    args->hDevice = &runtime_device;
    CHECK(adapter->pfnCreateDevice(adapter_handle, args) == S_OK);

    /* Anything but the seen request stays refused, before an allocation. */
    for (unsigned i = 0; i < 8; ++i) {
        D3DDDIARG_CREATERESOURCE2 other = seen;
        if (i == 0) other.Flags2.Value = 0x4;
        if (i == 1) other.Flags2.Value = 0xc;
        if (i == 2) other.Flags2.Value = 0; /* Shared without displayable. */
        if (i == 3) other.Flags.SharedResource = 0;
        if (i == 4) other.Flags.Dynamic = 1;
        if (i == 5) other.SurfCount = 2;
        if (i == 6) other.MultisampleType = D3DDDIMULTISAMPLE_4_SAMPLES;
        if (i == 7) other.Format = D3DDDIFMT_R5G6B5;
        CHECK(funcs->pfnCreateResource2(args->hDevice, &other) == D3DERR_NOTAVAILABLE);
        CHECK(other.hResource == &runtime_flip && !flip_allocations);
    }

    /* A failed allocation leaves nothing; one without a handle is given back,
     * although the driver has no pages for it. */
    D3DDDIARG_CREATERESOURCE2 buffer = seen;
    flip_allocate_status = E_OUTOFMEMORY;
    CHECK(funcs->pfnCreateResource2(args->hDevice, &buffer) == E_OUTOFMEMORY);
    CHECK(flip_allocations == 1 && !flip_frees && !flip_waited_frees);
    flip_allocate_status = S_OK;
    flip_omit_allocation = TRUE;
    CHECK(funcs->pfnCreateResource2(args->hDevice, &buffer) == E_FAIL);
    CHECK(flip_allocations == 2 && flip_frees == 1 && !flip_waited_frees);
    flip_omit_allocation = FALSE;

    /* Never submitted: a plain deallocation, once. */
    CHECK(funcs->pfnCreateResource2(args->hDevice, &buffer) == S_OK &&
          buffer.hResource != &runtime_flip);
    CHECK(funcs->pfnDestroyResource(args->hDevice, buffer.hResource) == S_OK);
    CHECK(flip_frees == 2 && !flip_waited_frees);
    CHECK(funcs->pfnDestroyResource(args->hDevice, buffer.hResource) == E_INVALIDARG);

    /* Drawn into: destroyed synchronously. */
    buffer = seen;
    CHECK(funcs->pfnCreateResource2(args->hDevice, &buffer) == S_OK);
    D3DDDIARG_SETRENDERTARGET bind = {.hRenderTarget = buffer.hResource};
    CHECK(funcs->pfnSetRenderTarget(args->hDevice, &bind) == S_OK);
    const unsigned before = renders;
    CHECK(funcs->pfnClear(args->hDevice, &clear, 0, NULL) == S_OK && renders == before + 1);

    /* A FLIPEX present names no destination: wait for the drawing, then give
     * the kernel the buffer alone. */
    D3DDDIARG_PRESENTSURFACE from = {.hResource = buffer.hResource};
    D3DDDIARG_PRESENT1 flipped = {.phSrcResources = &from, .SrcResources = 1, .Flags.Blt = 1};
    CHECK(funcs->pfnPresent1(args->hDevice, &flipped) == S_OK);
    CHECK(flip_locks == 1 && flip_unlocks == 1 && flip_presents == 1 && flip_waits_seen == 1);
    flip_present_status = E_ACCESSDENIED;
    CHECK(funcs->pfnPresent1(args->hDevice, &flipped) == E_ACCESSDENIED);
    CHECK(flip_presents == 2 && flip_waits_seen == 2);
    flip_present_status = S_OK;
    /* A wait that fails presents nothing. */
    flip_lock_status = E_OUTOFMEMORY;
    CHECK(funcs->pfnPresent1(args->hDevice, &flipped) == E_OUTOFMEMORY && flip_presents == 2);
    flip_lock_status = S_OK;
    for (unsigned i = 0; i < 4; ++i) {
        D3DDDIARG_PRESENT1 other = flipped;
        D3DDDIARG_PRESENTSURFACE level = from;
        if (i == 0) { other.Flags.Value = 0; other.Flags.Flip = 1; }
        if (i == 1) other.SrcResources = 2;
        if (i == 2) { level.SubResourceIndex = 1; other.phSrcResources = &level; }
        if (i == 3) other.DstSubResourceIndex = 1;
        CHECK(funcs->pfnPresent1(args->hDevice, &other) == D3DERR_NOTAVAILABLE);
    }
    CHECK(flip_locks == 2 && flip_unlocks == 2 && flip_presents == 2 && !unexpected_callback);

    CHECK(funcs->pfnDestroyResource(args->hDevice, buffer.hResource) == S_OK);
    CHECK(flip_frees == 2 && flip_waited_frees == 1);

    /* Left to DestroyDevice. */
    buffer = seen;
    buffer.Format = D3DDDIFMT_A8R8G8B8;
    CHECK(funcs->pfnCreateResource2(args->hDevice, &buffer) == S_OK);
    CHECK(funcs->pfnDestroyDevice(args->hDevice) == S_OK);
    CHECK(flip_allocations == 5 && flip_frees == 3 && flip_waited_frees == 1);
    *callbacks = kept;
    return 0;
}
#endif

/* What happens to the pages of a render target, by whether a submission named it
 * and whether the runtime offers the synchronous destroy. */
static int check_destroy_after_submission(D3DDDI_ADAPTERFUNCS *adapter, HANDLE adapter_handle,
    D3DDDIARG_CREATEDEVICE *args, D3DDDI_DEVICECALLBACKS *callbacks, D3DDDI_DEVICEFUNCS *funcs)
{
    const D3DDDI_SURFACEINFO surface = {.Width = 65, .Height = 9};
    const D3DDDIARG_CLEAR clear = {.Flags = D3DCLEAR_TARGET, .FillColor = 0x341278e4};
    /* 0: never submitted; 1: submitted; 2: submitted, the submission failed;
     * 3: partial colour fill; 4: submitted, no synchronous destroy offered;
     * 5: submitted, left to DestroyDevice. */
    for (unsigned i = 0; i < 6; ++i) {
        callbacks->pfnDeallocate2Cb = i == 4 ? NULL : deallocate_synchronously;
        render_status = allocate_status = deallocate_status = S_OK;
        omit_allocation = alpha_mode = FALSE;
        initial_command_size = sizeof(commands[0]);
        initial_list_size = 1;
        omit_command_buffer = omit_allocation_list = zero_next_command = zero_next_list = FALSE;
        short_replacement = FALSE;
        buffer_index = 0;
        args->hDevice = &runtime_device;
        CHECK(adapter->pfnCreateDevice(adapter_handle, args) == S_OK);
        D3DDDIARG_CREATERESOURCE target = {
            .hResource = &runtime_target, .Pool = D3DDDIPOOL_VIDEOMEMORY,
            .Format = D3DDDIFMT_X8R8G8B8, .pSurfList = &surface, .SurfCount = 1,
            .Flags = {.RenderTarget = 1, .NotLockable = 1},
        };
        CHECK(create_resource(funcs, args->hDevice, &target) == S_OK);
        D3DDDIARG_SETRENDERTARGET bind = {.hRenderTarget = target.hResource};
        CHECK(funcs->pfnSetRenderTarget(args->hDevice, &bind) == S_OK);
        const void *pages = target_backing;
        if (i == 2) {
            render_status = E_ACCESSDENIED;
            CHECK(funcs->pfnClear(args->hDevice, &clear, 0, NULL) == E_ACCESSDENIED);
            render_status = S_OK;
        } else if (i == 3) {
            /* The mock accepts one rectangle: the whole width but one column. */
            D3DDDIARG_COLORFILL fill = {
                .hResource = target.hResource, .DstRect = {0, 0, 64, 9}, .Color = 0x341278e4,
            };
            const unsigned before = renders;
            CHECK(funcs->pfnColorFill(args->hDevice, &fill) == S_OK && renders == before + 1);
        } else if (i) {
            CHECK(funcs->pfnClear(args->hDevice, &clear, 0, NULL) == S_OK);
        }
        const unsigned plain = deallocations, synchronous = synchronous_deallocations;
        if (i == 5)
            CHECK(funcs->pfnDestroyDevice(args->hDevice) == S_OK);
        else
            CHECK(funcs->pfnDestroyResource(args->hDevice, target.hResource) == S_OK);
        const BOOL waited = i != 0 && i != 4;
        CHECK(deallocations == plain + !waited);
        CHECK(synchronous_deallocations == synchronous + waited);
        if (i == 4) {
            /* No way to know when the work is done: the pages stay. */
            CHECK(address_committed(pages));
            CHECK(VirtualFree((void *)pages, 0, MEM_RELEASE));
        } else {
            CHECK(!address_committed(pages));
        }
        if (i != 5)
            CHECK(funcs->pfnDestroyDevice(args->hDevice) == S_OK);
        CHECK(!unexpected_callback);
    }
    return 0;
}

#if OSVGPU_INTERNAL_D3D9_HAL
static unsigned presents;
static D3DKMT_HANDLE presented_source, presented_destination;
static HRESULT present_status;

static HRESULT APIENTRY present_surface(HANDLE device, D3DDDICB_PRESENT *args)
{
    ++presents;
    if (device != &runtime_device || args->hContext != &runtime_context ||
        args->BroadcastContextCount)
        unexpected_callback = TRUE;
    presented_source = args->hSrcAllocation;
    presented_destination = args->hDstAllocation;
    return present_status;
}

/* A windowed Present: the runtime opens DWM's redirection surface (the
 * miniport's standard allocation) and presents the back buffer to it. */
static int check_window_present(HANDLE device, D3DDDI_DEVICEFUNCS *funcs, HANDLE back_buffer)
{
    const osvgpu_umd_standard_desc good = {
        .magic = OSVGPU_WDDM_STANDARD_MAGIC, .version = OSVGPU_WDDM_PRIMARY_VERSION,
        .size = sizeof(good), .width = 65, .height = 9, .pitch = 512,
        .format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM, .allocation_bytes = 8192,
    };
    osvgpu_umd_standard_desc desc = good;
#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM2_0
    D3DDDI_OPENALLOCATIONINFO2 info = {
#else
    D3DDDI_OPENALLOCATIONINFO info = {
#endif
        .hAllocation = 9, .pPrivateDriverData = &desc, .PrivateDriverDataSize = sizeof(desc),
    };
    int runtime_surface;
    D3DDDIARG_OPENRESOURCE open = {.NumAllocations = 1, .hResource = &runtime_surface};
#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM2_0
    open.pOpenAllocationInfo2 = &info;
#else
    open.pOpenAllocationInfo = &info;
#endif
    CHECK(funcs->pfnOpenResource(device, NULL) == E_INVALIDARG);
    open.NumAllocations = 2;
    CHECK(funcs->pfnOpenResource(device, &open) == D3DERR_NOTAVAILABLE);
    open.NumAllocations = 1;
    for (unsigned i = 0; i < 6; ++i) {
        desc = good;
        info.PrivateDriverDataSize = i == 0 ? sizeof(osvgpu_umd_resource_desc) : sizeof(desc);
        if (i == 1) desc.magic = OSVGPU_WDDM_PRIMARY_MAGIC;
        if (i == 2) desc.format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
        if (i == 3) desc.pitch = 256;
        if (i == 4) desc.allocation_bytes = 4096;
        if (i == 5) desc.width = 0;
        CHECK(funcs->pfnOpenResource(device, &open) == D3DERR_NOTAVAILABLE);
        CHECK(open.hResource == &runtime_surface);
    }
    desc = good;
    info.PrivateDriverDataSize = sizeof(desc);
    resident_status = E_OUTOFMEMORY;
    CHECK(funcs->pfnOpenResource(device, &open) == E_OUTOFMEMORY);
    CHECK(open.hResource == &runtime_surface);
    resident_status = S_OK;
    resident_fence = 0;
    const unsigned requests = residencies;
    CHECK(funcs->pfnOpenResource(device, &open) == S_OK);
    CHECK(open.hResource != &runtime_surface && residencies == requests + 1);

    /* The opened surface is only the destination of a present. */
    D3DDDIARG_SETRENDERTARGET bind = {.hRenderTarget = open.hResource};
    CHECK(funcs->pfnSetRenderTarget(device, &bind) == D3DERR_NOTAVAILABLE);
    const D3DDDIARG_COLORFILL fill = {.hResource = open.hResource, .DstRect = {0, 0, 65, 9}};
    const unsigned rendered = renders;
    CHECK(funcs->pfnColorFill(device, &fill) == D3DERR_NOTAVAILABLE && renders == rendered);
    const D3DDDIARG_BLT onto = {
        .hSrcResource = open.hResource, .hDstResource = open.hResource,
        .SrcRect = {0, 0, 1, 1}, .DstRect = {0, 0, 1, 1},
    };
    CHECK(funcs->pfnBlt(device, &onto) == D3DERR_NOTAVAILABLE);

    D3DDDIARG_PRESENTSURFACE source = {.hResource = back_buffer};
    D3DDDIARG_PRESENT1 present = {
        .phSrcResources = &source, .SrcResources = 1, .hDstResource = open.hResource,
        .Flags.Blt = 1,
    };
    present_status = E_ACCESSDENIED;
    CHECK(funcs->pfnPresent1(device, &present) == E_ACCESSDENIED && presents == 1);
    present_status = S_OK;
    CHECK(funcs->pfnPresent1(device, &present) == S_OK && presents == 2);
    CHECK(presented_source == 2 && presented_destination == 9);

    D3DDDIARG_PRESENT1 refused = present;
    refused.Flags.Value = 0;
    refused.Flags.Flip = 1;
    CHECK(funcs->pfnPresent1(device, &refused) == D3DERR_NOTAVAILABLE);
    refused = present;
    refused.hDstResource = NULL;
    CHECK(funcs->pfnPresent1(device, &refused) == D3DERR_NOTAVAILABLE);
    refused = present;
    refused.SrcResources = 2;
    CHECK(funcs->pfnPresent1(device, &refused) == D3DERR_NOTAVAILABLE);
    refused = present;
    refused.DstSubResourceIndex = 1;
    CHECK(funcs->pfnPresent1(device, &refused) == D3DERR_NOTAVAILABLE);
    refused = present;
    refused.hDstResource = back_buffer; /* not an opened surface */
    CHECK(funcs->pfnPresent1(device, &refused) == E_INVALIDARG);
    source.hResource = open.hResource;
    CHECK(funcs->pfnPresent1(device, &present) == E_INVALIDARG);
    CHECK(presents == 2);

    /* The allocation is the runtime's: nothing to free. */
    const unsigned freed = deallocations, synchronous = synchronous_deallocations;
    CHECK(funcs->pfnDestroyResource(device, open.hResource) == S_OK);
    CHECK(deallocations == freed && synchronous_deallocations == synchronous);
    CHECK(funcs->pfnDestroyResource(device, open.hResource) == E_INVALIDARG);
    return 0;
}

static int check_hal_device(D3DDDI_ADAPTERFUNCS *adapter, HANDLE adapter_handle,
    D3DDDIARG_CREATEDEVICE *args, D3DDDI_DEVICECALLBACKS *callbacks, D3DDDI_DEVICEFUNCS *funcs)
{
    render_status = allocate_status = deallocate_status = destroy_status = S_OK;
    omit_allocation = alpha_mode = FALSE;
    initial_command_size = sizeof(commands[0]);
    initial_list_size = 1;
    omit_command_buffer = omit_allocation_list = zero_next_command = zero_next_list = FALSE;
    short_replacement = FALSE;
    buffer_index = 0;
    callbacks->pfnDeallocate2Cb = deallocate_synchronously;
    callbacks->pfnPresentCb = present_surface;

    /* Without a paging queue there is no device, and the context goes again. */
    const unsigned contexts = destroys;
    callbacks->pfnMakeResidentCb = NULL;
    args->hDevice = &runtime_device;
    CHECK(adapter->pfnCreateDevice(adapter_handle, args) == E_INVALIDARG);
    CHECK(destroys == contexts + 1 && args->hDevice == &runtime_device);
    callbacks->pfnMakeResidentCb = make_resident;
    queue_status = E_ACCESSDENIED;
    CHECK(adapter->pfnCreateDevice(adapter_handle, args) == E_ACCESSDENIED);
    queue_status = S_OK;
    omit_queue = TRUE;
    CHECK(adapter->pfnCreateDevice(adapter_handle, args) == E_FAIL);
    omit_queue = FALSE;
    CHECK(destroys == contexts + 3 && args->hDevice == &runtime_device);

    const unsigned queues_before = queue_destroys;
    CHECK(adapter->pfnCreateDevice(adapter_handle, args) == S_OK);
    HANDLE device = args->hDevice;

    /* The swap chain's back buffer: local video memory, discardable. */
    const D3DDDI_SURFACEINFO surface = {.Width = 65, .Height = 9};
    D3DDDIARG_CREATERESOURCE target = {
        .hResource = &runtime_target, .Pool = D3DDDIPOOL_LOCALVIDMEM,
        .Format = D3DDDIFMT_X8R8G8B8, .pSurfList = &surface, .SurfCount = 1,
        .Flags = {.RenderTarget = 1, .NotLockable = 1, .DiscardRenderTarget = 1},
    };
    /* A failed residency request leaves no allocation behind. */
    const unsigned freed = deallocations;
    resident_status = E_OUTOFMEMORY;
    CHECK(create_resource(funcs, device, &target) == E_OUTOFMEMORY);
    CHECK(target.hResource == &runtime_target && deallocations == freed + 1 &&
          !backing_committed());
    resident_status = E_PENDING;
    resident_fence = 5;
    wait_status = E_ACCESSDENIED;
    CHECK(create_resource(funcs, device, &target) == E_ACCESSDENIED);
    CHECK(target.hResource == &runtime_target && deallocations == freed + 2 &&
          !backing_committed());
    wait_status = S_OK;
    const unsigned requests = residencies, waits = paging_waits;
    waited_fence = 0;
    CHECK(create_resource(funcs, device, &target) == S_OK);
    CHECK(residencies == requests + 1 && paging_waits == waits + 1 && waited_fence == 5);

    /* It is the render target without a SetRenderTarget call. */
    const D3DDDIARG_CLEAR clear = {.Flags = D3DCLEAR_TARGET, .FillColor = 0x341278e4};
    unsigned submitted = renders;
    CHECK(funcs->pfnClear(device, &clear, 0, NULL) == S_OK && renders == ++submitted);

    /* State calls: accepted, and the scissor test limits Clear. */
    const D3DDDIARG_VIEWPORTINFO viewport = {.Width = 65, .Height = 9};
    const D3DDDIARG_WINFO winfo = {.WNear = 0, .WFar = 1};
    CHECK(funcs->pfnSetViewport(device, &viewport) == S_OK);
    CHECK(funcs->pfnUpdateWInfo(device, &winfo) == S_OK);
    CHECK(funcs->pfnSetViewport(device, NULL) == E_INVALIDARG);
    CHECK(funcs->pfnUpdateWInfo(device, NULL) == E_INVALIDARG);
    D3DDDIARG_SETDEPTHSTENCIL depth = {0};
    CHECK(funcs->pfnSetDepthStencil(device, &depth) == S_OK);
    depth.hZBuffer = &runtime_target;
    CHECK(funcs->pfnSetDepthStencil(device, &depth) == D3DERR_NOTAVAILABLE);
    CHECK(funcs->pfnSetDepthStencil(device, NULL) == E_INVALIDARG);
    const RECT narrow = {0, 0, 64, 9}, whole = {0, 0, 65, 9};
    D3DDDIARG_RENDERSTATE scissor = {.State = D3DDDIRS_SCISSORTESTENABLE, .Value = 0};
    CHECK(funcs->pfnSetScissorRect(device, &narrow) == S_OK);
    CHECK(funcs->pfnSetRenderState(device, &scissor) == S_OK);
    CHECK(funcs->pfnSetRenderState(device, NULL) == E_INVALIDARG);
    CHECK(funcs->pfnSetScissorRect(device, NULL) == E_INVALIDARG);
    buffer_index = 0;
    CHECK(funcs->pfnClear(device, &clear, 0, NULL) == S_OK && renders == ++submitted);
    scissor.Value = 1;
    CHECK(funcs->pfnSetRenderState(device, &scissor) == S_OK);
    CHECK(funcs->pfnClear(device, &clear, 0, NULL) == D3DERR_NOTAVAILABLE &&
          renders == submitted);
    CHECK(funcs->pfnSetScissorRect(device, &whole) == S_OK);
    buffer_index = 0;
    CHECK(funcs->pfnClear(device, &clear, 0, NULL) == S_OK && renders == ++submitted);

    /* A D24S8 depth surface: for SetDepthStencil and Clear only. */
    D3DDDIARG_CREATERESOURCE zbuffer = {
        .hResource = &runtime_depth, .Pool = D3DDDIPOOL_LOCALVIDMEM,
        .Format = D3DDDIFMT_D32, .pSurfList = &surface, .SurfCount = 1,
        .Flags = {.ZBuffer = 1},
    };
    CHECK(create_resource(funcs, device, &zbuffer) == D3DERR_NOTAVAILABLE);
    zbuffer.Format = D3DDDIFMT_D24S8;
    zbuffer.Flags.Texture = 1;
    CHECK(create_resource(funcs, device, &zbuffer) == D3DERR_NOTAVAILABLE);
    zbuffer.Flags.Texture = 0;
    CHECK(create_resource(funcs, device, &zbuffer) == S_OK);
    const D3DDDIARG_SETRENDERTARGET depth_as_colour = {.hRenderTarget = zbuffer.hResource};
    CHECK(funcs->pfnSetRenderTarget(device, &depth_as_colour) == E_INVALIDARG);
    D3DDDIARG_CLEAR zclear = {.Flags = D3DCLEAR_ZBUFFER, .FillDepth = 0.25f};
    CHECK(funcs->pfnClear(device, &zclear, 0, NULL) == D3DERR_NOTAVAILABLE); /* not bound */
    depth.hZBuffer = zbuffer.hResource;
    CHECK(funcs->pfnSetDepthStencil(device, &depth) == S_OK);
    CHECK(funcs->pfnClear(device, &zclear, 0, NULL) == S_OK && renders == ++submitted &&
          depth_clears == 1);
    UINT stencil_words[2];
    memcpy(stencil_words, &last_depth_clear.rgba[1], sizeof(stencil_words));
    float cleared_to; /* the packet carries the float's bits */
    memcpy(&cleared_to, &last_depth_clear.rgba[0], sizeof(cleared_to));
    CHECK(cleared_to == 0.25f && !stencil_words[0] && !stencil_words[1]);
    zclear.Flags = D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL;
    zclear.FillColor = clear.FillColor;
    zclear.FillStencil = 0x1a5;
    submitted += 2;
    CHECK(funcs->pfnClear(device, &zclear, 0, NULL) == S_OK && renders == submitted &&
          depth_clears == 2);
    memcpy(stencil_words, &last_depth_clear.rgba[1], sizeof(stencil_words));
    CHECK(stencil_words[0] == 0xa5u &&
          stencil_words[1] == (OSVGPU_CLEAR_STENCIL_ASPECT | OSVGPU_CLEAR_DEPTH_ASPECT));
    const D3DDDIARG_DEPTHFILL fill_depth = {
        .hResource = zbuffer.hResource, .DstRect = {0, 0, surface.Width, surface.Height},
        .Depth = 0xffffff00u,
    };
    CHECK(funcs->pfnDepthFill(device, &fill_depth) == S_OK && renders == ++submitted);
    memcpy(&cleared_to, &last_depth_clear.rgba[0], sizeof(cleared_to));
    memcpy(stencil_words, &last_depth_clear.rgba[1], sizeof(stencil_words));
    CHECK(cleared_to == 1.0f && !stencil_words[0] && !stencil_words[1]);
    zclear.FillDepth = 2.0f;
    CHECK(funcs->pfnClear(device, &zclear, 0, NULL) == E_INVALIDARG && renders == submitted);
    zclear.Flags = 0;
    CHECK(funcs->pfnClear(device, &zclear, 0, NULL) == D3DERR_NOTAVAILABLE);
    depth.hZBuffer = NULL;
    CHECK(funcs->pfnSetDepthStencil(device, &depth) == S_OK);

    D3DDDIARG_COUNTER_INFO counters;
    memset(&counters, 0xa5, sizeof(counters));
    funcs->pfnCheckCounterInfo(device, &counters);
    CHECK(!counters.LastDeviceDependentCounter && !counters.NumSimultaneousCounters);
    CHECK(funcs->pfnCheckCounter(device, (D3DDDIQUERYTYPE)0, NULL, NULL, NULL, NULL,
                                 NULL, NULL, NULL, NULL) == E_INVALIDARG);

    D3DDDIARG_UPDATESUBRESOURCEUP update = {0};
    CHECK(funcs->pfnUpdateSubresourceUP(device, &update) == D3DERR_NOTAVAILABLE);
    CHECK(funcs->pfnUpdateSubresourceUP(device, NULL) == E_INVALIDARG);
    CHECK(funcs->pfnSetMarker(device) == S_OK && funcs->pfnSetMarker(NULL) == E_INVALIDARG);
    CHECK(funcs->pfnSetMarkerMode(device, (D3DDDI_MARKERTYPE)0, 0) == S_OK);

    /* Draws: what is refused, and what is clipped away, before anything is
     * compiled or submitted. The native probe checks the pixels. */
    CHECK(funcs->pfnDrawPrimitive2 && funcs->pfnSetStreamSource);
    const D3DDDIVERTEXELEMENT elements[] = {
        {0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITIONT, 0},
        {0, 16, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 0},
    };
    D3DDDIARG_CREATEVERTEXSHADERDECL declaration = {.NumVertexElements = 2};
    CHECK(funcs->pfnCreateVertexShaderDecl(device, &declaration, elements) == S_OK &&
          declaration.ShaderHandle);
    BYTE vertices[60] = {0};
    D3DDDI_SURFACEINFO stream_memory = {
        .Width = sizeof(vertices), .Height = 1, .pSysMem = vertices,
        .SysMemPitch = sizeof(vertices),
    };
    D3DDDIARG_CREATERESOURCE stream = {
        .hResource = &stream_memory, .Pool = D3DDDIPOOL_SYSTEMMEM,
        .Format = D3DDDIFMT_VERTEXDATA, .pSurfList = &stream_memory, .SurfCount = 1,
        .Flags = {.VertexBuffer = 1},
    };
    CHECK(create_resource(funcs, device, &stream) == S_OK);
    /* The runtime's lock of that buffer carries hints. */
    D3DDDIARG_LOCK hinted = {
        .hResource = stream.hResource,
        .Flags = {.Discard = 1, .RangeValid = 1, .NotifyOnly = 1, .MightDrawFromLocked = 1},
    };
    hinted.Range.Size = sizeof(vertices);
    const D3DDDIARG_UNLOCK unhinted = {.hResource = stream.hResource};
    CHECK(funcs->pfnLock(device, &hinted) == S_OK && hinted.pSurfData == vertices);
    CHECK(funcs->pfnUnlock(device, &unhinted) == S_OK);
    D3DDDIARG_SETSTREAMSOURCE source = {.hVertexBuffer = stream.hResource, .Stride = 20};
    source.Stream = 1;
    CHECK(funcs->pfnSetStreamSource(device, &source) == S_OK);
    source.Stream = 0;
    source.hVertexBuffer = &runtime_target;
    CHECK(funcs->pfnSetStreamSource(device, &source) == E_INVALIDARG);
    source.hVertexBuffer = stream.hResource;
    CHECK(funcs->pfnSetStreamSource(device, &source) == S_OK);
    D3DDDIARG_DRAWPRIMITIVE2 draw = {.PrimitiveType = D3DPT_TRIANGLELIST, .PrimitiveCount = 1};
    submitted = renders;
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == D3DERR_NOTAVAILABLE); /* no declaration */
    CHECK(funcs->pfnSetVertexShaderDecl(device, declaration.ShaderHandle) == S_OK);
    draw.PrimitiveType = (D3DPRIMITIVETYPE)(D3DPT_TRIANGLEFAN + 1);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == D3DERR_NOTAVAILABLE);
    draw.PrimitiveType = D3DPT_TRIANGLELIST;
    D3DDDIARG_RENDERSTATE testing = {.State = D3DDDIRS_ALPHATESTENABLE, .Value = 1};
    CHECK(funcs->pfnSetRenderState(device, &testing) == S_OK);
    D3DDDIARG_RENDERSTATE function = {.State = D3DDDIRS_ALPHAFUNC, .Value = 0};
    CHECK(funcs->pfnSetRenderState(device, &function) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == D3DERR_NOTAVAILABLE);
    function.Value = D3DCMP_ALWAYS + 1;
    CHECK(funcs->pfnSetRenderState(device, &function) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == D3DERR_NOTAVAILABLE);
    function.Value = D3DCMP_ALWAYS;
    CHECK(funcs->pfnSetRenderState(device, &function) == S_OK);
    testing.Value = 0;
    CHECK(funcs->pfnSetRenderState(device, &testing) == S_OK);
    draw.PrimitiveCount = 2; /* six vertices do not fit three */
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == E_INVALIDARG);
    draw.PrimitiveCount = 1;
    const D3DDDIARG_VIEWPORTINFO outside = {.X = 65, .Width = 8, .Height = 8};
    CHECK(funcs->pfnSetViewport(device, &outside) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK); /* nothing inside */
#ifdef OSVGPU_INDEX_PROBE
    CHECK(check_index_callback(device, funcs) == 0);
#endif
    /* Every compare function is accepted with the test on. */
    testing.Value = 1;
    CHECK(funcs->pfnSetRenderState(device, &testing) == S_OK);
    for (UINT compare = D3DCMP_NEVER; compare <= D3DCMP_ALWAYS; ++compare) {
        function.Value = compare;
        CHECK(funcs->pfnSetRenderState(device, &function) == S_OK);
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK); /* nothing inside */
    }
    testing.Value = 0;
    CHECK(funcs->pfnSetRenderState(device, &testing) == S_OK);
    CHECK(check_texture_stage(device, funcs, target.hResource, declaration.ShaderHandle,
                              stream.hResource) == 0);
    CHECK(funcs->pfnSetStreamSource(device, &source) == S_OK);
    CHECK(funcs->pfnSetVertexShaderDecl(device, declaration.ShaderHandle) == S_OK);
    /* Points and lines: each type's count of the three vertices, and what the
     * packet cannot express. */
    const struct {
        D3DPRIMITIVETYPE type;
        UINT fit;
        D3DDDIRENDERSTATETYPE state;
        DWORD value, restored;
    } kinds[] = {
        {D3DPT_POINTLIST, 3, D3DDDIRS_POINTSIZE, 0x40000000u /* 2.0f */, 0x3f800000u},
        {D3DPT_POINTLIST, 3, D3DDDIRS_POINTSPRITEENABLE, 1, 0},
        {D3DPT_LINELIST, 1, D3DDDIRS_ANTIALIASEDLINEENABLE, 1, 0},
        {D3DPT_LINESTRIP, 2, D3DDDIRS_ANTIALIASEDLINEENABLE, 1, 0},
    };
    for (UINT i = 0; i < sizeof(kinds) / sizeof(kinds[0]); ++i) {
        const D3DDDIARG_DRAWPRIMITIVE2 fits = {
            .PrimitiveType = kinds[i].type, .PrimitiveCount = kinds[i].fit,
        };
        D3DDDIARG_DRAWPRIMITIVE2 over = fits;
        ++over.PrimitiveCount;
        CHECK(funcs->pfnDrawPrimitive2(device, &fits) == S_OK);
        CHECK(funcs->pfnDrawPrimitive2(device, &over) == E_INVALIDARG);
        D3DDDIARG_RENDERSTATE kind = {kinds[i].state, kinds[i].value};
        CHECK(funcs->pfnSetRenderState(device, &kind) == S_OK);
        CHECK(funcs->pfnDrawPrimitive2(device, &fits) == D3DERR_NOTAVAILABLE);
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK); /* triangles */
        kind.Value = kinds[i].restored;
        CHECK(funcs->pfnSetRenderState(device, &kind) == S_OK);
    }
    /* Blending: what the packet takes, and what is refused. */
    const struct {
        D3DDDIRENDERSTATETYPE state;
        DWORD value, restored;
        HRESULT result;
    } blends[] = {
        {D3DDDIRS_SRCBLEND, D3DBLEND_SRCALPHA, D3DBLEND_ONE, S_OK},
        {D3DDDIRS_SRCBLEND, D3DBLEND_BLENDFACTOR, D3DBLEND_ONE, S_OK},
        {D3DDDIRS_SRCBLEND, D3DBLEND_BOTHSRCALPHA, D3DBLEND_ONE, D3DERR_NOTAVAILABLE},
        {D3DDDIRS_DESTBLEND, 0, D3DBLEND_ZERO, D3DERR_NOTAVAILABLE},
        {D3DDDIRS_DESTBLEND, 16 /* second source */, D3DBLEND_ZERO, D3DERR_NOTAVAILABLE},
        {D3DDDIRS_BLENDOP, D3DBLENDOP_MAX, D3DBLENDOP_ADD, S_OK},
        {D3DDDIRS_BLENDOP, D3DBLENDOP_MAX + 1, D3DBLENDOP_ADD, D3DERR_NOTAVAILABLE},
    };
    D3DDDIARG_RENDERSTATE blending = {.State = D3DDDIRS_ALPHABLENDENABLE, .Value = 1};
    CHECK(funcs->pfnSetRenderState(device, &blending) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK); /* the default factors */
    for (UINT i = 0; i < sizeof(blends) / sizeof(blends[0]); ++i) {
        blending = (D3DDDIARG_RENDERSTATE){.State = blends[i].state, .Value = blends[i].value};
        CHECK(funcs->pfnSetRenderState(device, &blending) == S_OK);
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == blends[i].result);
        blending.Value = blends[i].restored;
        CHECK(funcs->pfnSetRenderState(device, &blending) == S_OK);
    }
    blending = (D3DDDIARG_RENDERSTATE){.State = D3DDDIRS_ALPHABLENDENABLE, .Value = 0};
    CHECK(funcs->pfnSetRenderState(device, &blending) == S_OK);
    /* Depth and stencil states count only with a depth buffer bound. */
    const struct {
        D3DDDIRENDERSTATETYPE state;
        DWORD value, restored;
    } depths[] = {
        {D3DDDIRS_ZENABLE, D3DZB_USEW, D3DZB_TRUE},
        {D3DDDIRS_ZFUNC, 0, D3DCMP_LESSEQUAL},
        {D3DDDIRS_ZFUNC, D3DCMP_ALWAYS + 1, D3DCMP_LESSEQUAL},
    };
    D3DDDIARG_RENDERSTATE depth_state = {.State = D3DDDIRS_ZENABLE, .Value = D3DZB_TRUE};
    CHECK(funcs->pfnSetRenderState(device, &depth_state) == S_OK);
    for (UINT bound = 0; bound < 2; ++bound) {
        depth.hZBuffer = bound ? zbuffer.hResource : NULL;
        CHECK(funcs->pfnSetDepthStencil(device, &depth) == S_OK);
        for (UINT i = 0; i < sizeof(depths) / sizeof(depths[0]); ++i) {
            depth_state = (D3DDDIARG_RENDERSTATE){depths[i].state, depths[i].value};
            CHECK(funcs->pfnSetRenderState(device, &depth_state) == S_OK);
            CHECK(funcs->pfnDrawPrimitive2(device, &draw) ==
                  (bound ? D3DERR_NOTAVAILABLE : S_OK));
            depth_state.Value = depths[i].restored;
            CHECK(funcs->pfnSetRenderState(device, &depth_state) == S_OK);
        }
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK); /* nothing inside */
    }
    /* The stencil test: the default states are taken, with the depth test on or
     * off; a bad operation or comparison is refused, and the back face's only
     * in two-sided mode. */
    const struct {
        D3DDDIRENDERSTATETYPE state;
        DWORD value, restored;
        HRESULT one_sided, two_sided;
    } stencils[] = {
        {D3DDDIRS_STENCILPASS, 0, D3DSTENCILOP_KEEP,
         D3DERR_NOTAVAILABLE, D3DERR_NOTAVAILABLE},
        {D3DDDIRS_STENCILFAIL, D3DSTENCILOP_DECR + 1, D3DSTENCILOP_KEEP,
         D3DERR_NOTAVAILABLE, D3DERR_NOTAVAILABLE},
        {D3DDDIRS_STENCILFUNC, 0, D3DCMP_ALWAYS,
         D3DERR_NOTAVAILABLE, D3DERR_NOTAVAILABLE},
        {D3DDDIRS_STENCILZFAIL, D3DSTENCILOP_INVERT, D3DSTENCILOP_KEEP, S_OK, S_OK},
        {D3DDDIRS_CCW_STENCILPASS, 0, D3DSTENCILOP_KEEP, S_OK, D3DERR_NOTAVAILABLE},
        {D3DDDIRS_CCW_STENCILFUNC, 0, D3DCMP_ALWAYS, S_OK, D3DERR_NOTAVAILABLE},
    };
    depth_state = (D3DDDIARG_RENDERSTATE){D3DDDIRS_STENCILENABLE, 1};
    CHECK(funcs->pfnSetRenderState(device, &depth_state) == S_OK);
    for (UINT z = 0; z < 2; ++z) {
        depth_state = (D3DDDIARG_RENDERSTATE){D3DDDIRS_ZENABLE, z};
        CHECK(funcs->pfnSetRenderState(device, &depth_state) == S_OK);
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
        for (UINT sided = 0; sided < 2; ++sided) {
            depth_state = (D3DDDIARG_RENDERSTATE){D3DDDIRS_TWOSIDEDSTENCILMODE, sided};
            CHECK(funcs->pfnSetRenderState(device, &depth_state) == S_OK);
            for (UINT i = 0; i < sizeof(stencils) / sizeof(stencils[0]); ++i) {
                depth_state = (D3DDDIARG_RENDERSTATE){stencils[i].state, stencils[i].value};
                CHECK(funcs->pfnSetRenderState(device, &depth_state) == S_OK);
                CHECK(funcs->pfnDrawPrimitive2(device, &draw) ==
                      (sided ? stencils[i].two_sided : stencils[i].one_sided));
                depth_state.Value = stencils[i].restored;
                CHECK(funcs->pfnSetRenderState(device, &depth_state) == S_OK);
            }
        }
    }
    depth_state = (D3DDDIARG_RENDERSTATE){D3DDDIRS_TWOSIDEDSTENCILMODE, 0};
    CHECK(funcs->pfnSetRenderState(device, &depth_state) == S_OK);
    depth_state = (D3DDDIARG_RENDERSTATE){D3DDDIRS_STENCILENABLE, 0};
    CHECK(funcs->pfnSetRenderState(device, &depth_state) == S_OK);
    /* Destroying the bound depth surface unbinds it. */
    const unsigned zfreed = depth_frees;
    CHECK(funcs->pfnDestroyResource(device, zbuffer.hResource) == S_OK &&
          depth_frees == zfreed + 1);
    D3DDDIARG_CLEAR gone = {.Flags = D3DCLEAR_ZBUFFER};
    CHECK(funcs->pfnClear(device, &gone, 0, NULL) == D3DERR_NOTAVAILABLE);
    for (UINT index = 0; index < 2; ++index) {
        const D3DDDI_SURFACEINFO data = {.Width = 128, .Height = 1};
        D3DDDIARG_CREATERESOURCE buf = {
            .hResource = &runtime_target, .Pool = D3DDDIPOOL_LOCALVIDMEM,
            .Format = index ? D3DDDIFMT_INDEX16 : D3DDDIFMT_VERTEXDATA,
            .pSurfList = &data, .SurfCount = 1, .Flags = {.Dynamic = 1, .WriteOnly = 1},
        };
        buf.Flags.IndexBuffer = index;
        buf.Flags.VertexBuffer = !index;
        CHECK(create_resource(funcs, device, &buf) == S_OK);
        D3DDDIARG_LOCK write = {.hResource = buf.hResource,
            .Flags = {.Discard = 1, .RangeValid = 1}, .Range = {.Offset = 16, .Size = 32}};
        CHECK(funcs->pfnLock(device, &write) == S_OK && write.pSurfData);
        memset(write.pSurfData, 0x5a, 32);
        D3DDDIARG_UNLOCK done = {.hResource = buf.hResource};
        CHECK(funcs->pfnUnlock(device, &done) == S_OK);
        CHECK(funcs->pfnDestroyResource(device, buf.hResource) == S_OK);
    }
    D3DDDIARG_STATESET block = {.Operation = 5, .StateBlockType = D3DSBT_ALL};
    CHECK(funcs->pfnStateSet(device, &block) == S_OK && block.hStateSet);
    block.Operation = 4;
    CHECK(funcs->pfnStateSet(device, &block) == S_OK);
    zbuffer.hResource = &runtime_depth;
    zbuffer.Format = D3DDDIFMT_D16;
    CHECK(create_resource(funcs, device, &zbuffer) == S_OK);
    depth.hZBuffer = zbuffer.hResource;
    CHECK(funcs->pfnSetDepthStencil(device, &depth) == S_OK);
    CHECK(funcs->pfnSetScissorRect(device, &whole) == S_OK);
    gone.FillDepth = 1.f;
    CHECK(funcs->pfnClear(device, &gone, 0, NULL) == S_OK && renders == ++submitted &&
          last_depth_clear.format == OSVGPU_DXGI_FORMAT_D16_UNORM);
    gone.Flags = D3DCLEAR_STENCIL;
    CHECK(funcs->pfnClear(device, &gone, 0, NULL) == D3DERR_NOTAVAILABLE);
    CHECK(funcs->pfnDestroyResource(device, zbuffer.hResource) == S_OK);
    block.Operation = 3;
    CHECK(funcs->pfnStateSet(device, &block) == S_OK);
    block.Operation = 2;
    CHECK(funcs->pfnStateSet(device, &block) == S_OK);
    /* Indexed: every named vertex has to lie in the three the buffer holds. */
    CHECK(funcs->pfnDrawIndexedPrimitive2);
    const WORD words[] = {9, 9, 9, 0, 1, 2};
    const UINT longs[] = {1, 2, 3};
    D3DDDIARG_DRAWINDEXEDPRIMITIVE2 indexed = {
        .PrimitiveType = D3DPT_TRIANGLELIST, .NumVertices = 3, .PrimitiveCount = 1,
        .StartIndexOffset = 3 * sizeof(WORD),
    };
    CHECK(funcs->pfnDrawIndexedPrimitive2(device, &indexed, 2, words, NULL) == S_OK);
    indexed.StartIndexOffset = 2 * sizeof(WORD); /* 9, 0, 1 */
    CHECK(funcs->pfnDrawIndexedPrimitive2(device, &indexed, 2, words, NULL) == E_INVALIDARG);
    indexed.StartIndexOffset = 0;
    CHECK(funcs->pfnDrawIndexedPrimitive2(device, &indexed, 4, longs, NULL) == E_INVALIDARG);
    indexed.BaseVertexOffset = -20; /* index 1 is the first vertex */
    CHECK(funcs->pfnDrawIndexedPrimitive2(device, &indexed, 4, longs, NULL) == S_OK);
    indexed.BaseVertexOffset = -40; /* index 1 is before the buffer */
    CHECK(funcs->pfnDrawIndexedPrimitive2(device, &indexed, 4, longs, NULL) == E_INVALIDARG);
    CHECK(funcs->pfnDrawIndexedPrimitive2(device, &indexed, 3, longs, NULL) == E_INVALIDARG);
    CHECK(funcs->pfnDrawIndexedPrimitive2(device, &indexed, 4, NULL, NULL) == E_INVALIDARG);
    CHECK(funcs->pfnDrawIndexedPrimitive2(device, NULL, 4, longs, NULL) == E_INVALIDARG);
    draw.PrimitiveCount = 0;
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(renders == submitted);
    CHECK(funcs->pfnDeleteVertexShaderDecl(device, declaration.ShaderHandle) == S_OK);
    CHECK(funcs->pfnSetVertexShaderDecl(device, declaration.ShaderHandle) == E_INVALIDARG);
    CHECK(funcs->pfnDestroyResource(device, stream.hResource) == S_OK);

    /* Presentation is not implemented. */
    D3DDDIARG_PRESENT1 present = {0};
    CHECK(funcs->pfnPresent1(device, &present) == D3DERR_NOTAVAILABLE);
    CHECK(funcs->pfnPresent1(device, NULL) == E_INVALIDARG);
    CHECK(funcs->pfnFlush1(device, 0) == S_OK);
    CHECK(funcs->pfnFlush1(NULL, 0) == E_INVALIDARG);
    CHECK(funcs->pfnDestroyResource(device, target.hResource) == S_OK);

    /* A present names the back buffer, so its destroy has to wait. */
    target.hResource = &runtime_target;
    resident_status = S_OK;
    resident_fence = 0;
    CHECK(create_resource(funcs, device, &target) == S_OK);
    CHECK(check_window_present(device, funcs, target.hResource) == 0);
    const unsigned waited = synchronous_deallocations;
    CHECK(funcs->pfnDestroyResource(device, target.hResource) == S_OK);
    CHECK(synchronous_deallocations == waited + 1);

    /* The next render target becomes the default again. */
    target.hResource = &runtime_target;
    const unsigned no_wait = paging_waits;
    CHECK(create_resource(funcs, device, &target) == S_OK && paging_waits == no_wait);
    buffer_index = 0;
    CHECK(funcs->pfnClear(device, &clear, 0, NULL) == S_OK && renders == ++submitted);

    /* The runtime's software vertex processing buffers carry write hints; a
     * texture with the same hint stays refused. */
    BYTE bytes[64];
    D3DDDI_SURFACEINFO memory = {
        .Width = sizeof(bytes), .Height = 1, .pSysMem = bytes, .SysMemPitch = sizeof(bytes),
    };
    D3DDDIARG_CREATERESOURCE buffer = {
        .hResource = &memory, .Pool = D3DDDIPOOL_SYSTEMMEM, .Format = D3DDDIFMT_VERTEXDATA,
        .pSurfList = &memory, .SurfCount = 1,
        .Flags = {.VertexBuffer = 1, .Dynamic = 1, .WriteOnly = 1, .MightDrawFromLocked = 1},
    };
    CHECK(create_resource(funcs, device, &buffer) == S_OK);
    CHECK(funcs->pfnDestroyResource(device, buffer.hResource) == S_OK);
    memory = (D3DDDI_SURFACEINFO){.Width = 4, .Height = 4, .pSysMem = bytes, .SysMemPitch = 16};
    buffer.hResource = &memory;
    buffer.Format = D3DDDIFMT_X8R8G8B8;
    buffer.Flags = (D3DDDI_RESOURCEFLAGS){.Texture = 1, .Dynamic = 1};
    CHECK(create_resource(funcs, device, &buffer) == D3DERR_NOTAVAILABLE);

    CHECK(funcs->pfnDestroyDevice(device) == S_OK);
    CHECK(queue_destroys == queues_before + 1 && !backing_committed() && !unexpected_callback);
    return 0;
}
#endif

static HRESULT APIENTRY create_context(HANDLE device, D3DDDICB_CREATECONTEXT *args)
{
    ++creates;
    if (device != &runtime_device || args->NodeOrdinal != 0 ||
        args->EngineAffinity != 0 || args->Flags.Value != 0 ||
        args->pPrivateDriverData != NULL || args->PrivateDriverDataSize != 0 ||
        args->hContext != NULL) {
        unexpected_callback = TRUE;
        return E_UNEXPECTED;
    }
    if (!omit_context)
        args->hContext = &runtime_context;
    args->pCommandBuffer = omit_command_buffer ? NULL : commands;
    args->CommandBufferSize = initial_command_size;
    args->pAllocationList = omit_allocation_list ? NULL : lists;
    args->AllocationListSize = initial_list_size;
    buffer_index = 0;
    return create_status;
}

static HRESULT APIENTRY destroy_context(
    HANDLE device, const D3DDDICB_DESTROYCONTEXT *args)
{
    ++destroys;
    if (target_backing && backing_committed())
        unexpected_callback = TRUE;
    if (device != &runtime_device || args->hContext != &runtime_context) {
        unexpected_callback = TRUE;
        return E_UNEXPECTED;
    }
    return destroy_status;
}

/* Bits added to the adapter record, for a check that opens its own adapter. */
static UINT extra_features3;

static HRESULT APIENTRY query_info(HANDLE adapter, const D3DDDICB_QUERYADAPTERINFO *query)
{
    osvgpu_umd_adapter_info info = {
        .magic = OSVGPU_UMD_ADAPTER_INFO_MAGIC,
        .version = OSVGPU_UMD_ADAPTER_INFO_VERSION,
        .size = sizeof(info), .device_id = 0x26b1,
        .features = OSVGPU_UMD_FEATURE_GRAPHICS_CLEAR,
        .features3 = OSVGPU_UMD_FEATURE3_TIMESTAMP_PACKET | OSVGPU_UMD_FEATURE3_COUNTED_DRAW,
    };
    info.features3 |= extra_features3;
    if (adapter != &runtime_device || query->PrivateDriverDataSize != sizeof(info))
        return E_INVALIDARG;
    memcpy(query->pPrivateDriverData, &info, sizeof(info));
    return S_OK;
}

static int check_resources(HANDLE device, const D3DDDI_DEVICEFUNCS *funcs)
{
    BYTE source[48], dest[64];
    memset(source, 0x42, sizeof(source));
    memset(dest, 0xa5, sizeof(dest));
    D3DDDI_SURFACEINFO src_data = {
        .Width = 2, .Height = 2, .Depth = 2, .pSysMem = source,
        .SysMemPitch = 12, .SysMemSlicePitch = 24,
    };
    D3DDDI_SURFACEINFO dst_data = {
        .Width = 2, .Height = 2, .Depth = 2, .pSysMem = dest,
        .SysMemPitch = 16, .SysMemSlicePitch = 32,
    };
    D3DDDIARG_CREATERESOURCE src = {
        .hResource = &src_data, .Pool = D3DDDIPOOL_SYSTEMMEM,
        .Format = D3DDDIFMT_A8R8G8B8, .pSurfList = &src_data, .SurfCount = 1,
    };
    D3DDDIARG_CREATERESOURCE dst = src;
    dst.pSurfList = &dst_data;
    dst.hResource = &dst_data;
    src.Flags.RenderTarget = 1;
    CHECK(create_resource(funcs, device, &src) == D3DERR_NOTAVAILABLE);
    CHECK(src.hResource == &src_data);
    src.Flags.RenderTarget = 0;
    CHECK(create_resource(funcs, device, &src) == S_OK);
    CHECK(create_resource(funcs, device, &dst) == S_OK);
    CHECK(src.hResource != &src_data && dst.hResource != &dst_data);

    D3DDDIARG_LOCK lock = {
        .hResource = src.hResource, .Flags.AreaValid = 1,
        .Area = {1, 1, 2, 2},
    };
    D3DDDIARG_UNLOCK unlock = {.hResource = src.hResource};
    CHECK(funcs->pfnLock(device, &lock) == S_OK);
    CHECK(lock.pSurfData == source + 16 && lock.Pitch == 12 && lock.SlicePitch == 24);
    CHECK(funcs->pfnLock(device, &lock) == E_INVALIDARG);
    CHECK(funcs->pfnUnlock(device, &unlock) == S_OK);
    CHECK(funcs->pfnUnlock(device, &unlock) == E_INVALIDARG);
    D3DDDIARG_BLT blt = {
        .hSrcResource = src.hResource, .hDstResource = dst.hResource,
        .SrcRect = {0, 0, 2, 2}, .DstRect = {0, 0, 2, 2},
    };
    CHECK(funcs->pfnBlt(device, &blt) == S_OK);
    CHECK(dest[0] == 0x42 && dest[7] == 0x42 && dest[8] == 0xa5);
    CHECK(dest[16] == 0x42 && dest[23] == 0x42 && dest[24] == 0xa5);
    BYTE scaled[4 * 4 * 4] = {0};
    D3DDDI_SURFACEINFO scaled_data = {
        .Width = 4, .Height = 4, .pSysMem = scaled,
        .SysMemPitch = 16,
    };
    D3DDDIARG_CREATERESOURCE scaled_resource = dst;
    scaled_resource.hResource = &scaled_data;
    scaled_resource.pSurfList = &scaled_data;
    CHECK(create_resource(funcs, device, &scaled_resource) == S_OK);
    memset(source, 0, sizeof(source));
    source[0] = 1; source[4] = 2; source[12] = 3; source[16] = 4;
    blt.hDstResource = scaled_resource.hResource;
    blt.DstRect = (RECT){0, 0, 4, 4};
    CHECK(funcs->pfnBlt(device, &blt) == S_OK);
    for (UINT y = 0; y < 4; ++y)
        for (UINT x = 0; x < 4; ++x)
            CHECK(scaled[y * 16 + x * 4] == 1 + x / 2 + 2 * (y / 2));
    blt.SrcRect = (RECT){-1, 0, 2, 2};
    CHECK(funcs->pfnBlt(device, &blt) == E_INVALIDARG);
    blt.SrcRect = (RECT){0, 0, 2, 2};
    blt.DstRect = (RECT){0, 0, 5, 4};
    CHECK(funcs->pfnBlt(device, &blt) == E_INVALIDARG);
    blt.DstRect = (RECT){0, 0, 4, 4};
    blt.hSrcResource = scaled_resource.hResource;
    blt.SrcRect = (RECT){0, 0, 2, 2};
    CHECK(funcs->pfnBlt(device, &blt) == S_OK);
    CHECK(scaled[0] == 1 && scaled[12] == 1 && scaled[48] == 1 && scaled[60] == 1);
    CHECK(funcs->pfnDestroyResource(device, scaled_resource.hResource) == S_OK);
    memset(source, 0x42, sizeof(source));
#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WIN8
    D3DDDIARG_TEXBLT1 tex = {
        .hSrcResource = src.hResource, .hDstResource = dst.hResource,
        .SrcRect = {0, 0, 1, 1}, .DstPoint = {1, 1},
    };
    const UINT flags[] = {0, D3DDDI_COPY_NO_OVERWRITE, D3DDDI_COPY_DISCARD};
    for (UINT i = 0; i < sizeof(flags) / sizeof(flags[0]); ++i) {
        tex.CopyFlags = flags[i];
        memset(dest, 0xa5, sizeof(dest));
        CHECK(funcs->pfnTexBlt1(device, &tex) == S_OK);
        CHECK(dest[19] == 0xa5 && dest[20] == 0x42 && dest[23] == 0x42 && dest[24] == 0xa5);
    }
    tex.CopyFlags = 0x80;
    CHECK(funcs->pfnTexBlt1(device, &tex) == D3DERR_NOTAVAILABLE);
    tex.CopyFlags = 0;
    tex.hSrcResource = dst.hResource;
    tex.SrcRect = (RECT){0, 0, 1, 2};
    tex.DstPoint = (POINT){1, 0};
    memset(dest, 0xa5, sizeof(dest));
    memset(dest, 1, 4);
    memset(dest + 16, 2, 4);
    BYTE expected[sizeof(dest)];
    memcpy(expected, dest, sizeof(dest));
    memset(expected + 4, 1, 4);
    memset(expected + 20, 2, 4);
    CHECK(funcs->pfnTexBlt1(device, &tex) == S_OK && !memcmp(dest, expected, sizeof(dest)));
    tex.SrcRect = (RECT){0, 0, 2, 1};
    tex.DstPoint = (POINT){0, 1};
    memcpy(expected + 16, expected, 8);
    CHECK(funcs->pfnTexBlt1(device, &tex) == S_OK && !memcmp(dest, expected, sizeof(dest)));
    tex.SrcRect = (RECT){0, 0, 2, 2};
    tex.DstPoint = (POINT){0, 0};
    CHECK(funcs->pfnTexBlt1(device, &tex) == S_OK && !memcmp(dest, expected, sizeof(dest)));
    tex.DstPoint.x = 2;
    CHECK(funcs->pfnTexBlt1(device, &tex) == E_INVALIDARG);
    D3DDDI_SURFACEINFO tall_data = dst_data;
    tall_data.Height = 3;
    tall_data.Depth = 1;
    tall_data.SysMemSlicePitch = 48;
    D3DDDIARG_CREATERESOURCE tall = dst;
    tall.hResource = &tall_data;
    tall.pSurfList = &tall_data;
    CHECK(create_resource(funcs, device, &tall) == S_OK);
    for (UINT byte = 0; byte < sizeof(dest); ++byte)
        dest[byte] = (BYTE)byte;
    memcpy(expected, dest, sizeof(dest));
    memcpy(expected + 16, dest, 8);
    memcpy(expected + 32, dest + 16, 8);
    tex.hSrcResource = tex.hDstResource = tall.hResource;
    tex.SrcRect = (RECT){0, 0, 2, 2};
    tex.DstPoint = (POINT){0, 1};
    CHECK(funcs->pfnTexBlt1(device, &tex) == S_OK);
    CHECK(!memcmp(dest, expected, sizeof(dest)));
    CHECK(funcs->pfnDestroyResource(device, tall.hResource) == S_OK);
#endif
    CHECK(funcs->pfnDestroyResource(device, src.hResource) == S_OK);
    CHECK(funcs->pfnDestroyResource(device, src.hResource) == E_INVALIDARG);
    CHECK(funcs->pfnDestroyResource(device, dst.hResource) == S_OK);
#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WIN8
    D3DDDIARG_CREATERESOURCE2 src2 = {
        .hResource = &src_data, .Pool = D3DDDIPOOL_SYSTEMMEM, .Format = D3DDDIFMT_A8R8G8B8,
        .pSurfList = &src_data, .SurfCount = 1, .Flags.CaptureBuffer = 1,
    };
    CHECK(funcs->pfnCreateResource2(device, &src2) == E_INVALIDARG && src2.hResource == &src_data);
    src2.Flags.CaptureBuffer = 0;
    src2.Flags.Volume = 1;
    D3DDDIARG_CREATERESOURCE2 dst2 = src2;
    dst2.pSurfList = &dst_data;
    dst2.hResource = &dst_data;
    CHECK(funcs->pfnCreateResource2(device, &src2) == S_OK);
    CHECK(funcs->pfnCreateResource2(device, &dst2) == S_OK);
    D3DDDIARG_VOLUMEBLT1 vol = {
        .hSrcResource = src2.hResource, .hDstResource = dst2.hResource,
        .DstZ = 1, .SrcBox = {.Right = 2, .Bottom = 2, .Back = 1},
    };
    for (UINT i = 0; i < sizeof(flags) / sizeof(flags[0]); ++i) {
        vol.CopyFlags = flags[i];
        memset(dest, 0xa5, sizeof(dest));
        CHECK(funcs->pfnVolBlt1(device, &vol) == S_OK);
        CHECK(dest[31] == 0xa5 && dest[32] == 0x42 && dest[48] == 0x42 && dest[56] == 0xa5);
    }
    vol.CopyFlags = 0x80;
    CHECK(funcs->pfnVolBlt1(device, &vol) == D3DERR_NOTAVAILABLE);
    vol.CopyFlags = 0;
    CHECK(funcs->pfnDestroyResource(device, src2.hResource) == S_OK);
    CHECK(funcs->pfnDestroyResource(device, dst2.hResource) == S_OK);

    src2.hResource = &src_data;
    src2.Flags.Value = 0;
    src2.Flags.VertexBuffer = 1;
    src2.Format = D3DDDIFMT_VERTEXDATA;
    dst2 = src2;
    dst2.pSurfList = &dst_data;
    dst2.hResource = &dst_data;
    src_data.Width = sizeof(source);
    dst_data.Width = sizeof(dest);
    CHECK(funcs->pfnCreateResource2(device, &src2) == S_OK);
    CHECK(funcs->pfnCreateResource2(device, &dst2) == S_OK);
    D3DDDIARG_BUFFERBLT1 buf = {
        .hSrcResource = src2.hResource, .hDstResource = dst2.hResource,
        .Offset = 7, .SrcRange = {.Offset = 3, .Size = 9},
    };
    for (UINT i = 0; i < sizeof(flags) / sizeof(flags[0]); ++i) {
        buf.CopyFlags = flags[i];
        memset(dest, 0xa5, sizeof(dest));
        CHECK(funcs->pfnBufBlt1(device, &buf) == S_OK);
        CHECK(dest[6] == 0xa5 && dest[7] == 0x42 && dest[15] == 0x42 && dest[16] == 0xa5);
    }
    buf.CopyFlags = 0x80;
    CHECK(funcs->pfnBufBlt1(device, &buf) == D3DERR_NOTAVAILABLE);
    buf.CopyFlags = 0;
    CHECK(funcs->pfnDestroyResource(device, src2.hResource) == S_OK);
    CHECK(funcs->pfnDestroyResource(device, dst2.hResource) == S_OK);
#endif
#if OSVGPU_INTERNAL_D3D9_HAL
    CHECK(funcs->pfnFlush1(device, 0) == S_OK);
#else
    CHECK(funcs->pfnFlush(device) == S_OK);
#endif
    return 0;
}

#if OSVGPU_INTERNAL_D3D9_HAL
/* Occlusion queries need draws that are really submitted, so this device has
 * room for draw packets, takes the driver's own allocations (shader programs,
 * the vertex buffer, the report ring) and loads the shader compiler beside the
 * driver. The "GPU" writes each counted draw's report as it is submitted. */
enum { OWN_ALLOCATIONS = 56, OWN_FIRST = 100 };
static struct { void *pages; UINT bytes; BOOL live; osvgpu_umd_resource_desc desc; }
    own[OWN_ALLOCATIONS];
/* The level copies submitted, each with its two allocations and the number of
 * draws submitted before it. */
enum { LEVEL_COPIES = 32 };
static struct {
    UINT bytes, allocations, draws_before;
    D3DDDI_ALLOCATIONLIST from, to;
    osvgpu_wddm_level_source_copy packet; /* level 0's is the shorter form */
} level_copy[LEVEL_COPIES];
static unsigned level_copy_count, failing_level_copy; /* 1-based, 0 never */
static unsigned own_count, ring_frees;
static D3DKMT_HANDLE ring_handle;
static BYTE draw_commands[65536] __attribute__((aligned(8)));
static D3DDDI_ALLOCATIONLIST draw_list[16];
static unsigned plain_draws, counted_draws, copies;
static UINT64 next_samples;
static BOOL lose_samples;
static HRESULT draw_status, ring_signal_status;
static unsigned ring_signals;
static BOOL signal_at_once;
static UINT last_report_offset, last_counted_operation, last_counted_allocations;

static HRESULT APIENTRY draw_context(HANDLE device, D3DDDICB_CREATECONTEXT *args)
{
    const HRESULT status = create_context(device, args);
    args->pCommandBuffer = (void *)draw_commands;
    args->CommandBufferSize = sizeof(draw_commands);
    args->pAllocationList = draw_list;
    args->AllocationListSize = sizeof(draw_list) / sizeof(draw_list[0]);
    return status;
}

static HRESULT APIENTRY draw_allocate(HANDLE device, D3DDDICB_ALLOCATE *args)
{
    if (args->hResource)
        return allocate_target(device, args);
    D3DDDI_ALLOCATIONINFO2 *info = args->pAllocationInfo2;
    const osvgpu_umd_resource_desc *desc = info->pPrivateDriverData;
    if (args->NumAllocations != 1 || !desc || own_count == OWN_ALLOCATIONS ||
        desc->user_address != (UINT64)(ULONG_PTR)info->pSystemMem)
        return E_UNEXPECTED;
    own[own_count].pages = (void *)(UINT_PTR)info->pSystemMem;
    own[own_count].bytes = desc->allocation_bytes;
    own[own_count].desc = *desc;
    own[own_count].live = TRUE;
    info->hAllocation = OWN_FIRST + own_count++;
    record_allocation(info->hAllocation, desc, info->PrivateDriverDataSize);
    return S_OK;
}

static HRESULT release_own(UINT count, const D3DKMT_HANDLE *handles)
{
    const UINT index = count == 1 && handles ? handles[0] - OWN_FIRST : OWN_ALLOCATIONS;
    if (index >= own_count || !own[index].live)
        return E_UNEXPECTED;
    own[index].live = FALSE;
    if (handles[0] == ring_handle)
        ++ring_frees;
    return S_OK;
}

static HRESULT APIENTRY draw_deallocate(HANDLE device, const D3DDDICB_DEALLOCATE *args)
{
    return args->hResource ? deallocate_target(device, args) :
        release_own(args->NumAllocations, args->HandleList);
}

static HRESULT APIENTRY draw_deallocate2(HANDLE device, const D3DDDICB_DEALLOCATE2 *args)
{
    if (args->hResource == &runtime_texture)
        return args->Flags.SynchronousDestroy ? S_OK : E_UNEXPECTED;
    return args->hResource ? deallocate_synchronously(device, args) :
        release_own(args->NumAllocations, args->HandleList);
}

static HRESULT APIENTRY draw_resident(HANDLE device, D3DDDI_MAKERESIDENT *args)
{
    (void)device;
    args->PagingFenceValue = 0;
    return S_OK;
}

static HRESULT APIENTRY draw_lock(HANDLE device, D3DDDICB_LOCK *args)
{
    (void)device;
    if (args->hAllocation == 4 && texture_pages) {
        args->pData = texture_pages;
        return S_OK;
    }
    const UINT index = args->hAllocation - OWN_FIRST;
    if (index >= own_count || !own[index].live)
        return E_UNEXPECTED;
    args->pData = own[index].pages;
    return S_OK;
}

static HRESULT APIENTRY draw_unlock(HANDLE device, const D3DDDICB_UNLOCK *args)
{
    (void)device; (void)args;
    return S_OK;
}

static HRESULT APIENTRY draw_signal(HANDLE device,
                                    const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECT2 *args)
{
    (void)device;
    ++ring_signals;
    if (!args->Flags.EnqueueCpuEvent || !args->CpuEventHandle)
        return E_UNEXPECTED;
    if (SUCCEEDED(ring_signal_status)) {
        query_event = args->CpuEventHandle;
        if (signal_at_once)
            SetEvent(query_event);
    }
    return ring_signal_status;
}

/* While capturing, what each submitted draw holds, in submission order: its
 * vertex count, topology and stride, and for each vertex the number written in
 * its diffuse colour and, where it is carried, in its second colour (card #308). */
enum { CAPTURED_PARTS = 8, CAPTURED_VERTICES = 8192 };
static BOOL capturing;
static UINT parts, part_vertices[CAPTURED_PARTS], part_topology[CAPTURED_PARTS],
    part_stride[CAPTURED_PARTS], captured;
static UINT captured_diffuse[CAPTURED_VERTICES], captured_second[CAPTURED_VERTICES];
/* The first float of the third attribute (a textured or combiner vertex's u), and
 * the handle a textured part samples, 0 for an untextured one. */
static float captured_u[CAPTURED_VERTICES];
static UINT part_texture[CAPTURED_PARTS];

static UINT colour_number(const float *colour)
{
    return (UINT)(colour[0] * 255.0f + 0.5f) << 16 |
        (UINT)(colour[1] * 255.0f + 0.5f) << 8 | (UINT)(colour[2] * 255.0f + 0.5f);
}

static void capture_part(const struct osvgpu_wddm_draw *sent)
{
    const UINT index = draw_list[sent->buffers[0].allocation].hAllocation - OWN_FIRST;
    const UINT stride = sent->buffers[0].stride;
    if (parts == CAPTURED_PARTS || index >= own_count ||
        captured + sent->count > CAPTURED_VERTICES ||
        (UINT64)sent->count * stride > own[index].bytes) {
        unexpected_callback = TRUE;
        return;
    }
    const struct osvgpu_wddm_textured_draw *textured = (const void *)sent;
    part_texture[parts] = sent->operation == OSVGPU_WDDM_COMMAND_TEXTURED_DRAW ?
        draw_list[textured->textures.allocations[1][0]].hAllocation : 0;
    part_vertices[parts] = sent->count;
    part_topology[parts] = sent->topology;
    part_stride[parts++] = stride;
    for (UINT i = 0; i < sent->count; ++i, ++captured) {
        const BYTE *vertex = (const BYTE *)own[index].pages + (size_t)i * stride;
        captured_diffuse[captured] = colour_number((const float *)(vertex + 16));
        captured_second[captured] = stride >= 80 ?
            colour_number((const float *)(vertex + 64)) : 0;
        if (stride >= 48)
            memcpy(&captured_u[captured], vertex + 32, sizeof(float));
    }
}

_Static_assert((int)OWN_FIRST + (int)OWN_ALLOCATIONS <= (int)RECORDS, "a record per handle");
static unsigned validated_draws, textured_validated, backed_draws, refused_draws;

/* The shared check the miniport runs on a draw packet, with the allocations it
 * would see: for a counted draw the packet inside, and the list without the
 * report allocation at its end. As both miniport draw paths do first, a draw
 * with a tiled backing loses that flag and the backing at the end of its list.
 * The miniport's own checks around this one are not run here. */
static void validate_sent(const void *packet, UINT bytes, UINT operation, UINT listed)
{
    static union {
        struct osvgpu_wddm_draw plain;
        struct osvgpu_wddm_textured_draw textured;
    } copy;
    struct osvgpu_draw_allocation views[sizeof(draw_list) / sizeof(draw_list[0])];
    const BOOL textured = operation == OSVGPU_WDDM_COMMAND_TEXTURED_DRAW;
    if (bytes != (textured ? sizeof(copy.textured) : sizeof(copy.plain))) {
        fprintf(stderr, "draw packet refused: operation %u, %u bytes\n", operation, bytes);
        ++refused_draws;
        return;
    }
    memcpy(&copy, packet, bytes);
    if (copy.plain.flags & OSVGPU_DRAW_BATCHED_BACKING) {
        copy.plain.flags &= ~OSVGPU_DRAW_BATCHED_BACKING;
        if (listed)
            --listed;
        ++backed_draws;
    }
    if (!listed || listed > sizeof(views) / sizeof(views[0])) {
        fprintf(stderr, "draw packet refused: %u allocations listed\n", listed);
        ++refused_draws;
        return;
    }
    for (UINT i = 0; i < listed; ++i) {
        const D3DKMT_HANDLE handle = draw_list[i].hAllocation;
        if (handle >= RECORDS || !records[handle].bytes ||
            (handle >= OWN_FIRST && !own[handle - OWN_FIRST].live)) {
            fprintf(stderr, "draw lists allocation %u of %u, handle %u, with no record\n",
                    i, listed, (unsigned)handle);
            ++refused_draws;
            return;
        }
        views[i] = records[handle];
    }
    uint32_t reason = 0;
    const int result = textured ?
        osvgpu_textured_draw_validate(&copy.textured, bytes, views, listed, &reason) :
        osvgpu_draw_validate(&copy.plain, views, listed, &reason);
    if (result) {
        fprintf(stderr, "draw packet refused: operation %u, result %d, reason %u\n",
                operation, result, (unsigned)reason);
        ++refused_draws;
        return;
    }
    ++validated_draws;
    textured_validated += textured;
}

static HRESULT APIENTRY draw_render(HANDLE device, D3DDDICB_RENDER *args)
{
    (void)device;
    const UINT *header = (const UINT *)draw_commands;
    args->pNewCommandBuffer = (void *)draw_commands;
    args->NewCommandBufferSize = sizeof(draw_commands);
    args->pNewAllocationList = draw_list;
    args->NewAllocationListSize = sizeof(draw_list) / sizeof(draw_list[0]);
    if (header[0] != OSVGPU_WDDM_COMMAND_MAGIC || header[2] != args->CommandLength) {
        unexpected_callback = TRUE;
        return E_UNEXPECTED;
    }
    if (header[3] == OSVGPU_WDDM_COMMAND_COPY_COLOR) {
        ++copies;
        return S_OK;
    }
    if (header[3] == OSVGPU_WDDM_COMMAND_COPY_COLOR_LEVEL) {
        if (level_copy_count == LEVEL_COPIES || args->NumAllocations != 2 ||
            args->CommandLength > sizeof(level_copy[0].packet)) {
            unexpected_callback = TRUE;
            return E_UNEXPECTED;
        }
        memset(&level_copy[level_copy_count], 0, sizeof(level_copy[0]));
        level_copy[level_copy_count].bytes = args->CommandLength;
        level_copy[level_copy_count].allocations = args->NumAllocations;
        level_copy[level_copy_count].draws_before = plain_draws + counted_draws;
        level_copy[level_copy_count].from = draw_list[0];
        level_copy[level_copy_count].to = draw_list[1];
        memcpy(&level_copy[level_copy_count].packet, draw_commands, args->CommandLength);
        ++level_copy_count;
        return level_copy_count == failing_level_copy ? E_OUTOFMEMORY : S_OK;
    }
    if (header[3] == OSVGPU_WDDM_COMMAND_CLEAR_TARGET ||
        header[3] == OSVGPU_WDDM_COMMAND_CLEAR_DEPTH)
        return S_OK;
    if (header[3] == OSVGPU_WDDM_COMMAND_DRAW ||
        header[3] == OSVGPU_WDDM_COMMAND_TEXTURED_DRAW) {
        for (UINT i = 0; i < args->NumAllocations; ++i)
            if (ring_handle && draw_list[i].hAllocation == ring_handle)
                unexpected_callback = TRUE;
        ++plain_draws;
        validate_sent(draw_commands, args->CommandLength, header[3], args->NumAllocations);
        if (capturing)
            capture_part((const void *)draw_commands);
        return draw_status;
    }
    const struct osvgpu_wddm_counted_draw *counted = (const void *)draw_commands;
    const UINT *inner = (const UINT *)(draw_commands + sizeof(*counted));
    const UINT last = args->NumAllocations - 1u;
    const UINT inner_bytes = args->CommandLength - (UINT)sizeof(*counted);
    if (header[3] != OSVGPU_WDDM_COMMAND_COUNTED_DRAW || counted->reserved ||
        counted->version != OSVGPU_WDDM_COMMAND_VERSION ||
        inner[0] != OSVGPU_WDDM_COMMAND_MAGIC || inner[2] != inner_bytes ||
        !((inner[3] == OSVGPU_WDDM_COMMAND_DRAW &&
           inner_bytes == sizeof(struct osvgpu_wddm_draw)) ||
          (inner[3] == OSVGPU_WDDM_COMMAND_TEXTURED_DRAW &&
           inner_bytes == sizeof(struct osvgpu_wddm_textured_draw))) ||
        !ring_handle || draw_list[last].hAllocation != ring_handle ||
        !draw_list[last].WriteOperation || counted->report_offset % 16u ||
        counted->report_offset >= 65536u) {
        unexpected_callback = TRUE;
        return E_UNEXPECTED;
    }
    for (UINT i = 0; i < last; ++i)
        if (draw_list[i].hAllocation == ring_handle)
            unexpected_callback = TRUE;
    struct osvgpu_sample_report *report = (struct osvgpu_sample_report *)
        ((BYTE *)own[ring_handle - OWN_FIRST].pages + counted->report_offset);
    /* The driver marks the report before the GPU may write it. */
    if (report->samples != UINT64_MAX)
        unexpected_callback = TRUE;
    ++counted_draws;
    validate_sent(inner, inner_bytes, inner[3], last);
    if (capturing)
        capture_part((const void *)inner);
    last_report_offset = counted->report_offset;
    last_counted_operation = inner[3];
    last_counted_allocations = args->NumAllocations;
    if (SUCCEEDED(draw_status) && !lose_samples)
        report->samples = next_samples;
    return draw_status;
}

static HRESULT issue(const D3DDDI_DEVICEFUNCS *funcs, HANDLE device, HANDLE query, BOOL begin)
{
    D3DDDIARG_ISSUEQUERY args = {.hQuery = query};
    if (begin)
        args.Flags.Begin = 1;
    else
        args.Flags.End = 1;
    return funcs->pfnIssueQuery(device, &args);
}

/* The result of a finished query, or the failure's HRESULT negated into the
 * high half, which no count of these draws reaches. */
static UINT64 samples_of(const D3DDDI_DEVICEFUNCS *funcs, HANDLE device, HANDLE query)
{
    UINT value = 0x5a5a5a5a;
    const D3DDDIARG_GETQUERYDATA get = {.hQuery = query, .pData = &value};
    const HRESULT status = funcs->pfnGetQueryData(device, &get);
    return status == S_OK ? value : (UINT64)(UINT)status << 32;
}

/* Whether the pixel shader of the submitted draw is the one the compiler beside
 * the driver makes of this stage, which may read D3DTA_SPECULAR, with the
 * specular colour added where added is set (and, with tested, the alpha test
 * behind it): the bytes of the image are compared. The stage has to add or read
 * the specular colour: its shader is compiled with that input. */
static BOOL stage_pixel_shader(const struct osvgpu_wddm_draw *sent, BOOL added,
    uint32_t color_op, uint32_t color1, uint32_t color2, uint32_t alpha_op,
    uint32_t alpha1, uint32_t alpha2, BOOL tested)
{
    static const struct osvgpu_compiler_signature
        in[] = {{0, 1, 0xf}, {0, 2, 0xf}, {0, 3, 0xf}, {0, 4, 0xf}, {0, 5, 0xf}},
        out[] = {{0, 0, 0xf}};
    const uint32_t color[3] = {0, color1, color2}, alpha[3] = {0, alpha1, alpha2};
    osvgpu_d3d9_combiner key;
    if (!osvgpu_d3d9_combiner_make_from(color_op, color, alpha_op, alpha,
            D3DTA_SPECULAR, &key))
        return FALSE;
    key.specular = added ? 1 : 0;
    unsigned test_dwords;
    const uint32_t *test = osvgpu_d3d9_combiner_alpha_test(&key, &test_dwords);
    uint32_t code[OSVGPU_D3D9_COMBINER_TOKENS];
    const UINT dwords = osvgpu_d3d9_combiner_ps(&key, 0, tested ? test : NULL,
        tested ? test_dwords : 0, code);
    const HMODULE module = GetModuleHandleW(L"osvgpu-shader-compiler.dll");
    if (!module) return FALSE; /* the driver has loaded it by its first draw */
    FARPROC a = GetProcAddress(module, "osvgpu_compiler_compile");
    FARPROC b = GetProcAddress(module, "osvgpu_compiler_free");
    osvgpu_compiler_compile_fn compile;
    osvgpu_compiler_free_fn release;
    if (!a || !b) return FALSE;
    memcpy(&compile, &a, sizeof(compile));
    memcpy(&release, &b, sizeof(release));
    const struct osvgpu_compile_request request = {
        .size = sizeof(request), .abi = OSVGPU_COMPILER_ABI,
        .stage = OSVGPU_SHADER_PIXEL, .sm = 89, .dwords = dwords, .code = code,
        .inputs = in, .input_count = tested ? 5u : 4u, .outputs = out,
        .output_count = 1,
        .flags = OSVGPU_COMPILE_BOUND_CBUFS | OSVGPU_COMPILE_BOUND_TEXTURES |
            OSVGPU_COMPILE_ZERO_BASED_VERTEX_ID | OSVGPU_COMPILE_BUFFER_LOADS,
    };
    struct osvgpu_compiled_program program = {
        .size = sizeof(program), .abi = OSVGPU_COMPILER_ABI};
    char error[256] = {0};
    if (compile(&request, &program, error, sizeof(error))) return FALSE;
    const UINT index = draw_list[sent->ps].hAllocation - OWN_FIRST;
    const BYTE *image = index < own_count ? own[index].pages : NULL;
    const BOOL same = image && program.code && sent->ps_bytes == program.code_bytes &&
        own[index].bytes >= OSVGPU_SHADER_HEADER_BYTES + program.code_bytes &&
        !memcmp(image, program.sph, OSVGPU_SHADER_HEADER_BYTES) &&
        !memcmp(image + OSVGPU_SHADER_HEADER_BYTES, program.code, program.code_bytes);
    release(&program);
    return same;
}

/* The same with the specular colour added. */
static BOOL specular_pixel_shader(const struct osvgpu_wddm_draw *sent,
    uint32_t color_op, uint32_t color1, uint32_t color2, uint32_t alpha_op,
    uint32_t alpha1, uint32_t alpha2, BOOL tested)
{
    return stage_pixel_shader(sent, TRUE, color_op, color1, color2, alpha_op,
        alpha1, alpha2, tested);
}

static int set_stage_state(const D3DDDI_DEVICEFUNCS *funcs, HANDLE device, UINT stage,
                           D3DDDITEXTURESTAGESTATETYPE state, DWORD value)
{
    const D3DDDIARG_TEXTURESTAGESTATE args = {stage, state, value};
    CHECK(funcs->pfnSetTextureStageState(device, &args) == S_OK);
    return 0;
}

static int set_render_state(const D3DDDI_DEVICEFUNCS *funcs, HANDLE device,
                            D3DDDIRENDERSTATETYPE state, UINT value);
static const float *submitted_vertex(const struct osvgpu_wddm_draw *sent, UINT vertex,
                                     UINT offset);
static BOOL four_bytes(const float *got, UINT r, UINT g, UINT b, UINT a);
static BOOL attribute_at(const struct osvgpu_wddm_draw *sent, UINT i);

/* Whether the last draw is the plain one of the diffuse colour, `stride` bytes a
 * vertex, holding check_specular's first diffuse colour. */
static BOOL plain_diffuse_draw(const struct osvgpu_wddm_draw *sent, UINT stride)
{
    return sent->operation == OSVGPU_WDDM_COMMAND_DRAW &&
        sent->attribute_count == (stride == 48 ? 3u : 2u) &&
        sent->buffers[0].stride == stride &&
        four_bytes(submitted_vertex(sent, 0, 16), 0x40, 0x20, 0x10, 0x80);
}

/* Whether it is the combiner's draw, `stride` bytes a vertex, with the second
 * colour carried. */
static BOOL second_colour_draw(const struct osvgpu_wddm_draw *sent, UINT stride)
{
    return sent->operation == OSVGPU_WDDM_COMMAND_DRAW &&
        sent->attribute_count == (stride == 96 ? 6u : 5u) &&
        sent->buffers[0].stride == stride &&
        four_bytes(submitted_vertex(sent, 0, 64), 0xc0, 0xa0, 0x60, 0x01);
}

/* The limits of the untextured specular argument (card #292). The state on entry
 * and exit: no texture, stage 1 off, the add off, colour and alpha SELECTARG1 of
 * the second colour; `words` are the three vertices of both_decl. */
static int check_specular_limits(HANDLE device, const D3DDDI_DEVICEFUNCS *funcs,
    HANDLE texture, HANDLE both_decl, const UINT *words)
{
    const struct osvgpu_wddm_draw *sent = (const void *)draw_commands;
    static UINT many[2049 * 8];
    for (UINT i = 0; i < 2049; ++i)
        memcpy(many + 8 * i, words + 8 * (i % 3), 32);
    D3DDDIARG_SETSTREAMSOURCEUM source = {.Stride = 32};
    CHECK(funcs->pfnSetStreamSourceUm(device, &source, many) == S_OK);
    D3DDDIARG_DRAWPRIMITIVE2 draw = {.PrimitiveType = D3DPT_TRIANGLELIST};
    /* Without the alpha test and with it: up to 819 (682) vertices fit at 80
     * (96) bytes in one draw. A list takes multiples of three. Past that it is
     * drawn in several such draws (card #308), including draws beyond 2048 vertices. `last` is the last part's vertex count. */
    const struct { UINT vertices, parts, last; } sizes[2][5] = {
        {{819, 1, 819}, {822, 2, 3}, {1638, 2, 819}, {2046, 3, 408}, {2049, 3, 411}},
        {{681, 1, 681}, {684, 2, 3}, {1368, 3, 6}, {2046, 4, 3}, {2049, 4, 6}},
    };
    for (UINT test = 0; test < 2; ++test) {
        CHECK(set_render_state(funcs, device, D3DDDIRS_ALPHATESTENABLE, test) == 0);
        for (UINT i = 0; i < 5; ++i) {
            draw.PrimitiveCount = sizes[test][i].vertices / 3;
            const UINT stride = test ? 96 : 80, split = sizes[test][i].parts;
            const unsigned before = plain_draws;
            const HRESULT drawn = funcs->pfnDrawPrimitive2(device, &draw);
            CHECK(drawn == (split ? S_OK : D3DERR_NOTAVAILABLE));
            CHECK(plain_draws == before + split);
            if (split)
                CHECK(second_colour_draw(sent, stride) &&
                      sent->count == sizes[test][i].last);
        }
    }
    /* A second colour past the stride is still drawn as the diffuse colour, in
     * one draw of up to 2048 vertices (1365 with an alpha test, in parts past
     * that since card #356). */
    source.Stride = 22;
    CHECK(funcs->pfnSetStreamSourceUm(device, &source, many) == S_OK);
    draw.PrimitiveCount = 455;
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(plain_diffuse_draw(sent, 48) && sent->count == 1365);
    draw.PrimitiveCount = 456;
    const unsigned fallback_before = plain_draws;
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK &&
          plain_draws == fallback_before + 2);
    /* At this stride a later vertex's bytes are not the pattern's diffuse
     * colour, so only the last part's shape is looked at. */
    CHECK(sent->operation == OSVGPU_WDDM_COMMAND_DRAW &&
          sent->attribute_count == 3 && sent->buffers[0].stride == 48 && sent->count == 3);
    CHECK(set_render_state(funcs, device, D3DDDIRS_ALPHATESTENABLE, 0) == 0);
    draw.PrimitiveCount = 682;
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(plain_diffuse_draw(sent, 32) && sent->count == 2046);
    source.Stride = 32;
    CHECK(funcs->pfnSetStreamSourceUm(device, &source, many) == S_OK);
    CHECK(set_render_state(funcs, device, D3DDDIRS_ALPHATESTENABLE, 0) == 0);
    /* With the add on, and with a texture bound, whether or not the stage
     * samples it, a draw past one draw's capacity is drawn in parts too (card
     * #356; refused until then). */
    for (UINT bound = 0; bound < 2; ++bound) {
        CHECK(funcs->pfnSetTexture(device, 0, bound ? texture : NULL) == S_OK);
        CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, !bound) == 0);
        draw.PrimitiveCount = 273;
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
        CHECK(second_colour_draw(sent, 80));
        draw.PrimitiveCount = 274;
        const unsigned bound_before = plain_draws;
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK &&
              plain_draws == bound_before + 2);
        CHECK(second_colour_draw(sent, 80) && sent->count == 3);
    }
    CHECK(funcs->pfnSetTexture(device, 0, NULL) == S_OK);
    CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, 0) == 0);
    /* A second colour that ends past the stride: 22 holds the diffuse colour
     * (at 16) and not the second (at 20). */
    draw.PrimitiveCount = 1;
    source.Stride = 22;
    CHECK(funcs->pfnSetStreamSourceUm(device, &source, many) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(plain_diffuse_draw(sent, 32));
    CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, 1) == 0);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == E_INVALIDARG);
    CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, 0) == 0);
    CHECK(funcs->pfnSetTexture(device, 0, texture) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == E_INVALIDARG);
    CHECK(funcs->pfnSetTexture(device, 0, NULL) == S_OK);
    /* A stride that does not hold the diffuse colour either stays an error. */
    source.Stride = 18;
    CHECK(funcs->pfnSetStreamSourceUm(device, &source, many) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == E_INVALIDARG);
    source.Stride = 32;
    CHECK(funcs->pfnSetStreamSourceUm(device, &source, words) == S_OK);

    /* A vertex without a diffuse colour was refused untextured; where the stage
     * reads the second colour it now draws, with white for the diffuse one, in
     * parts like any other. */
    const D3DDDIVERTEXELEMENT second_only[] = {
        {0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITIONT, 0},
        {0, 20, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 1},
    };
    D3DDDIARG_CREATEVERTEXSHADERDECL bare = {.NumVertexElements = 2};
    CHECK(funcs->pfnCreateVertexShaderDecl(device, &bare, second_only) == S_OK);
    CHECK(funcs->pfnSetVertexShaderDecl(device, bare.ShaderHandle) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(second_colour_draw(sent, 80) &&
          four_bytes(submitted_vertex(sent, 0, 16), 0xff, 0xff, 0xff, 0xff));
    CHECK(funcs->pfnSetStreamSourceUm(device, &source, many) == S_OK);
    draw.PrimitiveCount = 274;
    const unsigned white_before = plain_draws;
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK &&
          plain_draws == white_before + 2);
    CHECK(sent->count == 3 && sent->buffers[0].stride == 80 &&
          four_bytes(submitted_vertex(sent, 0, 16), 0xff, 0xff, 0xff, 0xff));
    CHECK(funcs->pfnSetStreamSourceUm(device, &source, words) == S_OK);
    CHECK(funcs->pfnSetVertexShaderDecl(device, both_decl) == S_OK);
    CHECK(funcs->pfnDeleteVertexShaderDecl(device, bare.ShaderHandle) == S_OK);
    return 0;
}

/* D3DTA_SPECULAR as a stage argument (card #268). Called from check_specular with
 * its vertex (diffuse and specular colours and coordinates, 32 bytes), a texture
 * bound, specular on and the stage SELECTARG1 of the texel, colour and alpha.
 * plain_decl has no second colour. Leaves all of that as it found it. */
static int check_specular_argument(HANDLE device, const D3DDDI_DEVICEFUNCS *funcs,
    HANDLE texture, HANDLE both_decl, HANDLE plain_decl, const UINT *words)
{
    const struct osvgpu_wddm_draw *sent = (const void *)draw_commands;
    const D3DDDIARG_DRAWPRIMITIVE2 draw = {.PrimitiveType = D3DPT_TRIANGLELIST,
                                           .PrimitiveCount = 1};
    CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_COLOROP, D3DTOP_MODULATE) == 0);
    CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_COLORARG2, D3DTA_SPECULAR) == 0);
    /* With D3DRS_SPECULARENABLE off the colour is read and not added, and the
     * vertex carries it. */
    CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, 0) == 0);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(sent->operation == OSVGPU_WDDM_COMMAND_TEXTURED_DRAW &&
          sent->attribute_count == 5 && sent->buffers[0].stride == 80 &&
          attribute_at(sent, 4));
    CHECK(four_bytes(submitted_vertex(sent, 1, 16), 0x40, 0x20, 0x11, 0x80));
    CHECK(four_bytes(submitted_vertex(sent, 1, 64), 0xc0, 0xa0, 0x61, 0x01));
    CHECK(stage_pixel_shader(sent, FALSE, D3DTOP_MODULATE, D3DTA_TEXTURE,
        D3DTA_SPECULAR, D3DTOP_SELECTARG1, D3DTA_TEXTURE, 0, FALSE));
    CHECK(!stage_pixel_shader(sent, TRUE, D3DTOP_MODULATE, D3DTA_TEXTURE,
        D3DTA_SPECULAR, D3DTOP_SELECTARG1, D3DTA_TEXTURE, 0, FALSE));
    const D3DKMT_HANDLE read_ps = draw_list[sent->ps].hAllocation;
    /* On: read and added. */
    CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, 1) == 0);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(sent->attribute_count == 5 && sent->buffers[0].stride == 80 &&
          draw_list[sent->ps].hAllocation != read_ps);
    CHECK(stage_pixel_shader(sent, TRUE, D3DTOP_MODULATE, D3DTA_TEXTURE,
        D3DTA_SPECULAR, D3DTOP_SELECTARG1, D3DTA_TEXTURE, 0, FALSE));
    /* The alpha test behind a stage that only reads it. */
    CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, 0) == 0);
    CHECK(set_render_state(funcs, device, D3DDDIRS_ALPHATESTENABLE, 1) == 0);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(sent->attribute_count == 6 && sent->buffers[0].stride == 96 &&
          attribute_at(sent, 4) && attribute_at(sent, 5));
    CHECK(four_bytes(submitted_vertex(sent, 2, 64), 0xc0, 0xa0, 0x62, 0x01));
    const float *test = submitted_vertex(sent, 2, 80);
    CHECK(test[0] == 5.0f && test[1] == 0.0f && test[2] == 0.0f && test[3] == 1.0f);
    CHECK(stage_pixel_shader(sent, FALSE, D3DTOP_MODULATE, D3DTA_TEXTURE,
        D3DTA_SPECULAR, D3DTOP_SELECTARG1, D3DTA_TEXTURE, 0, TRUE));
    CHECK(set_render_state(funcs, device, D3DDDIRS_ALPHATESTENABLE, 0) == 0);
    /* Read by the alpha operation alone. */
    CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_COLOROP, D3DTOP_SELECTARG1) == 0);
    CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_ALPHAARG1, D3DTA_SPECULAR) == 0);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(sent->operation == OSVGPU_WDDM_COMMAND_TEXTURED_DRAW &&
          sent->attribute_count == 5 && sent->buffers[0].stride == 80);
    CHECK(stage_pixel_shader(sent, FALSE, D3DTOP_SELECTARG1, D3DTA_TEXTURE, 0,
        D3DTOP_SELECTARG1, D3DTA_SPECULAR, 0, FALSE));
    /* Colour and alpha both from it: nothing is sampled. */
    CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_COLORARG1, D3DTA_SPECULAR) == 0);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(sent->operation == OSVGPU_WDDM_COMMAND_DRAW && sent->attribute_count == 5 &&
          sent->buffers[0].stride == 80 &&
          four_bytes(submitted_vertex(sent, 0, 64), 0xc0, 0xa0, 0x60, 0x01));
    CHECK(stage_pixel_shader(sent, FALSE, D3DTOP_SELECTARG1, D3DTA_SPECULAR, 0,
        D3DTOP_SELECTARG1, D3DTA_SPECULAR, 0, FALSE));
    /* A stride that ends inside the specular colour. */
    D3DDDIARG_SETSTREAMSOURCEUM source = {.Stride = 22};
    CHECK(funcs->pfnSetStreamSourceUm(device, &source, words) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == E_INVALIDARG);
    source.Stride = 32;
    CHECK(funcs->pfnSetStreamSourceUm(device, &source, words) == S_OK);

    /* Stage one terminates on its missing texture. Stage zero still needs
     * the declared specular colour when its argument references it. */
    const D3DDDIVERTEXELEMENT float_second[] = {
        {0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITIONT, 0},
        {0, 16, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_COLOR, 1},
    };
    D3DDDIARG_CREATEVERTEXSHADERDECL typed = {.NumVertexElements = 2};
    CHECK(funcs->pfnCreateVertexShaderDecl(device, &typed, float_second) == S_OK);
    for (UINT on = 0; on < 2; ++on) {
        CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, on) == 0);
        CHECK(set_stage_state(funcs, device, 1, D3DDDITSS_COLOROP, D3DTOP_MODULATE) == 0);
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
        CHECK(set_stage_state(funcs, device, 1, D3DDDITSS_COLOROP, D3DTOP_DISABLE) == 0);
        CHECK(funcs->pfnSetVertexShaderDecl(device, plain_decl) == S_OK);
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == D3DERR_NOTAVAILABLE);
        CHECK(funcs->pfnSetVertexShaderDecl(device, typed.ShaderHandle) == S_OK);
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == D3DERR_NOTAVAILABLE);
        CHECK(funcs->pfnSetVertexShaderDecl(device, both_decl) == S_OK);
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    }
    CHECK(funcs->pfnDeleteVertexShaderDecl(device, typed.ShaderHandle) == S_OK);

    /* A source past D3DTA_SPECULAR stays refused with a texture bound and a
     * second colour: D3DTA_TEMP and the stage constant (card #292, the gap the
     * review of #268 named). */
    const UINT beyond[] = {D3DTA_TEMP, D3DTA_CONSTANT};
    for (UINT i = 0; i < 2; ++i) {
        CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_COLORARG1, beyond[i]) == 0);
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == D3DERR_NOTAVAILABLE);
    }
    CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_COLORARG1, D3DTA_SPECULAR) == 0);

    /* With no texture bound (card #292) a stage that reads the argument and no
     * texture runs: here colour and alpha are the second colour's, and the add
     * puts it on again where it is on. */
    CHECK(funcs->pfnSetTexture(device, 0, NULL) == S_OK);
    for (UINT on = 0; on < 2; ++on) {
        CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, on) == 0);
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
        CHECK(sent->operation == OSVGPU_WDDM_COMMAND_DRAW && sent->attribute_count == 5 &&
              sent->buffers[0].stride == 80 &&
              four_bytes(submitted_vertex(sent, 0, 64), 0xc0, 0xa0, 0x60, 0x01));
        CHECK(stage_pixel_shader(sent, on != 0, D3DTOP_SELECTARG1, D3DTA_SPECULAR, 0,
            D3DTOP_SELECTARG1, D3DTA_SPECULAR, 0, FALSE));
    }
    CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, 0) == 0);
    CHECK(check_specular_limits(device, funcs, texture, both_decl, words) == 0);
    /* A product with the diffuse colour. */
    CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, 0) == 0);
    CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_COLOROP, D3DTOP_MODULATE) == 0);
    CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_COLORARG1, D3DTA_DIFFUSE) == 0);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(stage_pixel_shader(sent, FALSE, D3DTOP_MODULATE, D3DTA_DIFFUSE,
        D3DTA_SPECULAR, D3DTOP_SELECTARG1, D3DTA_SPECULAR, 0, FALSE));
    /* Three that stay the plain draw of the diffuse colour, as before: a stage
     * that also reads the missing texture, stage 1 on, and a vertex without a
     * second colour. */
    CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_COLORARG1, D3DTA_TEXTURE) == 0);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(sent->operation == OSVGPU_WDDM_COMMAND_DRAW && sent->attribute_count == 2 &&
          sent->buffers[0].stride == 32);
    /* With the add on that one puts the second colour on the diffuse one. */
    CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, 1) == 0);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(specular_pixel_shader(sent, D3DTOP_SELECTARG1, D3DTA_DIFFUSE, D3DTA_DIFFUSE,
        D3DTOP_SELECTARG1, D3DTA_DIFFUSE, D3DTA_DIFFUSE, FALSE));
    CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, 0) == 0);
    CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_COLORARG1, D3DTA_DIFFUSE) == 0);
    CHECK(set_stage_state(funcs, device, 1, D3DDDITSS_COLOROP, D3DTOP_MODULATE) == 0);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(sent->operation == OSVGPU_WDDM_COMMAND_DRAW && sent->attribute_count == 5 &&
          sent->buffers[0].stride == 80);
    CHECK(set_stage_state(funcs, device, 1, D3DDDITSS_COLOROP, D3DTOP_DISABLE) == 0);
    CHECK(funcs->pfnSetVertexShaderDecl(device, plain_decl) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(sent->operation == OSVGPU_WDDM_COMMAND_DRAW && sent->attribute_count == 2);
    CHECK(funcs->pfnSetVertexShaderDecl(device, both_decl) == S_OK);
    CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_COLOROP, D3DTOP_SELECTARG1) == 0);
    CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_COLORARG1, D3DTA_SPECULAR) == 0);
    CHECK(funcs->pfnSetTexture(device, 0, texture) == S_OK);

    CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_COLORARG1, D3DTA_TEXTURE) == 0);
    CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_COLORARG2, D3DTA_DIFFUSE) == 0);
    CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_ALPHAARG1, D3DTA_TEXTURE) == 0);
    CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, 1) == 0);
    puts("D3D9 specular as a stage argument: vertex bytes, programs and refusals passed");
    return 0;
}

/* D3DRS_SPECULARENABLE (card #172): the packet and vertex bytes of a draw that
 * adds the specular colour, on the combiner path whatever stage 0 is, and which
 * stage its pixel shader was made from. */
static const float *submitted_vertex(const struct osvgpu_wddm_draw *sent, UINT vertex,
                                     UINT offset)
{
    const UINT index = draw_list[sent->buffers[0].allocation].hAllocation - OWN_FIRST;
    return (const float *)((const BYTE *)own[index].pages +
        (size_t)vertex * sent->buffers[0].stride + offset);
}

static BOOL four_bytes(const float *got, UINT r, UINT g, UINT b, UINT a)
{
    return got[0] == r / 255.0f && got[1] == g / 255.0f && got[2] == b / 255.0f &&
           got[3] == a / 255.0f;
}

static BOOL attribute_at(const struct osvgpu_wddm_draw *sent, UINT i)
{
    return sent->attributes[i].reg == i && sent->attributes[i].offset == 16u * i &&
           sent->attributes[i].format == DXGI_FORMAT_R32G32B32A32_FLOAT;
}

static int set_render_state(const D3DDDI_DEVICEFUNCS *funcs, HANDLE device,
                            D3DDDIRENDERSTATETYPE state, UINT value)
{
    const D3DDDIARG_RENDERSTATE args = {.State = state, .Value = value};
    CHECK(funcs->pfnSetRenderState(device, &args) == S_OK);
    return 0;
}

static int check_specular(HANDLE device, const D3DDDI_DEVICEFUNCS *funcs,
                          HANDLE restored_decl)
{
    const struct osvgpu_wddm_draw *sent = (const void *)draw_commands;
    const D3DDDIVERTEXELEMENT elements[] = {
        {0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITIONT, 0},
        {0, 16, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 0},
        {0, 20, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 1},
        {0, 24, D3DDECLTYPE_FLOAT2, 0, D3DDECLUSAGE_TEXCOORD, 0},
    };
    D3DDDIARG_CREATEVERTEXSHADERDECL both = {.NumVertexElements = 4};
    CHECK(funcs->pfnCreateVertexShaderDecl(device, &both, elements) == S_OK);
    static UINT words[3 * 8];
    for (UINT i = 0; i < 3; ++i) {
        words[8 * i + 4] = 0x80402010u + i; /* diffuse */
        words[8 * i + 5] = 0x01c0a060u + i; /* specular */
    }
    D3DDDIARG_SETSTREAMSOURCEUM source = {.Stride = 32};
    CHECK(funcs->pfnSetStreamSourceUm(device, &source, words) == S_OK);
    CHECK(funcs->pfnSetVertexShaderDecl(device, both.ShaderHandle) == S_OK);
    const D3DDDIARG_DRAWPRIMITIVE2 draw = {.PrimitiveType = D3DPT_TRIANGLELIST,
                                           .PrimitiveCount = 1};

    /* Off: the second colour is skipped and the plain packet is built. */
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(sent->operation == OSVGPU_WDDM_COMMAND_DRAW && sent->attribute_count == 2 &&
          sent->buffers[0].stride == 32);
    const D3DKMT_HANDLE plain_vs = draw_list[sent->vs].hAllocation;

    /* On: position, diffuse, coordinate, factor and the specular colour. */
    CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, 1) == 0);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(sent->operation == OSVGPU_WDDM_COMMAND_DRAW && sent->attribute_count == 5 &&
          sent->buffers[0].stride == 80);
    for (UINT i = 0; i < 5; ++i)
        CHECK(attribute_at(sent, i));
    for (UINT i = 0; i < 3; ++i) {
        CHECK(four_bytes(submitted_vertex(sent, i, 16), 0x40, 0x20, 0x10 + i, 0x80));
        CHECK(four_bytes(submitted_vertex(sent, i, 64), 0xc0, 0xa0, 0x60 + i, 0x01));
    }
    const D3DKMT_HANDLE five_vs = draw_list[sent->vs].hAllocation;
    const D3DKMT_HANDLE added_ps = draw_list[sent->ps].hAllocation;
    CHECK(five_vs != plain_vs);
    /* No texture is bound and the stage reads one: the diffuse colour. */
    CHECK(specular_pixel_shader(sent, D3DTOP_SELECTARG1, D3DTA_DIFFUSE, D3DTA_DIFFUSE,
        D3DTOP_SELECTARG1, D3DTA_DIFFUSE, D3DTA_DIFFUSE, FALSE));
    /* The comparison tells shaders apart. */
    CHECK(!specular_pixel_shader(sent, D3DTOP_SELECTARG1, D3DTA_TFACTOR,
        D3DTA_TFACTOR, D3DTOP_SELECTARG1, D3DTA_TFACTOR, D3DTA_TFACTOR, FALSE));

    /* The alpha test comes behind it, in a sixth attribute. */
    CHECK(set_render_state(funcs, device, D3DDDIRS_ALPHATESTENABLE, 1) == 0);
    CHECK(set_render_state(funcs, device, D3DDDIRS_ALPHAFUNC, D3DCMP_GREATER) == 0);
    CHECK(set_render_state(funcs, device, D3DDDIRS_ALPHAREF, 5) == 0);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(sent->attribute_count == 6 && sent->buffers[0].stride == 96 &&
          attribute_at(sent, 4) && attribute_at(sent, 5));
    CHECK(four_bytes(submitted_vertex(sent, 2, 64), 0xc0, 0xa0, 0x62, 0x01));
    const float *test = submitted_vertex(sent, 2, 80);
    CHECK(test[0] == 5.0f && test[1] == 0.0f && test[2] == 0.0f && test[3] == 1.0f);
    CHECK(draw_list[sent->vs].hAllocation != five_vs &&
          draw_list[sent->ps].hAllocation != added_ps);
    CHECK(specular_pixel_shader(sent, D3DTOP_SELECTARG1, D3DTA_DIFFUSE,
        D3DTA_DIFFUSE, D3DTOP_SELECTARG1, D3DTA_DIFFUSE, D3DTA_DIFFUSE, TRUE));
    CHECK(set_render_state(funcs, device, D3DDDIRS_ALPHATESTENABLE, 0) == 0);

    /* A stage on the combiner path already: the same vertex layout, and a shader
     * of its own beside the one without the specular colour. */
    D3DDDIARG_TEXTURESTAGESTATE stage[] = {
        {0, D3DDDITSS_COLOROP, D3DTOP_ADD},
        {0, D3DDDITSS_COLORARG1, D3DTA_DIFFUSE},
        {0, D3DDDITSS_COLORARG2, D3DTA_TFACTOR},
        {0, D3DDDITSS_ALPHAOP, D3DTOP_DISABLE},
    };
    for (UINT i = 0; i < 4; ++i)
        CHECK(funcs->pfnSetTextureStageState(device, &stage[i]) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(sent->attribute_count == 5 && sent->buffers[0].stride == 80);
    const D3DKMT_HANDLE stage_added_ps = draw_list[sent->ps].hAllocation;
    CHECK(specular_pixel_shader(sent, D3DTOP_ADD, D3DTA_DIFFUSE, D3DTA_TFACTOR,
        D3DTOP_DISABLE, 0, 0, FALSE));
    CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, 0) == 0);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(sent->attribute_count == 4 && sent->buffers[0].stride == 64);
    CHECK(draw_list[sent->ps].hAllocation != stage_added_ps &&
          draw_list[sent->vs].hAllocation != five_vs);
    CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, 1) == 0);

    /* A textured product that leaves the diffuse colour out: on the combiner
     * path the vertex keeps the diffuse colour as it is, and the stage's own
     * operations leave it out. */
    const D3DDDI_SURFACEINFO surface = {.Width = 65, .Height = 9};
    D3DDDIARG_CREATERESOURCE texture = {
        .hResource = &runtime_texture, .Pool = D3DDDIPOOL_LOCALVIDMEM,
        .Format = D3DDDIFMT_A8R8G8B8, .pSurfList = &surface, .SurfCount = 1,
        .Flags = {.Texture = 1, .NotLockable = 1},
    };
    CHECK(create_resource(funcs, device, &texture) == S_OK);
    CHECK(funcs->pfnSetTexture(device, 0, texture.hResource) == S_OK);
    stage[0].Value = D3DTOP_SELECTARG1;
    stage[1].Value = D3DTA_TEXTURE;
    stage[3].Value = D3DTOP_SELECTARG1;
    for (UINT i = 0; i < 4; ++i)
        CHECK(funcs->pfnSetTextureStageState(device, &stage[i]) == S_OK);
    const D3DDDIARG_TEXTURESTAGESTATE alpha_argument = {0, D3DDDITSS_ALPHAARG1,
                                                        D3DTA_TEXTURE};
    CHECK(funcs->pfnSetTextureStageState(device, &alpha_argument) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(sent->operation == OSVGPU_WDDM_COMMAND_TEXTURED_DRAW &&
          sent->attribute_count == 5 && sent->buffers[0].stride == 80);
    CHECK(four_bytes(submitted_vertex(sent, 1, 16), 0x40, 0x20, 0x11, 0x80));
    CHECK(four_bytes(submitted_vertex(sent, 1, 64), 0xc0, 0xa0, 0x61, 0x01));
    /* A plain product keeps its own operations. */
    CHECK(specular_pixel_shader(sent, D3DTOP_SELECTARG1, D3DTA_TEXTURE, 0,
        D3DTOP_SELECTARG1, D3DTA_TEXTURE, 0, FALSE));
    stage[0].Value = D3DTOP_MODULATE;
    CHECK(funcs->pfnSetTextureStageState(device, &stage[0]) == S_OK);
    const D3DDDIARG_TEXTURESTAGESTATE with_diffuse = {0, D3DDDITSS_COLORARG2,
                                                      D3DTA_DIFFUSE};
    CHECK(funcs->pfnSetTextureStageState(device, &with_diffuse) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(sent->operation == OSVGPU_WDDM_COMMAND_TEXTURED_DRAW &&
          specular_pixel_shader(sent, D3DTOP_MODULATE, D3DTA_TEXTURE, D3DTA_DIFFUSE,
              D3DTOP_SELECTARG1, D3DTA_TEXTURE, 0, FALSE));
    stage[0].Value = D3DTOP_SELECTARG1;
    CHECK(funcs->pfnSetTextureStageState(device, &stage[0]) == S_OK);
    /* Colour and alpha from different sources (the colour is the diffuse one,
     * the alpha is the texel's). Were add_specular to pass the colour
     * arguments as the alpha ones, it would build the shader the second
     * comparison names, not the first. */
    stage[1].Value = D3DTA_DIFFUSE;
    CHECK(funcs->pfnSetTextureStageState(device, &stage[1]) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(sent->operation == OSVGPU_WDDM_COMMAND_TEXTURED_DRAW &&
          specular_pixel_shader(sent, D3DTOP_SELECTARG1, D3DTA_DIFFUSE, 0,
              D3DTOP_SELECTARG1, D3DTA_TEXTURE, 0, FALSE) &&
          !specular_pixel_shader(sent, D3DTOP_SELECTARG1, D3DTA_DIFFUSE, 0,
              D3DTOP_SELECTARG1, D3DTA_DIFFUSE, 0, FALSE));
    stage[1].Value = D3DTA_TEXTURE;
    CHECK(funcs->pfnSetTextureStageState(device, &stage[1]) == S_OK);
    /* The same stage without specular is the textured product: three
     * attributes, with white in place of the diffuse colour. */
    CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, 0) == 0);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(sent->attribute_count == 3 && sent->buffers[0].stride == 48 &&
          four_bytes(submitted_vertex(sent, 1, 16), 0xff, 0xff, 0xff, 0xff));
    CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, 1) == 0);
    CHECK(check_specular_argument(device, funcs, texture.hResource, both.ShaderHandle,
        restored_decl, words) == 0);
    CHECK(funcs->pfnDestroyResource(device, texture.hResource) == S_OK);

    /* No diffuse colour: white, with the specular colour still read. */
    const D3DDDIVERTEXELEMENT lone[] = {elements[0], elements[2]};
    D3DDDIARG_CREATEVERTEXSHADERDECL second_only = {.NumVertexElements = 2};
    CHECK(funcs->pfnCreateVertexShaderDecl(device, &second_only, lone) == S_OK);
    CHECK(funcs->pfnSetVertexShaderDecl(device, second_only.ShaderHandle) == S_OK);
    const D3DDDIARG_TEXTURESTAGESTATE disabled = {0, D3DDDITSS_COLOROP, D3DTOP_DISABLE};
    CHECK(funcs->pfnSetTextureStageState(device, &disabled) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(sent->attribute_count == 5 &&
          four_bytes(submitted_vertex(sent, 0, 16), 0xff, 0xff, 0xff, 0xff) &&
          four_bytes(submitted_vertex(sent, 0, 64), 0xc0, 0xa0, 0x60, 0x01));
    CHECK(specular_pixel_shader(sent, D3DTOP_SELECTARG1, D3DTA_DIFFUSE,
        D3DTA_DIFFUSE, D3DTOP_SELECTARG1, D3DTA_DIFFUSE, D3DTA_DIFFUSE, FALSE));
    /* With no texture bound. A covered combiner that reads one is left out. A
     * stage that is not covered, and one that samples nothing with stage 1 on,
     * are refused with the specular colour and drawn as before without it. */
    static const struct {
        UINT color_op, color1, second;
        BOOL refused;
    } unbound[] = {
        {D3DTOP_ADD, D3DTA_TEXTURE, D3DTOP_DISABLE, FALSE},
        {D3DTOP_MODULATE, D3DTA_TEXTURE, D3DTOP_MODULATE, FALSE},
        {D3DTOP_SELECTARG1, D3DTA_SPECULAR, D3DTOP_MODULATE, FALSE},
        {D3DTOP_SELECTARG1, D3DTA_TEMP, D3DTOP_DISABLE, TRUE},
        {D3DTOP_PREMODULATE, D3DTA_DIFFUSE, D3DTOP_DISABLE, TRUE},
        {D3DTOP_SELECTARG1, D3DTA_DIFFUSE, D3DTOP_MODULATE, FALSE},
        {D3DTOP_SELECTARG1, D3DTA_DIFFUSE, D3DTOP_DISABLE, FALSE},
    };
    for (UINT i = 0; i < sizeof(unbound) / sizeof(unbound[0]); ++i) {
        const D3DDDIARG_TEXTURESTAGESTATE states[] = {
            {0, D3DDDITSS_COLOROP, unbound[i].color_op},
            {0, D3DDDITSS_COLORARG1, unbound[i].color1},
            {0, D3DDDITSS_COLORARG2, D3DTA_DIFFUSE},
            {0, D3DDDITSS_ALPHAOP, D3DTOP_DISABLE},
            {1, D3DDDITSS_COLOROP, unbound[i].second},
        };
        for (UINT j = 0; j < 5; ++j)
            CHECK(funcs->pfnSetTextureStageState(device, &states[j]) == S_OK);
        const HRESULT drawn = funcs->pfnDrawPrimitive2(device, &draw);
        if (drawn != (unbound[i].refused ? D3DERR_NOTAVAILABLE : S_OK) ||
            (!unbound[i].refused && unbound[i].color1==D3DTA_SPECULAR &&
             !stage_pixel_shader(sent,TRUE,D3DTOP_SELECTARG1,D3DTA_SPECULAR,0,D3DTOP_DISABLE,0,0,FALSE)) ||
            (!unbound[i].refused && unbound[i].color1!=D3DTA_SPECULAR && !specular_pixel_shader(sent, D3DTOP_SELECTARG1,
                D3DTA_DIFFUSE, D3DTA_DIFFUSE, D3DTOP_SELECTARG1, D3DTA_DIFFUSE,
                D3DTA_DIFFUSE, FALSE))) {
            printf("unbound stage %u: %08lx\n", i, (unsigned long)drawn);
            return 1;
        }
        CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, 0) == 0);
        CHECK(funcs->pfnSetVertexShaderDecl(device, both.ShaderHandle) == S_OK);
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
        CHECK(funcs->pfnSetVertexShaderDecl(device, second_only.ShaderHandle) == S_OK);
        CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, 1) == 0);
    }
    const D3DDDIARG_TEXTURESTAGESTATE second_off = {1, D3DDDITSS_COLOROP,
                                                    D3DTOP_DISABLE};
    CHECK(funcs->pfnSetTextureStageState(device, &second_off) == S_OK);
    /* The stage as it was before the table. */
    stage[0].Value = D3DTOP_DISABLE;
    stage[2].Value = D3DTA_TFACTOR;
    stage[3].Value = D3DTOP_SELECTARG1;
    for (UINT i = 0; i < 4; ++i)
        CHECK(funcs->pfnSetTextureStageState(device, &stage[i]) == S_OK);
    /* A stride that ends inside the specular colour. */
    source.Stride = 22;
    CHECK(funcs->pfnSetStreamSourceUm(device, &source, words) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == E_INVALIDARG);
    source.Stride = 32;
    CHECK(funcs->pfnSetStreamSourceUm(device, &source, words) == S_OK);

    /* A second colour of another type, or two of them, are refused with specular
     * on and skipped with it off. */
    D3DDDIVERTEXELEMENT wrong[] = {elements[0], elements[1], elements[2], elements[2]};
    wrong[2].Type = D3DDECLTYPE_FLOAT4;
    for (UINT count = 3; count <= 4; ++count) {
        D3DDDIARG_CREATEVERTEXSHADERDECL refused = {.NumVertexElements = count};
        CHECK(funcs->pfnCreateVertexShaderDecl(device, &refused, wrong) == S_OK);
        CHECK(funcs->pfnSetVertexShaderDecl(device, refused.ShaderHandle) == S_OK);
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == D3DERR_NOTAVAILABLE);
        CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, 0) == 0);
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
        CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, 1) == 0);
        CHECK(funcs->pfnDeleteVertexShaderDecl(device, refused.ShaderHandle) == S_OK);
        wrong[2].Type = D3DDECLTYPE_D3DCOLOR;
    }

    /* A vertex without a specular colour adds nothing: the plain path. */
    const D3DDDIVERTEXELEMENT first_only[] = {elements[0], elements[1]};
    D3DDDIARG_CREATEVERTEXSHADERDECL diffuse_only = {.NumVertexElements = 2};
    CHECK(funcs->pfnCreateVertexShaderDecl(device, &diffuse_only, first_only) == S_OK);
    CHECK(funcs->pfnSetVertexShaderDecl(device, diffuse_only.ShaderHandle) == S_OK);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(sent->attribute_count == 2 && sent->buffers[0].stride == 32);

    CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, 0) == 0);
    const D3DDDIARG_TEXTURESTAGESTATE modulate = {0, D3DDDITSS_COLOROP, D3DTOP_MODULATE};
    CHECK(funcs->pfnSetTextureStageState(device, &modulate) == S_OK);
    CHECK(funcs->pfnSetVertexShaderDecl(device, restored_decl) == S_OK);
    CHECK(funcs->pfnDeleteVertexShaderDecl(device, both.ShaderHandle) == S_OK);
    CHECK(funcs->pfnDeleteVertexShaderDecl(device, second_only.ShaderHandle) == S_OK);
    CHECK(funcs->pfnDeleteVertexShaderDecl(device, diffuse_only.ShaderHandle) == S_OK);
    puts("D3D9 specular colour: vertex bytes, attributes, programs and refusals passed");
    return 0;
}

/* The primitives of `n` vertices of a topology, each as the numbers of its
 * corners in drawing order; a triangle strip's every second triangle swaps its
 * first two. Returns how many. */
static UINT primitives_of(UINT topology, const UINT *v, UINT n, UINT (*out)[3])
{
    const UINT corners = topology == D3DPT_POINTLIST ? 1u :
        topology == D3DPT_LINELIST || topology == D3DPT_LINESTRIP ? 2u : 3u;
    const BOOL strip = topology == D3DPT_LINESTRIP || topology == D3DPT_TRIANGLESTRIP;
    const UINT step = strip ? 1u : corners;
    UINT count = 0;
    for (UINT i = 0; i + corners <= n; i += step, ++count) {
        for (UINT c = 0; c < 3; ++c)
            out[count][c] = c < corners ? v[i + c] : 0;
        if (topology == D3DPT_TRIANGLESTRIP && (i & 1u)) {
            out[count][0] = v[i + 1];
            out[count][1] = v[i];
        }
    }
    return count;
}

/* Whether the vertices check_parts looks at carry the second colour, which a
 * stride does not tell: a combiner's with an alpha test is as long without it. */
static BOOL parts_carry_second = TRUE;

/* Draws and checks that the submitted parts hold the primitives of the whole
 * draw, each once, in order and wound the same way, with each vertex's second
 * colour still beside it. `index` is the list of an indexed draw, or NULL. */
static int check_parts(const D3DDDI_DEVICEFUNCS *funcs, HANDLE device,
    D3DPRIMITIVETYPE type, UINT primitives, const WORD *index, UINT expected_parts,
    UINT stride)
{
    static UINT whole[2048 * 3], drawn_primitives[2100][3], expected[2048][3];
    const UINT n = type == D3DPT_POINTLIST ? primitives :
        type == D3DPT_LINELIST ? primitives * 2 :
        type == D3DPT_LINESTRIP ? primitives + 1 :
        type == D3DPT_TRIANGLESTRIP ? primitives + 2 : primitives * 3;
    const UINT topology = type == D3DPT_TRIANGLEFAN ? D3DPT_TRIANGLELIST : type;
    for (UINT i = 0; i < n; ++i) {
        /* A fan's triangle k has corners 0, k + 1 and k + 2. */
        const UINT corner = type != D3DPT_TRIANGLEFAN ? i :
            i % 3 == 0 ? 0 : i / 3 + i % 3;
        whole[i] = index ? index[corner] : corner;
    }
    parts = captured = 0;
    capturing = TRUE;
    HRESULT status;
    if (index) {
        const D3DDDIARG_DRAWINDEXEDPRIMITIVE2 indexed = {
            .PrimitiveType = type, .NumVertices = 2048, .PrimitiveCount = primitives};
        status = funcs->pfnDrawIndexedPrimitive2(device, &indexed, 2, index, NULL);
    } else {
        const D3DDDIARG_DRAWPRIMITIVE2 draw = {
            .PrimitiveType = type, .PrimitiveCount = primitives};
        status = funcs->pfnDrawPrimitive2(device, &draw);
    }
    capturing = FALSE;
    CHECK(status == S_OK && parts == expected_parts);
    const UINT wanted = primitives_of(topology, whole, n, expected);
    CHECK(wanted == primitives);
    UINT got = 0, at = 0;
    for (UINT p = 0; p < parts; ++p) {
        CHECK(part_topology[p] == topology && part_stride[p] == stride &&
              part_vertices[p] <= 65536u / stride);
        CHECK(got + part_vertices[p] <= 2100);
        got += primitives_of(topology, captured_diffuse + at, part_vertices[p],
                             drawn_primitives + got);
        at += part_vertices[p];
    }
    CHECK(got == wanted && !memcmp(expected, drawn_primitives, wanted * sizeof(expected[0])));
    for (UINT i = 0; parts_carry_second && i < captured; ++i)
        CHECK(captured_second[i] == captured_diffuse[i]);
    return 0;
}

/* Draws past one draw's capacity with a texture bound or the specular add on
 * (card #356): each vertex layout, in parts that each sample the same texture
 * where the stage does, with every vertex's colours and coordinate kept
 * together. Called after check_split_draws, with a depth buffer bound; it leaves
 * the device's state changed. */
static int check_bound_split_draws(const D3DDDI_DEVICEFUNCS *funcs, HANDLE device,
    HANDLE query, HANDLE zbuffer, HANDLE texture)
{
    static UINT tagged[2048 * 8];
    for (UINT i = 0; i < 2048; ++i) {
        const float u = (float)i;
        tagged[8 * i + 4] = 0x80000000u | i; /* diffuse */
        tagged[8 * i + 5] = 0x01000000u | i; /* the second colour */
        memcpy(&tagged[8 * i + 6], &u, sizeof(u));
        tagged[8 * i + 7] = 0;
    }
    const D3DDDIVERTEXELEMENT elements[] = {
        {0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITIONT, 0},
        {0, 16, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 0},
        {0, 20, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 1},
        {0, 24, D3DDECLTYPE_FLOAT2, 0, D3DDECLUSAGE_TEXCOORD, 0},
    };
    D3DDDIARG_CREATEVERTEXSHADERDECL decl = {.NumVertexElements = 4};
    CHECK(funcs->pfnCreateVertexShaderDecl(device, &decl, elements) == S_OK);
    CHECK(funcs->pfnSetVertexShaderDecl(device, decl.ShaderHandle) == S_OK);
    const D3DDDIARG_SETSTREAMSOURCEUM source = {.Stride = 32};
    CHECK(funcs->pfnSetStreamSourceUm(device, &source, tagged) == S_OK);
    const D3DDDIARG_SETDEPTHSTENCIL no_depth = {0};
    CHECK(funcs->pfnSetDepthStencil(device, &no_depth) == S_OK);
    CHECK(set_render_state(funcs, device, D3DDDIRS_ALPHAFUNC, D3DCMP_GREATER) == 0);
    CHECK(set_stage_state(funcs, device, 1, D3DDDITSS_COLOROP, D3DTOP_DISABLE) == 0);
    CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_COLORARG2, D3DTA_DIFFUSE) == 0);
    CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_ALPHAOP, D3DTOP_SELECTARG1) == 0);
    CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_ALPHAARG1, D3DTA_DIFFUSE) == 0);

    static WORD backwards[2048];
    for (UINT i = 0; i < 2048; ++i)
        backwards[i] = (WORD)(2047 - i);
    /* Stage 0's colour operation and first argument, the texture, the add and
     * the alpha test; then the draw, the vertex's bytes and the parts expected.
     * MODULATE of texture and diffuse is the textured draw's own program; ADD of
     * them takes the combiner's. */
    enum { plain, textured_stage, combined };
    static const struct {
        UINT kind, added, alpha, type, primitives, indexed, stride, parts;
    } cases[] = {
        {textured_stage, 0, 0, D3DPT_TRIANGLELIST, 455, 0, 48, 1},  /* 1365 fit */
        {textured_stage, 0, 0, D3DPT_TRIANGLELIST, 682, 0, 48, 2},
        {textured_stage, 0, 0, D3DPT_TRIANGLESTRIP, 1998, 0, 48, 2},
        {textured_stage, 0, 0, D3DPT_TRIANGLEFAN, 600, 1, 48, 2},
        {textured_stage, 0, 1, D3DPT_TRIANGLELIST, 682, 0, 64, 2},
        {combined, 0, 0, D3DPT_TRIANGLELIST, 341, 0, 64, 1},        /* 1024 fit */
        {combined, 0, 0, D3DPT_TRIANGLELIST, 342, 0, 64, 2},
        {combined, 0, 0, D3DPT_TRIANGLESTRIP, 1998, 1, 64, 2},
        {combined, 0, 1, D3DPT_TRIANGLELIST, 682, 0, 80, 3},        /* 819 */
        {combined, 1, 0, D3DPT_TRIANGLELIST, 682, 0, 80, 3},
        {combined, 1, 0, D3DPT_TRIANGLESTRIP, 1998, 1, 80, 3},
        {combined, 1, 1, D3DPT_TRIANGLELIST, 682, 0, 96, 4},        /* 682 */
        {combined, 1, 1, D3DPT_TRIANGLEFAN, 600, 1, 96, 3},
        {textured_stage, 1, 0, D3DPT_TRIANGLELIST, 682, 0, 80, 3},
        /* The add with no texture, with points and lines too. */
        {plain, 1, 0, D3DPT_TRIANGLELIST, 682, 0, 80, 3},
        {plain, 1, 0, D3DPT_POINTLIST, 2000, 0, 80, 3},
        {plain, 1, 0, D3DPT_LINELIST, 900, 0, 80, 3},
        {plain, 1, 0, D3DPT_LINESTRIP, 2000, 1, 80, 3},
        /* No texture and no add: the diffuse program with the alpha test. */
        {plain, 0, 1, D3DPT_TRIANGLELIST, 682, 0, 48, 2},
    };
    for (UINT i = 0; i < ARRAYSIZE(cases); ++i) {
        const BOOL sampling = cases[i].kind != plain;
        CHECK(funcs->pfnSetTexture(device, 0, sampling ? texture : NULL) == S_OK);
        CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_COLOROP,
            cases[i].kind == combined ? D3DTOP_ADD :
            sampling ? D3DTOP_MODULATE : D3DTOP_SELECTARG1) == 0);
        CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_COLORARG1,
            sampling ? D3DTA_TEXTURE : D3DTA_DIFFUSE) == 0);
        CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, cases[i].added) == 0);
        CHECK(set_render_state(funcs, device, D3DDDIRS_ALPHATESTENABLE, cases[i].alpha) == 0);
        parts_carry_second = cases[i].added;
        if (check_parts(funcs, device, cases[i].type, cases[i].primitives,
                        cases[i].indexed ? backwards : NULL, cases[i].parts,
                        cases[i].stride)) {
            printf("bound split case %u: %u parts\n", i, parts);
            return 1;
        }
        for (UINT p = 0; p < parts; ++p)
            CHECK(part_texture[p] == (sampling ? 4u : 0u));
        /* Each vertex's coordinate is still its own. */
        for (UINT v = 0; sampling && v < captured; ++v)
            CHECK(captured_u[v] == (float)(captured_diffuse[v] & 0xffffffu));
    }

    parts_carry_second = TRUE;

    /* Reject counts above the advertised limit before touching the stream. */
    CHECK(funcs->pfnSetTexture(device, 0, texture) == S_OK);
    CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_COLOROP, D3DTOP_ADD) == 0);
    CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_COLORARG1, D3DTA_TEXTURE) == 0);
    CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, 1) == 0);
    CHECK(set_render_state(funcs, device, D3DDDIRS_ALPHATESTENABLE, 0) == 0);
    unsigned before = plain_draws;
    D3DDDIARG_DRAWPRIMITIVE2 large = {
        .PrimitiveType = D3DPT_TRIANGLELIST, .PrimitiveCount = 65536};
    CHECK(funcs->pfnDrawPrimitive2(device, &large) == D3DERR_NOTAVAILABLE &&
          plain_draws == before);

    /* Every vertex is checked before the first part: with the indices running
     * backwards, a base one vertex before the stream puts only the last vertex
     * outside it, and nothing is drawn. */
    const D3DDDIARG_DRAWINDEXEDPRIMITIVE2 early = {
        .PrimitiveType = D3DPT_TRIANGLESTRIP, .BaseVertexOffset = -32,
        .NumVertices = 2048, .PrimitiveCount = 2046};
    CHECK(funcs->pfnDrawIndexedPrimitive2(device, &early, 2, backwards, NULL) ==
          E_INVALIDARG && plain_draws == before);

    /* A part that fails ends the draw: no later part is submitted. */
    large.PrimitiveCount = 682;
    draw_status = E_OUTOFMEMORY;
    CHECK(funcs->pfnDrawPrimitive2(device, &large) == E_OUTOFMEMORY &&
          plain_draws == before + 1);
    draw_status = S_OK;

    /* With a depth buffer each textured part is copied into the tiled target
     * first, and a counted draw's query sums its parts' reports. */
    const D3DDDIARG_SETDEPTHSTENCIL depth = {.hZBuffer = zbuffer};
    CHECK(funcs->pfnSetDepthStencil(device, &depth) == S_OK);
    CHECK(issue(funcs, device, query, TRUE) == S_OK);
    const unsigned counted = counted_draws, copied = copies;
    next_samples = 7;
    CHECK(check_parts(funcs, device, D3DPT_TRIANGLELIST, 682, NULL, 3, 80) == 0);
    CHECK(counted_draws == counted + 3 && copies == copied + 3);
    for (UINT p = 0; p < parts; ++p)
        CHECK(part_texture[p] == 4u);
    CHECK(issue(funcs, device, query, FALSE) == S_OK &&
          samples_of(funcs, device, query) == 21);

    CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, 0) == 0);
    CHECK(funcs->pfnSetTexture(device, 0, NULL) == S_OK);
    CHECK(funcs->pfnDeleteVertexShaderDecl(device, decl.ShaderHandle) == S_OK);
    puts("D3D9 split draws with a texture or the specular add: every vertex layout, "
         "bounds before the first part, a failing part and a counted draw passed");
    return 0;
}

/* Split draws (card #308): every topology, an indexed strip, a part that fails,
 * and a counted draw with depth. Called with no query counting and a depth
 * buffer bound; it leaves the device's state changed. */
static int check_split_draws(const D3DDDI_DEVICEFUNCS *funcs, HANDLE device, HANDLE query,
                             HANDLE zbuffer)
{
    static UINT tagged[2048 * 8];
    for (UINT i = 0; i < 2048; ++i) {
        tagged[8 * i + 4] = 0x80000000u | i; /* diffuse */
        tagged[8 * i + 5] = 0x01000000u | i; /* the second colour */
    }
    const D3DDDIVERTEXELEMENT elements[] = {
        {0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITIONT, 0},
        {0, 16, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 0},
        {0, 20, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 1},
    };
    D3DDDIARG_CREATEVERTEXSHADERDECL decl = {.NumVertexElements = 3};
    CHECK(funcs->pfnCreateVertexShaderDecl(device, &decl, elements) == S_OK);
    CHECK(funcs->pfnSetVertexShaderDecl(device, decl.ShaderHandle) == S_OK);
    const D3DDDIARG_SETSTREAMSOURCEUM source = {.Stride = 32};
    CHECK(funcs->pfnSetStreamSourceUm(device, &source, tagged) == S_OK);
    CHECK(funcs->pfnSetTexture(device, 0, NULL) == S_OK);
    const D3DDDIARG_SETDEPTHSTENCIL no_depth = {0};
    CHECK(funcs->pfnSetDepthStencil(device, &no_depth) == S_OK);
    CHECK(set_render_state(funcs, device, D3DDDIRS_SPECULARENABLE, 0) == 0);
    CHECK(set_render_state(funcs, device, D3DDDIRS_ALPHATESTENABLE, 0) == 0);
    CHECK(set_stage_state(funcs, device, 1, D3DDDITSS_COLOROP, D3DTOP_DISABLE) == 0);
    CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_COLOROP, D3DTOP_SELECTARG1) == 0);
    CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_COLORARG1, D3DTA_SPECULAR) == 0);
    CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_ALPHAOP, D3DTOP_SELECTARG1) == 0);
    CHECK(set_stage_state(funcs, device, 0, D3DDDITSS_ALPHAARG1, D3DTA_SPECULAR) == 0);

    const struct { D3DPRIMITIVETYPE type; UINT primitives, parts; } cases[] = {
        {D3DPT_POINTLIST, 819, 1}, {D3DPT_POINTLIST, 820, 2}, {D3DPT_POINTLIST, 2000, 3},
        /* A line list ends each part on an even vertex: 818 of 819. */
        {D3DPT_LINELIST, 409, 1}, {D3DPT_LINELIST, 410, 2}, {D3DPT_LINELIST, 900, 3},
        {D3DPT_LINESTRIP, 818, 1}, {D3DPT_LINESTRIP, 819, 2}, {D3DPT_LINESTRIP, 2000, 3},
        {D3DPT_TRIANGLELIST, 600, 3},
        {D3DPT_TRIANGLESTRIP, 817, 1}, {D3DPT_TRIANGLESTRIP, 818, 2},
        {D3DPT_TRIANGLESTRIP, 1998, 3},
        {D3DPT_TRIANGLEFAN, 273, 1}, {D3DPT_TRIANGLEFAN, 274, 2},
        {D3DPT_TRIANGLEFAN, 600, 3},
    };
    for (UINT i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i)
        CHECK(check_parts(funcs, device, cases[i].type, cases[i].primitives, NULL,
                          cases[i].parts, 80) == 0);
    /* 682 fit with an alpha test: an even number, which a strip takes whole. */
    CHECK(set_render_state(funcs, device, D3DDDIRS_ALPHATESTENABLE, 1) == 0);
    CHECK(set_render_state(funcs, device, D3DDDIRS_ALPHAFUNC, D3DCMP_GREATER) == 0);
    CHECK(check_parts(funcs, device, D3DPT_TRIANGLESTRIP, 680, NULL, 1, 96) == 0);
    CHECK(check_parts(funcs, device, D3DPT_TRIANGLESTRIP, 1998, NULL, 3, 96) == 0);
    CHECK(set_render_state(funcs, device, D3DDDIRS_ALPHATESTENABLE, 0) == 0);

    static WORD backwards[2048];
    for (UINT i = 0; i < 2048; ++i)
        backwards[i] = (WORD)(2047 - i);
    CHECK(check_parts(funcs, device, D3DPT_TRIANGLESTRIP, 1998, backwards, 3, 80) == 0);
    CHECK(check_parts(funcs, device, D3DPT_TRIANGLEFAN, 600, backwards, 3, 80) == 0);

    /* A part that fails ends the draw: no later part is submitted. */
    const D3DDDIARG_DRAWPRIMITIVE2 large = {
        .PrimitiveType = D3DPT_TRIANGLELIST, .PrimitiveCount = 600};
    const unsigned before = plain_draws;
    draw_status = E_OUTOFMEMORY;
    CHECK(funcs->pfnDrawPrimitive2(device, &large) == E_OUTOFMEMORY &&
          plain_draws == before + 1);
    draw_status = S_OK;

    /* With a depth buffer each part is copied into the tiled target first, and
     * each part of a counted draw has its own report: the query sums them. */
    const D3DDDIARG_SETDEPTHSTENCIL depth = {.hZBuffer = zbuffer};
    CHECK(funcs->pfnSetDepthStencil(device, &depth) == S_OK);
    signal_at_once = TRUE;
    CHECK(issue(funcs, device, query, TRUE) == S_OK);
    const unsigned counted = counted_draws, copied = copies;
    next_samples = 11;
    CHECK(check_parts(funcs, device, D3DPT_TRIANGLELIST, 600, NULL, 3, 80) == 0);
    CHECK(counted_draws == counted + 3 && copies == copied + 3);
    CHECK(issue(funcs, device, query, FALSE) == S_OK &&
          samples_of(funcs, device, query) == 33);
    CHECK(funcs->pfnDeleteVertexShaderDecl(device, decl.ShaderHandle) == S_OK);
    return 0;
}

static int check_occlusion(D3DDDI_ADAPTERFUNCS *adapter, HANDLE adapter_handle,
    const D3DDDIARG_CREATEDEVICE *base, const D3DDDI_DEVICECALLBACKS *base_callbacks,
    D3DDDI_DEVICEFUNCS *funcs)
{
    D3DDDI_DEVICECALLBACKS callbacks = *base_callbacks;
    callbacks.pfnCreateContextCb = draw_context;
    callbacks.pfnRenderCb = draw_render;
    callbacks.pfnAllocateCb = draw_allocate;
    callbacks.pfnDeallocateCb = draw_deallocate;
    callbacks.pfnDeallocate2Cb = draw_deallocate2;
    callbacks.pfnMakeResidentCb = draw_resident;
    callbacks.pfnLockCb = draw_lock;
    callbacks.pfnUnlockCb = draw_unlock;
    callbacks.pfnSignalSynchronizationObject2Cb = draw_signal;
    D3DDDIARG_CREATEDEVICE args = *base;
    args.hDevice = &runtime_device;
    args.pCallbacks = &callbacks;
    alpha_mode = FALSE;
    draw_status = ring_signal_status = allocate_status = deallocate_status = S_OK;
    omit_allocation = FALSE;
    CHECK(adapter->pfnCreateDevice(adapter_handle, &args) == S_OK);
    const HANDLE device = args.hDevice;

    const D3DDDI_SURFACEINFO surface = {.Width = 65, .Height = 9};
    D3DDDIARG_CREATERESOURCE target = {
        .hResource = &runtime_target, .Pool = D3DDDIPOOL_LOCALVIDMEM,
        .Format = D3DDDIFMT_X8R8G8B8, .pSurfList = &surface, .SurfCount = 1,
        .Flags = {.RenderTarget = 1, .NotLockable = 1, .DiscardRenderTarget = 1},
    };
    CHECK(create_resource(funcs, device, &target) == S_OK);
    const D3DDDIARG_VIEWPORTINFO viewport = {.Width = 65, .Height = 9};
    CHECK(funcs->pfnSetViewport(device, &viewport) == S_OK);
    const D3DDDIVERTEXELEMENT elements[] = {
        {0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITIONT, 0},
        {0, 16, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 0},
        {0, 20, D3DDECLTYPE_FLOAT2, 0, D3DDECLUSAGE_TEXCOORD, 0},
    };
    D3DDDIARG_CREATEVERTEXSHADERDECL declaration = {.NumVertexElements = 3};
    CHECK(funcs->pfnCreateVertexShaderDecl(device, &declaration, elements) == S_OK);
    CHECK(funcs->pfnSetVertexShaderDecl(device, declaration.ShaderHandle) == S_OK);
    static const BYTE vertices[3 * 28];
    CHECK(funcs->pfnSetStreamSourceUm);
    const D3DDDIARG_SETSTREAMSOURCEUM source = {.Stride = 28};
    CHECK(funcs->pfnSetStreamSourceUm(device, &source, vertices) == S_OK);
    const D3DDDIARG_DRAWPRIMITIVE2 draw = {.PrimitiveType = D3DPT_TRIANGLELIST,
                                           .PrimitiveCount = 1};

    /* No query counting: an ordinary packet and no report ring. */
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(plain_draws == 1 && !counted_draws);
    CHECK(check_specular(device, funcs, declaration.ShaderHandle) == 0);
    CHECK(funcs->pfnSetStreamSourceUm(device, &source, vertices) == S_OK);
    plain_draws = 1;

    D3DDDIARG_CREATEQUERY create = {.QueryType = D3DDDIQUERYTYPE_OCCLUSION};
    CHECK(funcs->pfnCreateQuery(device, &create) == S_OK);
    const HANDLE first = create.hQuery;
    CHECK(funcs->pfnCreateQuery(device, &create) == S_OK);
    const HANDLE second = create.hQuery;
    CHECK(samples_of(funcs, device, first) == (UINT64)(UINT)E_FAIL << 32); /* never ended */

    /* Overlapping queries: each sums the draws between its own Begin and End. */
    signal_at_once = FALSE;
    const unsigned before_ring = own_count;
    CHECK(issue(funcs, device, first, TRUE) == S_OK && own_count == before_ring + 1 &&
          own[before_ring].bytes == 65536 && !ring_signals);
    ring_handle = OWN_FIRST + before_ring;
    next_samples = 100;
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(counted_draws == 1 && last_report_offset == 0 && last_counted_allocations == 5 &&
          last_counted_operation == OSVGPU_WDDM_COMMAND_DRAW);
    CHECK(issue(funcs, device, second, TRUE) == S_OK && own_count == before_ring + 1);
    next_samples = 20;
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK && last_report_offset == 16);
    CHECK(issue(funcs, device, first, FALSE) == S_OK && ring_signals == 1);
    const HANDLE first_event = query_event;
    next_samples = 3;
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK && last_report_offset == 32);
    CHECK(issue(funcs, device, second, FALSE) == S_OK && ring_signals == 2);
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK && counted_draws == 3 &&
          plain_draws == 2);
    CHECK(samples_of(funcs, device, first) == (UINT64)S_FALSE << 32);
    CHECK(SetEvent(first_event) && samples_of(funcs, device, first) == 120);
    CHECK(SetEvent(query_event) && samples_of(funcs, device, second) == 23);
    CHECK(samples_of(funcs, device, first) == 120 && samples_of(funcs, device, second) == 23);
    const D3DDDIARG_GETQUERYDATA no_data = {.hQuery = first};
    CHECK(funcs->pfnGetQueryData(device, &no_data) == S_OK);

    signal_at_once = TRUE;
    /* No draws; an End without a Begin; a second Begin starting again. */
    CHECK(issue(funcs, device, first, TRUE) == S_OK && issue(funcs, device, first, FALSE) == S_OK);
    CHECK(samples_of(funcs, device, first) == 0);
    CHECK(issue(funcs, device, second, FALSE) == S_OK && samples_of(funcs, device, second) == 0);
    CHECK(issue(funcs, device, first, TRUE) == S_OK);
    next_samples = 7;
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(issue(funcs, device, first, TRUE) == S_OK);
    CHECK(samples_of(funcs, device, first) == (UINT64)(UINT)E_FAIL << 32);
    next_samples = 11;
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(issue(funcs, device, first, FALSE) == S_OK && samples_of(funcs, device, first) == 11);
    /* One End finished the twice-begun query: the next draw is not counted. */
    const unsigned counted_before = counted_draws;
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK && counted_draws == counted_before);

    /* A report that did not arrive fails the query, never a wrong count. */
    CHECK(issue(funcs, device, first, TRUE) == S_OK);
    lose_samples = TRUE;
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    lose_samples = FALSE;
    CHECK(issue(funcs, device, first, FALSE) == S_OK);
    CHECK(samples_of(funcs, device, first) == (UINT64)(UINT)E_FAIL << 32);

    /* A draw the kernel refuses counts nothing and leaves its report free. */
    CHECK(issue(funcs, device, first, TRUE) == S_OK);
    next_samples = 5;
    draw_status = E_OUTOFMEMORY;
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == E_OUTOFMEMORY);
    const UINT refused_offset = last_report_offset;
    draw_status = S_OK;
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK &&
          last_report_offset == refused_offset);
    CHECK(issue(funcs, device, first, FALSE) == S_OK && samples_of(funcs, device, first) == 5);

    /* A count past a DWORD is the largest DWORD. */
    CHECK(issue(funcs, device, first, TRUE) == S_OK);
    next_samples = 0x100000000ull;
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(issue(funcs, device, first, FALSE) == S_OK &&
          samples_of(funcs, device, first) == 0xffffffffu);

    /* More draws than the ring has reports. `second` ends early and is read
     * only afterwards: its reports must be taken before they are used again.
     * The driver waits for the context only when the ring is full. */
    next_samples = 1;
    CHECK(issue(funcs, device, first, TRUE) == S_OK && issue(funcs, device, second, TRUE) == S_OK);
    for (UINT i = 0; i < 10; ++i)
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(issue(funcs, device, second, FALSE) == S_OK);
    const HANDLE second_event = query_event;
    unsigned signals = ring_signals;
    next_samples = 2;
    for (UINT i = 10; i < 9000; ++i)
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(ring_signals - signals == 2);
    signals = ring_signals;
    CHECK(issue(funcs, device, first, FALSE) == S_OK && ring_signals == signals + 1);
    CHECK(samples_of(funcs, device, first) == 10 + 2 * 8990);
    CHECK(SetEvent(second_event) && samples_of(funcs, device, second) == 10);

    /* The wait for a free report fails: the draw is not submitted. */
    CHECK(issue(funcs, device, first, TRUE) == S_OK);
    next_samples = 1;
    HRESULT filled = S_OK;
    ring_signal_status = E_ACCESSDENIED;
    unsigned submitted = 0;
    for (; submitted < 5000 && filled == S_OK; ++submitted)
        filled = funcs->pfnDrawPrimitive2(device, &draw);
    CHECK(filled == E_ACCESSDENIED && submitted > 1 && submitted <= 4097);
    ring_signal_status = S_OK;
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(issue(funcs, device, first, FALSE) == S_OK &&
          samples_of(funcs, device, first) == submitted);

    /* The longest list: a depth-tested, textured draw. The copy into the tiled
     * target before it is not counted. */
    D3DDDIARG_CREATERESOURCE zbuffer = {
        .hResource = &runtime_depth, .Pool = D3DDDIPOOL_LOCALVIDMEM,
        .Format = D3DDDIFMT_D24S8, .pSurfList = &surface, .SurfCount = 1,
        .Flags = {.ZBuffer = 1},
    };
    CHECK(create_resource(funcs, device, &zbuffer) == S_OK);
    D3DDDIARG_SETDEPTHSTENCIL depth = {.hZBuffer = zbuffer.hResource};
    CHECK(funcs->pfnSetDepthStencil(device, &depth) == S_OK);
    D3DDDIARG_RENDERSTATE depth_test = {.State = D3DDDIRS_ZENABLE, .Value = D3DZB_TRUE};
    CHECK(funcs->pfnSetRenderState(device, &depth_test) == S_OK);
    D3DDDIARG_CREATERESOURCE texture = {
        .hResource = &runtime_texture, .Pool = D3DDDIPOOL_LOCALVIDMEM,
        .Format = D3DDDIFMT_A8R8G8B8, .pSurfList = &surface, .SurfCount = 1,
        .Flags = {.Texture = 1, .NotLockable = 1},
    };
    CHECK(create_resource(funcs, device, &texture) == S_OK);
    CHECK(funcs->pfnSetTexture(device, 0, texture.hResource) == S_OK);
    CHECK(issue(funcs, device, first, TRUE) == S_OK);
    const unsigned copied = copies;
    next_samples = 65 * 9;
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK && copies == copied + 1);
    CHECK(last_counted_operation == OSVGPU_WDDM_COMMAND_TEXTURED_DRAW &&
          last_counted_allocations == 8);
    CHECK(issue(funcs, device, first, FALSE) == S_OK &&
          samples_of(funcs, device, first) == 65 * 9);

    /* Destroying a counting query ends the counting. */
    CHECK(issue(funcs, device, second, TRUE) == S_OK);
    CHECK(funcs->pfnDestroyQuery(device, second) == S_OK);
    const unsigned counted_end = counted_draws;
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK && counted_draws == counted_end);
    CHECK(check_split_draws(funcs, device, first, zbuffer.hResource) == 0);
    CHECK(check_bound_split_draws(funcs, device, first, zbuffer.hResource,
                                  texture.hResource) == 0);

    /* A device destroyed with a query counting frees the ring. */
    CHECK(issue(funcs, device, first, TRUE) == S_OK);
    CHECK(funcs->pfnDestroyResource(device, texture.hResource) == S_OK);
    CHECK(funcs->pfnDestroyResource(device, zbuffer.hResource) == S_OK);
    CHECK(funcs->pfnDestroyResource(device, target.hResource) == S_OK);
    CHECK(!ring_frees && funcs->pfnDestroyDevice(device) == S_OK && ring_frees == 1);
    for (unsigned i = 0; i < own_count; ++i)
        CHECK(!own[i].live);
    CHECK(!unexpected_callback);
    puts("D3D9 occlusion queries: counted draws, overlapping queries, ring reuse and "
         "failures passed");
    return 0;
}
#endif

#if OSVGPU_INTERNAL_D3D9_HAL
/* Card #246, with a miniport that takes level views: D3DSAMP_MAXMIPLEVEL with
 * no mip filter draws that level alone. The adapter without the bit is the
 * texture stage check, where every smaller level of a chain stays refused. */
static int check_level_views(PFND3DDDI_OPENADAPTER open,
    const D3DDDIARG_CREATEDEVICE *base, const D3DDDI_DEVICECALLBACKS *base_callbacks,
    D3DDDI_DEVICEFUNCS *funcs)
{
    D3DDDI_ADAPTERCALLBACKS adapter_callbacks = {.pfnQueryAdapterInfoCb = query_info};
    D3DDDI_ADAPTERFUNCS adapter_funcs = {0};
    D3DDDIARG_OPENADAPTER adapter = {
        .hAdapter = &runtime_device, .Interface = 9,
        .pAdapterCallbacks = &adapter_callbacks, .pAdapterFuncs = &adapter_funcs,
    };
    extra_features3 = OSVGPU_UMD_FEATURE3_LINEAR_LEVEL_VIEW;
    CHECK(open(&adapter) == S_OK);
    extra_features3 = 0;
    D3DDDI_DEVICECALLBACKS callbacks = *base_callbacks;
    callbacks.pfnCreateContextCb = draw_context;
    callbacks.pfnRenderCb = draw_render;
    callbacks.pfnAllocateCb = draw_allocate;
    callbacks.pfnDeallocateCb = draw_deallocate;
    callbacks.pfnDeallocate2Cb = draw_deallocate2;
    callbacks.pfnMakeResidentCb = draw_resident;
    callbacks.pfnLockCb = draw_lock;
    callbacks.pfnUnlockCb = draw_unlock;
    callbacks.pfnSignalSynchronizationObject2Cb = draw_signal;
    D3DDDIARG_CREATEDEVICE args = *base;
    args.hDevice = &runtime_device;
    args.pCallbacks = &callbacks;
    own_count = 0;
    ring_handle = 0;
    alpha_mode = FALSE;
    draw_status = ring_signal_status = allocate_status = deallocate_status = S_OK;
    omit_allocation = FALSE;
    CHECK(adapter_funcs.pfnCreateDevice(adapter.hAdapter, &args) == S_OK);
    const HANDLE device = args.hDevice;

    const D3DDDI_SURFACEINFO surface = {.Width = 65, .Height = 9};
    D3DDDIARG_CREATERESOURCE target = {
        .hResource = &runtime_target, .Pool = D3DDDIPOOL_LOCALVIDMEM,
        .Format = D3DDDIFMT_X8R8G8B8, .pSurfList = &surface, .SurfCount = 1,
        .Flags = {.RenderTarget = 1, .NotLockable = 1, .DiscardRenderTarget = 1},
    };
    CHECK(create_resource(funcs, device, &target) == S_OK);
    const D3DDDIARG_VIEWPORTINFO viewport = {.Width = 65, .Height = 9};
    CHECK(funcs->pfnSetViewport(device, &viewport) == S_OK);
    const D3DDDIVERTEXELEMENT elements[] = {
        {0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITIONT, 0},
        {0, 16, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 0},
        {0, 20, D3DDECLTYPE_FLOAT2, 0, D3DDECLUSAGE_TEXCOORD, 0},
    };
    D3DDDIARG_CREATEVERTEXSHADERDECL declaration = {.NumVertexElements = 3};
    CHECK(funcs->pfnCreateVertexShaderDecl(device, &declaration, elements) == S_OK);
    CHECK(funcs->pfnSetVertexShaderDecl(device, declaration.ShaderHandle) == S_OK);
    static const BYTE vertices[3 * 28];
    const D3DDDIARG_SETSTREAMSOURCEUM source = {.Stride = 28};
    CHECK(funcs->pfnSetStreamSourceUm(device, &source, vertices) == S_OK);
    const D3DDDIARG_DRAWPRIMITIVE2 draw = {.PrimitiveType = D3DPT_TRIANGLELIST,
                                           .PrimitiveCount = 1};

    const D3DDDI_SURFACEINFO chain_surfaces[4] = {
        {.Width = 65, .Height = 9}, {.Width = 32, .Height = 4},
        {.Width = 16, .Height = 2}, {.Width = 8, .Height = 1}};
    D3DDDIARG_CREATERESOURCE chain = {
        .hResource = &runtime_texture, .Pool = D3DDDIPOOL_LOCALVIDMEM,
        .Format = D3DDDIFMT_A8R8G8B8, .pSurfList = chain_surfaces,
        .SurfCount = 4, .MipLevels = 4, .Flags = {.Texture = 1, .NotLockable = 1},
    };
    memset(&texture_allocation, 0, sizeof(texture_allocation));
    CHECK(create_resource(funcs, device, &chain) == S_OK);
    CHECK(funcs->pfnSetTexture(device, 0, chain.hResource) == S_OK);
    CHECK(texture_allocation.width == 65 && texture_allocation.height == 9 &&
          texture_allocation.pitch == 512 && !texture_allocation.flags);
    /* The miniport's record of this allocation, at an address of the test's. */
    const struct osvgpu_draw_allocation record = {
        0x10000000ull, texture_allocation.allocation_bytes, texture_allocation.flags,
        texture_allocation.width, texture_allocation.height, texture_allocation.pitch,
        texture_allocation.format};
    static const UINT offsets[4] = {0, 4608, 5632, 6144};

    const struct osvgpu_wddm_textured_draw *sent = (const void *)draw_commands;
    D3DDDIARG_TEXTURESTAGESTATE largest = {0, D3DDDITSS_MAXMIPLEVEL, 0};
    for (UINT level = 0; level < 4; ++level) {
        largest.Value = level;
        CHECK(funcs->pfnSetTextureStageState(device, &largest) == S_OK);
        memset(draw_commands, 0, sizeof(struct osvgpu_wddm_textured_draw));
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
        CHECK(sent->draw.operation == OSVGPU_WDDM_COMMAND_TEXTURED_DRAW &&
              sent->textures.srv_mask[1][0] == 1);
        const struct osvgpu_buffer_view *view = &sent->textures.views[1][0];
        if (!level) {
            CHECK(!view->format && !view->first && !view->count);
            continue;
        }
        CHECK(view->format == OSVGPU_TEXTURE_LINEAR_LEVEL_VIEW && view->first == level &&
              view->count == 1);
        /* What the miniport makes of it, with this allocation. */
        uint32_t header[8];
        CHECK(!osvgpu_resource_view_header(&record, view, header) &&
              header[1] == (UINT)(record.gpu_va + offsets[level]) &&
              (header[4] & 0xffffu) == (65u >> level) - 1u);
    }
    /* Levels the chain was not made with stay refused, and so does any mip filter
     * with a miniport that lacks the copies check_mip_filter's has. */
    static const UINT beyond[] = {4, 6, 13, 0xffffffffu};
    for (UINT i = 0; i < sizeof(beyond) / sizeof(beyond[0]); ++i) {
        largest.Value = beyond[i];
        CHECK(funcs->pfnSetTextureStageState(device, &largest) == S_OK);
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == D3DERR_NOTAVAILABLE);
    }
    D3DDDIARG_TEXTURESTAGESTATE between = {0, D3DDDITSS_MIPFILTER, D3DTEXF_POINT};
    CHECK(funcs->pfnSetTextureStageState(device, &between) == S_OK);
    for (UINT level = 0; level < 2; ++level) {
        largest.Value = level;
        CHECK(funcs->pfnSetTextureStageState(device, &largest) == S_OK);
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == D3DERR_NOTAVAILABLE);
    }
    between.Value = D3DTEXF_NONE;
    CHECK(funcs->pfnSetTextureStageState(device, &between) == S_OK);
    CHECK(funcs->pfnDestroyResource(device, chain.hResource) == S_OK);

    /* A texture of one level has no smaller one: its draw is the plain view. */
    D3DDDIARG_CREATERESOURCE single = chain;
    single.hResource = &runtime_texture;
    single.pSurfList = &surface;
    single.SurfCount = single.MipLevels = 1;
    CHECK(create_resource(funcs, device, &single) == S_OK);
    CHECK(funcs->pfnSetTexture(device, 0, single.hResource) == S_OK);
    largest.Value = 3;
    CHECK(funcs->pfnSetTextureStageState(device, &largest) == S_OK);
    memset(draw_commands, 0, sizeof(struct osvgpu_wddm_textured_draw));
    CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
    CHECK(sent->draw.operation == OSVGPU_WDDM_COMMAND_TEXTURED_DRAW &&
          !sent->textures.views[1][0].format);
    CHECK(funcs->pfnDestroyResource(device, single.hResource) == S_OK);
    CHECK(funcs->pfnDestroyDevice(device) == S_OK);
    CHECK(adapter_funcs.pfnCloseAdapter(adapter.hAdapter) == S_OK);
    CHECK(!unexpected_callback);
    puts("D3D9 MAXMIPLEVEL level views: levels 1 to 3 of a chain drawn as views, "
         "others and, without the mip copies, mip filters refused");
    return 0;
}

/* The four copies that fill the block-linear copy of check_mip_filter's 65x9
 * chain of four levels, from entry `first` of the log on, all before the draw
 * that follows them. `into` is the copy's handle. */
static int check_mip_copies(unsigned first, D3DKMT_HANDLE into, unsigned draws_before)
{
    static const UINT widths[4] = {65, 32, 16, 8}, heights[4] = {9, 4, 2, 1};
    CHECK(level_copy_count == first + 4u);
    for (UINT level = 0; level < 4; ++level) {
        const osvgpu_wddm_level_source_copy *sent = &level_copy[first + level].packet;
        const UINT bytes = level ? (UINT)sizeof(osvgpu_wddm_level_source_copy) :
            (UINT)sizeof(osvgpu_wddm_level_copy);
        CHECK(level_copy[first + level].bytes == bytes &&
              level_copy[first + level].draws_before == draws_before);
        CHECK(sent->level.copy.magic == OSVGPU_WDDM_COMMAND_MAGIC &&
              sent->level.copy.version == OSVGPU_WDDM_COMMAND_VERSION &&
              sent->level.copy.size == bytes &&
              sent->level.copy.operation == OSVGPU_WDDM_COMMAND_COPY_COLOR_LEVEL);
        CHECK(!sent->level.copy.source_x && !sent->level.copy.source_y &&
              !sent->level.copy.destination_x && !sent->level.copy.destination_y &&
              sent->level.copy.width == widths[level] &&
              sent->level.copy.height == heights[level] &&
              sent->level.destination_level == level);
        CHECK(!level || sent->source_level == level);
        /* Handle 4 is the chain. */
        CHECK(level_copy[first + level].from.hAllocation == 4 &&
              !level_copy[first + level].from.WriteOperation &&
              level_copy[first + level].to.hAllocation == into &&
              level_copy[first + level].to.WriteOperation);
    }
    return 0;
}

/* The texel at (x, y) of level `level` of a converted chain, or for a
 * block-compressed format the 4x4 block of one colour at block (x, y): into
 * `source` as the application's format holds it, and returned as video memory
 * holds it. It depends on the position, so that a texel or a block in the wrong
 * place of its level shows (card #358); texels inside one block are alike. */
static UINT converted_texel(D3DDDIFORMAT format, UINT level, UINT x, UINT y, BYTE *source,
                            UINT *size)
{
    static const UINT narrow[4] = {0x1234u, 0xabcdu, 0x7c1fu, 0x83e0u};
    if (format == D3DDDIFMT_DXT1 || format == D3DDDIFMT_DXT3 || format == D3DDDIFMT_DXT5) {
        *size = format == D3DDDIFMT_DXT1 ? 8u : 16u;
        return solid_block(format, source, level * 60u + y * 17u + x + 2u);
    }
    /* Neighbours in a row and in a column differ, for the one-byte formats in
     * their one byte. */
    UINT v = narrow[level] + x * 0x0103u + y * 0x1043u;
    if (format == D3DDDIFMT_A8R8G8B8) {
        *size = 4;
        v = (((0x40u + level) << 24 | 0x00560000u) | narrow[level]) + x + y * 256u;
        memcpy(source, &v, 4);
        return v;
    }
    *size = format == D3DDDIFMT_L8 || format == D3DDDIFMT_A8 ? 1u : 2u;
    v &= *size == 1 ? 0xffu : 0xffffu;
    memcpy(source, &v, *size);
    if (format == D3DDDIFMT_L8)
        return 0xff000000u | v * 0x010101u;
    if (format == D3DDDIFMT_A8)
        return v << 24;
    if (format == D3DDDIFMT_A8L8)
        return (v >> 8) << 24 | (v & 255u) * 0x010101u;
    if (format == D3DDDIFMT_R5G6B5)
        return opaque565(v);
    if (format == D3DDDIFMT_A4R4G4B4)
        return (v >> 12) * 17u << 24 | ((v >> 8) & 15u) * 17u << 16 |
            ((v >> 4) & 15u) * 17u << 8 | (v & 15u) * 17u;
    return (format == D3DDDIFMT_X1R5G5B5 || v >> 15 ? 0xff000000u : 0) |
        five((v >> 10) & 31u) << 16 | five((v >> 5) & 31u) << 8 | five(v & 31u);
}

/* The rows of a level of the application's format, each texel or block its
 * position's: `pitch` bytes apart. */
static void fill_level(D3DDDIFORMAT format, UINT level, BYTE *to, UINT pitch,
                       UINT width, UINT height)
{
    const BOOL blocks = format == D3DDDIFMT_DXT1 || format == D3DDDIFMT_DXT3 ||
        format == D3DDDIFMT_DXT5;
    const UINT across = blocks ? (width + 3u) / 4u : width;
    for (UINT y = 0; y < (blocks ? (height + 3u) / 4u : height); ++y)
        for (UINT x = 0; x < across; ++x) {
            BYTE one[16];
            UINT size = 0;
            converted_texel(format, level, x, y, one, &size);
            memcpy(to + (size_t)y * pitch + (size_t)x * size, one, size);
        }
}

/* Whether every texel the level copies read, where the miniport works each
 * level of the 65x9 chain out to be, is its position's converted texel.
 * Levels outside written_levels must still contain the initial canary.
 * A partial Blt replaces only its destination rectangle with source texels. */
static int levels_converted(D3DDDIFORMAT format, UINT written_levels,
                            const D3DDDIARG_BLT *partial)
{
    static const UINT widths[4] = {65, 32, 16, 8}, heights[4] = {9, 4, 2, 1};
    for (UINT level = 0; level < 4; ++level) {
        uint64_t offset = 0;
        uint32_t width = 65, height = 9, pitch = texture_allocation.pitch;
        if (level)
            CHECK(!osvgpu_linear_level_make(65, 9, level, &offset, &width, &height, &pitch));
        CHECK(width == widths[level] && height == heights[level]);
        const BOOL blocks = format == D3DDDIFMT_DXT1 || format == D3DDDIFMT_DXT3 ||
            format == D3DDDIFMT_DXT5;
        for (UINT y = 0; y < height; ++y)
            for (UINT x = 0; x < width; ++x) {
                BYTE one[16];
                UINT size = 0;
                UINT sx = x, sy = y, source_level = level;
                if (partial && level == partial->DstSubResourceIndex &&
                    (LONG)x >= partial->DstRect.left && (LONG)x < partial->DstRect.right &&
                    (LONG)y >= partial->DstRect.top && (LONG)y < partial->DstRect.bottom) {
                    sx = x - partial->DstRect.left + partial->SrcRect.left;
                    sy = y - partial->DstRect.top + partial->SrcRect.top;
                    source_level = partial->SrcSubResourceIndex;
                }
                const UINT expected = (written_levels & (1u << level)) ?
                    converted_texel(format, source_level, blocks ? sx / 4u : sx,
                                    blocks ? sy / 4u : sy, one, &size) : 0x5a5a5a5au;
                UINT stored;
                memcpy(&stored, texture_pages + offset + (size_t)y * pitch + 4u * x, 4);
                if (stored != expected) {
                    printf("format %u level %u texel %u,%u is %08x, expected %08x\n",
                           (unsigned)format, level, x, y, stored, expected);
                    return 1;
                }
            }
    }
    return 0;
}

/* A mip filter on a chain whose application format is not 32-bit (card #345):
 * every level is converted into video memory by the copies from system memory
 * (as UpdateTexture makes them) or, for a dynamic chain, by each level's unlock,
 * and the draw reads the block-linear copy made from those levels. */
static int check_converted_chains(HANDLE device, const D3DDDI_DEVICEFUNCS *funcs,
    const D3DDDIARG_CREATERESOURCE *base, const D3DDDIARG_DRAWPRIMITIVE2 *draw)
{
    static const D3DDDIFORMAT formats[] = {D3DDDIFMT_R5G6B5, D3DDDIFMT_X1R5G5B5,
        D3DDDIFMT_A1R5G5B5, D3DDDIFMT_A4R4G4B4, D3DDDIFMT_A8L8, D3DDDIFMT_L8,
        D3DDDIFMT_A8, D3DDDIFMT_DXT1, D3DDDIFMT_DXT3, D3DDDIFMT_DXT5,
        D3DDDIFMT_A8R8G8B8};
    static const UINT widths[4] = {65, 32, 16, 8}, heights[4] = {9, 4, 2, 1};
    static BYTE system[4][9 * 512];
    const struct osvgpu_wddm_textured_draw *sent = (const void *)draw_commands;
    D3DDDIARG_TEXTURESTAGESTATE filter = {0, D3DDDITSS_MIPFILTER, D3DTEXF_NONE};
    const UINT all_levels = (1u << ARRAYSIZE(widths)) - 1u;
    /* Copy a two-block-wide row into the middle of level 1, leaving the
     * surrounding texels and the other levels as they were. */
    const D3DDDIARG_BLT partial = {
        .SrcSubResourceIndex = 1, .DstSubResourceIndex = 1,
        .SrcRect = {4, 0, 12, 4}, .DstRect = {16, 0, 24, 4},
    };
    UINT updated = 0, locked = 0;
    for (UINT n = 0; n < ARRAYSIZE(formats); ++n)
        for (UINT dynamic = 0; dynamic < 2; ++dynamic) {
            const D3DDDIFORMAT format = formats[n];
            /* A8R8G8B8 is not converted; here for its dynamic chain only. */
            if (format == D3DDDIFMT_A8R8G8B8 && !dynamic)
                continue;
            const UINT block = format == D3DDDIFMT_DXT1 ? 8u :
                format == D3DDDIFMT_DXT3 || format == D3DDDIFMT_DXT5 ? 16u : 0u;
            D3DDDIARG_CREATERESOURCE video = *base;
            video.hResource = &runtime_texture;
            video.Format = format;
            video.Flags = (D3DDDI_RESOURCEFLAGS){.Texture = 1,
                .NotLockable = !dynamic, .Dynamic = dynamic};
            CHECK(create_resource(funcs, device, &video) == S_OK);
            CHECK(texture_allocation.format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM &&
                  texture_allocation.pitch == 512);
            memset(texture_pages, 0x5a, texture_allocation.allocation_bytes);
            if (dynamic) {
                for (UINT level = 0; level < 4; ++level) {
                    D3DDDIARG_LOCK lock = {.hResource = video.hResource,
                                           .SubResourceIndex = level};
                    const D3DDDIARG_UNLOCK unlock = {.hResource = video.hResource,
                                                     .SubResourceIndex = level};
                    CHECK(funcs->pfnLock(device, &lock) == S_OK && lock.pSurfData);
                    fill_level(format, level, lock.pSurfData, lock.Pitch,
                               widths[level], heights[level]);
                    CHECK(funcs->pfnUnlock(device, &unlock) == S_OK);
                }
                ++locked;
                CHECK(!levels_converted(format, all_levels, NULL));
            } else {
                D3DDDI_SURFACEINFO surfaces[4];
                for (UINT level = 0; level < 4; ++level) {
                    BYTE one[16];
                    UINT size = 0;
                    converted_texel(format, level, 0, 0, one, &size); /* for its size */
                    const UINT pitch = block ? (widths[level] + 3u) / 4u * block :
                        (widths[level] * size + 3u) & ~3u;
                    fill_level(format, level, system[level], pitch,
                               widths[level], heights[level]);
                    surfaces[level] = (D3DDDI_SURFACEINFO){.Width = widths[level],
                        .Height = heights[level], .pSysMem = system[level],
                        .SysMemPitch = pitch};
                }
                D3DDDIARG_CREATERESOURCE cpu = {.hResource = system,
                    .Pool = D3DDDIPOOL_SYSTEMMEM, .Format = format, .pSurfList = surfaces,
                    .SurfCount = 4, .MipLevels = 4, .Flags = {.Texture = 1}};
                CHECK(create_resource(funcs, device, &cpu) == S_OK);
                const D3DDDIARG_TEXBLT1 upload = {.hDstResource = video.hResource,
                    .hSrcResource = cpu.hResource, .SrcRect = {0, 0, 65, 9}};
                CHECK(funcs->pfnTexBlt1(device, &upload) == S_OK);
                ++updated;
                CHECK(!levels_converted(format, all_levels, NULL));
                /* Upload each level directly, out of order. An earlier Blt's
                 * level must keep its contents and later levels must keep the canary. */
                memset(texture_pages, 0x5a, texture_allocation.allocation_bytes);
                static const UINT order[] = {2, 0, 3, 1};
                UINT written_levels = 0;
                for (UINT i = 0; i < ARRAYSIZE(order); ++i) {
                    const UINT level = order[i];
                    const RECT whole = {0, 0, widths[level], heights[level]};
                    const D3DDDIARG_BLT blt = {
                        .hSrcResource = cpu.hResource, .SrcSubResourceIndex = level,
                        .hDstResource = video.hResource, .DstSubResourceIndex = level,
                        .SrcRect = whole, .DstRect = whole,
                    };
                    CHECK(funcs->pfnBlt(device, &blt) == S_OK);
                    written_levels |= 1u << level;
                    CHECK(!levels_converted(format, written_levels, NULL));
                }
                CHECK(written_levels == all_levels);
                D3DDDIARG_BLT patch = partial;
                patch.hSrcResource = cpu.hResource;
                patch.hDstResource = video.hResource;
                CHECK(funcs->pfnBlt(device, &patch) == S_OK);
                CHECK(!levels_converted(format, all_levels, &partial));
                CHECK(funcs->pfnDestroyResource(device, cpu.hResource) == S_OK);
                for (UINT level = 0; level < ARRAYSIZE(widths); ++level) {
                    const D3DDDIARG_COLORFILL fill = {
                        .hResource = video.hResource, .SubResourceIndex = level,
                        .DstRect = {0, 0, widths[level], heights[level]}, .Color = 0xff123456u,
                    };
                    CHECK(funcs->pfnColorFill(device, &fill) == D3DERR_NOTAVAILABLE);
                    CHECK(!levels_converted(format, all_levels, &partial));
                }
            }
            CHECK(funcs->pfnSetTexture(device, 0, video.hResource) == S_OK);
            filter.Value = D3DTEXF_LINEAR;
            CHECK(funcs->pfnSetTextureStageState(device, &filter) == S_OK);
            level_copy_count = 0;
            const unsigned drawn = plain_draws, owned = own_count;
            memset(draw_commands, 0, sizeof(struct osvgpu_wddm_textured_draw));
            CHECK(funcs->pfnDrawPrimitive2(device, draw) == S_OK);
            CHECK(plain_draws == drawn + 1u && own_count == owned + 1u);
            const D3DKMT_HANDLE into = OWN_FIRST + own_count - 1u;
            CHECK(check_mip_copies(0, into, drawn + counted_draws) == 0);
            CHECK(sent->textures.samplers[1][0].mip_filter == 2 &&
                  !sent->textures.views[1][0].format &&
                  draw_list[sent->textures.allocations[1][0]].hAllocation == into);
            /* The copies read the levels; they leave them as they were. */
            CHECK(!levels_converted(format, all_levels, dynamic ? NULL : &partial));
            filter.Value = D3DTEXF_NONE;
            CHECK(funcs->pfnSetTextureStageState(device, &filter) == S_OK);
            CHECK(funcs->pfnDestroyResource(device, video.hResource) == S_OK);
        }
    CHECK(updated == 10u && locked == 11u);
    printf("D3D9 mip filter on converted chains: %u filled from system memory and %u "
           "dynamic, each level converted where the copies read it and drawn from the "
           "block-linear copy passed\n", updated, locked);
    printf("D3D9 Blt and ColorFill on %u converted chains: whole-level and offset partial uploads, "
           "non-writing ColorFill refusals passed\n", updated);
    level_copy_count = 0;
    return 0;
}

/* A mip filter on a chain: the draw reads a block-linear copy, filled level by
 * level before each such draw. */
static int check_mip_filter(PFND3DDDI_OPENADAPTER open,
    const D3DDDIARG_CREATEDEVICE *base, const D3DDDI_DEVICECALLBACKS *base_callbacks,
    D3DDDI_DEVICEFUNCS *funcs)
{
    D3DDDI_ADAPTERCALLBACKS adapter_callbacks = {.pfnQueryAdapterInfoCb = query_info};
    D3DDDI_DEVICECALLBACKS callbacks = *base_callbacks;
    callbacks.pfnCreateContextCb = draw_context;
    callbacks.pfnRenderCb = draw_render;
    callbacks.pfnAllocateCb = draw_allocate;
    callbacks.pfnDeallocateCb = draw_deallocate;
    callbacks.pfnDeallocate2Cb = draw_deallocate2;
    callbacks.pfnMakeResidentCb = draw_resident;
    callbacks.pfnLockCb = draw_lock;
    callbacks.pfnUnlockCb = draw_unlock;
    callbacks.pfnSignalSynchronizationObject2Cb = draw_signal;

    const D3DDDI_SURFACEINFO surface = {.Width = 65, .Height = 9};
    const D3DDDI_SURFACEINFO chain_surfaces[4] = {
        {.Width = 65, .Height = 9}, {.Width = 32, .Height = 4},
        {.Width = 16, .Height = 2}, {.Width = 8, .Height = 1}};
    const D3DDDIARG_VIEWPORTINFO viewport = {.Width = 65, .Height = 9};
    const D3DDDIVERTEXELEMENT elements[] = {
        {0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITIONT, 0},
        {0, 16, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 0},
        {0, 20, D3DDECLTYPE_FLOAT2, 0, D3DDECLUSAGE_TEXCOORD, 0},
    };
    static const BYTE vertices[3 * 28];
    const D3DDDIARG_SETSTREAMSOURCEUM source = {.Stride = 28};
    const D3DDDIARG_DRAWPRIMITIVE2 draw = {.PrimitiveType = D3DPT_TRIANGLELIST,
                                           .PrimitiveCount = 1};
    const struct osvgpu_wddm_textured_draw *sent = (const void *)draw_commands;
    D3DDDIARG_TEXTURESTAGESTATE filter = {0, D3DDDITSS_MIPFILTER, D3DTEXF_POINT};

    /* Both copies are needed: a miniport with one of them is asked for neither,
     * and the draw is refused. The third has both. */
    static const UINT features[3] = {OSVGPU_UMD_FEATURE3_COLOR_LEVEL_COPY,
        OSVGPU_UMD_FEATURE3_LINEAR_LEVEL_SOURCE,
        OSVGPU_UMD_FEATURE3_COLOR_LEVEL_COPY | OSVGPU_UMD_FEATURE3_LINEAR_LEVEL_SOURCE};
    for (UINT having = 0; having < 3; ++having) {
        D3DDDI_ADAPTERFUNCS adapter_funcs = {0};
        D3DDDIARG_OPENADAPTER adapter = {
            .hAdapter = &runtime_device, .Interface = 9,
            .pAdapterCallbacks = &adapter_callbacks, .pAdapterFuncs = &adapter_funcs,
        };
        extra_features3 = features[having] | OSVGPU_UMD_FEATURE3_LINEAR_LEVEL_VIEW;
        CHECK(open(&adapter) == S_OK);
        extra_features3 = 0;
        D3DDDIARG_CREATEDEVICE args = *base;
        args.hDevice = &runtime_device;
        args.pCallbacks = &callbacks;
        own_count = 0;
        ring_handle = 0;
        alpha_mode = FALSE;
        draw_status = ring_signal_status = allocate_status = deallocate_status = S_OK;
        omit_allocation = FALSE;
        level_copy_count = failing_level_copy = 0;
        CHECK(adapter_funcs.pfnCreateDevice(adapter.hAdapter, &args) == S_OK);
        const HANDLE device = args.hDevice;

        D3DDDIARG_CREATERESOURCE target = {
            .hResource = &runtime_target, .Pool = D3DDDIPOOL_LOCALVIDMEM,
            .Format = D3DDDIFMT_X8R8G8B8, .pSurfList = &surface, .SurfCount = 1,
            .Flags = {.RenderTarget = 1, .NotLockable = 1, .DiscardRenderTarget = 1},
        };
        CHECK(create_resource(funcs, device, &target) == S_OK);
        CHECK(funcs->pfnSetViewport(device, &viewport) == S_OK);
        D3DDDIARG_CREATEVERTEXSHADERDECL declaration = {.NumVertexElements = 3};
        CHECK(funcs->pfnCreateVertexShaderDecl(device, &declaration, elements) == S_OK);
        CHECK(funcs->pfnSetVertexShaderDecl(device, declaration.ShaderHandle) == S_OK);
        CHECK(funcs->pfnSetStreamSourceUm(device, &source, vertices) == S_OK);
        D3DDDIARG_CREATERESOURCE chain = {
            .hResource = &runtime_texture, .Pool = D3DDDIPOOL_LOCALVIDMEM,
            .Format = D3DDDIFMT_A8R8G8B8, .pSurfList = chain_surfaces,
            .SurfCount = 4, .MipLevels = 4, .Flags = {.Texture = 1, .NotLockable = 1},
        };
        CHECK(create_resource(funcs, device, &chain) == S_OK);
        CHECK(funcs->pfnSetTexture(device, 0, chain.hResource) == S_OK);

        /* Without a mip filter the draw reads the chain itself. */
        filter.Value = D3DTEXF_NONE;
        CHECK(funcs->pfnSetTextureStageState(device, &filter) == S_OK);
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
        CHECK(sent->draw.operation == OSVGPU_WDDM_COMMAND_TEXTURED_DRAW &&
              !sent->textures.samplers[1][0].mip_filter && !level_copy_count &&
              draw_list[sent->textures.allocations[1][0]].hAllocation == 4);
        const unsigned owned = own_count;

        filter.Value = D3DTEXF_POINT;
        CHECK(funcs->pfnSetTextureStageState(device, &filter) == S_OK);
        if (having < 2) {
            CHECK(funcs->pfnDrawPrimitive2(device, &draw) == D3DERR_NOTAVAILABLE);
            CHECK(!level_copy_count && own_count == owned);
            CHECK(funcs->pfnDestroyResource(device, chain.hResource) == S_OK);
            CHECK(funcs->pfnDestroyDevice(device) == S_OK);
            CHECK(adapter_funcs.pfnCloseAdapter(adapter.hAdapter) == S_OK);
            continue;
        }

        unsigned drawn = plain_draws;
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
        CHECK(plain_draws == drawn + 1u && own_count == owned + 1u);
        const UINT copy = own_count - 1u;
        const D3DKMT_HANDLE into = OWN_FIRST + copy;
        CHECK(check_mip_copies(0, into, drawn + counted_draws) == 0);
        /* The draw reads the copy: a point mip filter, the whole chain. */
        const UINT at = sent->textures.allocations[1][0];
        CHECK(sent->draw.operation == OSVGPU_WDDM_COMMAND_TEXTURED_DRAW &&
              sent->textures.srv_mask[1][0] == 1 && at == 4 &&
              draw_list[at].hAllocation == into && !draw_list[at].WriteOperation);
        CHECK(sent->textures.samplers[1][0].mip_filter == 1 &&
              !sent->textures.samplers[1][0].min_lod &&
              sent->textures.samplers[1][0].max_lod == 4095 &&
              !sent->textures.samplers[1][0].lod_bias &&
              !sent->textures.views[1][0].format && !sent->textures.views[1][0].first &&
              !sent->textures.views[1][0].count);
        /* The copy's description, and what the miniport's shared checks make of
         * it and of the draw: a block-linear chain, levels 0 to 3. The other
         * allocations get addresses of the test's, apart from the copy's. */
        const osvgpu_umd_resource_desc *made = &own[copy].desc;
        struct osvgpu_mip_layout layout;
        CHECK(made->format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM &&
              made->width == 65 && made->height == 9 &&
              made->flags == (OSVGPU_UMD_RESOURCE_TILED_MIPS |
                              (4u << OSVGPU_UMD_RESOURCE_MIP_SHIFT)) &&
              made->allocation_bytes % 4096u == 0 &&
              !osvgpu_mip_layout_from_resource(made->format, made->width, made->height,
                  made->pitch, made->allocation_bytes, made->flags, &layout) &&
              layout.count == 4);
        struct osvgpu_draw_allocation records[5] = {0};
        for (UINT i = 0; i < 4; ++i)
            records[i] = (struct osvgpu_draw_allocation){
                .gpu_va = 0x20000000ull + i * 0x100000ull, .bytes = 4096};
        records[at] = (struct osvgpu_draw_allocation){
            0x10000000ull, made->allocation_bytes, made->flags, made->width,
            made->height, made->pitch, made->format};
        uint32_t header[8];
        CHECK(!osvgpu_resource_view_header(&records[at], &sent->textures.views[1][0],
                  header) &&
              ((header[2] >> 21) & 7u) == 3u && (header[3] >> 28) == 3u &&
              header[7] == 3u << 4);
        CHECK(!osvgpu_textures_validate(&sent->textures, records, 5, sent->draw.target));

        /* A second draw copies again, into the same allocation, so whatever the
         * chain holds by then is what is sampled. */
        filter.Value = D3DTEXF_LINEAR;
        CHECK(funcs->pfnSetTextureStageState(device, &filter) == S_OK);
        drawn = plain_draws;
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
        CHECK(plain_draws == drawn + 1u && own_count == owned + 1u &&
              sent->textures.samplers[1][0].mip_filter == 2 &&
              draw_list[sent->textures.allocations[1][0]].hAllocation == into);
        CHECK(check_mip_copies(4, into, drawn + counted_draws) == 0);

        /* A copy that fails is the draw's result: nothing is copied after it
         * and nothing is drawn. */
        level_copy_count = 0;
        failing_level_copy = 2;
        drawn = plain_draws;
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == E_OUTOFMEMORY);
        CHECK(level_copy_count == 2 && plain_draws == drawn);
        level_copy_count = failing_level_copy = 0;

        /* Beside a depth buffer the draw's list is longer; the copy is in it,
         * not the chain. */
        D3DDDI_SURFACEINFO zsurface = surface;
        D3DDDIARG_CREATERESOURCE zbuffer = {
            .hResource = &runtime_depth, .Pool = D3DDDIPOOL_LOCALVIDMEM,
            .Format = D3DDDIFMT_D24S8, .pSurfList = &zsurface, .SurfCount = 1,
            .Flags = {.ZBuffer = 1},
        };
        CHECK(create_resource(funcs, device, &zbuffer) == S_OK);
        D3DDDIARG_SETDEPTHSTENCIL depth = {.hZBuffer = zbuffer.hResource};
        CHECK(funcs->pfnSetDepthStencil(device, &depth) == S_OK);
        const D3DDDIARG_RENDERSTATE z_on = {D3DDDIRS_ZENABLE, D3DZB_TRUE},
            z_less = {D3DDDIRS_ZFUNC, D3DCMP_LESSEQUAL};
        CHECK(funcs->pfnSetRenderState(device, &z_on) == S_OK &&
              funcs->pfnSetRenderState(device, &z_less) == S_OK);
        drawn = plain_draws;
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
        CHECK(plain_draws == drawn + 1u && sent->draw.depth_control &&
              sent->textures.allocations[1][0] == 5 && draw_list[5].hAllocation == into &&
              !draw_list[5].WriteOperation);
        for (UINT i = 0; i < 7; ++i)
            CHECK(draw_list[i].hAllocation != 4);
        CHECK(check_mip_copies(0, into, drawn + counted_draws) == 0);
        depth.hZBuffer = NULL;
        D3DDDIARG_RENDERSTATE z_off = {D3DDDIRS_ZENABLE, D3DZB_FALSE};
        CHECK(funcs->pfnSetRenderState(device, &z_off) == S_OK);

        /* D3DSAMP_MAXMIPLEVEL and D3DSAMP_MIPMAPLODBIAS with a mip filter go
         * into the sampler, as its smallest LOD and its bias in 256ths. The
         * copy is still the whole chain, read through the plain view. The bias
         * bits: 0.5, -0.5, 1, -16, 16 - 1/256, -0, half a step either way and a
         * quarter step. */
        static const struct { DWORD level, bits; UINT min_lod; INT bias; } taken[] = {
            {0, 0, 0, 0}, {1, 0, 256, 0}, {3, 0, 768, 0},
            {0, 0x3f000000u, 0, 128}, {0, 0xbf000000u, 0, -128},
            {2, 0x3f800000u, 512, 256},
            {0, 0xc1800000u, 0, -4096}, {3, 0x417ff000u, 768, 4095},
            {0, 0x80000000u, 0, 0}, {0, 0x3b000000u, 0, 1}, {0, 0xbb000000u, 0, -1},
            {0, 0x3a800000u, 0, 0},
        };
        D3DDDIARG_TEXTURESTAGESTATE largest = {0, D3DDDITSS_MAXMIPLEVEL, 0},
            biased = {0, D3DDDITSS_MIPMAPLODBIAS, 0};
        for (UINT i = 0; i < sizeof(taken) / sizeof(taken[0]); ++i) {
            largest.Value = taken[i].level;
            biased.Value = taken[i].bits;
            CHECK(funcs->pfnSetTextureStageState(device, &largest) == S_OK &&
                  funcs->pfnSetTextureStageState(device, &biased) == S_OK);
            level_copy_count = 0;
            drawn = plain_draws;
            CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
            CHECK(plain_draws == drawn + 1u);
            CHECK(check_mip_copies(0, into, drawn + counted_draws) == 0);
            const struct osvgpu_texture_sampler *used = &sent->textures.samplers[1][0];
            CHECK(used->mip_filter == 2 && used->min_lod == taken[i].min_lod &&
                  used->max_lod == 4095 && used->lod_bias == taken[i].bias);
            CHECK(!sent->textures.views[1][0].format && !sent->textures.views[1][0].first &&
                  !sent->textures.views[1][0].count);
            /* The miniport's shared rules take the table, and the hardware words
             * carry the two values: LOD limits in word 2, the bias in word 1. */
            uint32_t words[8];
            CHECK(!osvgpu_sampler_header_borders(used, sent->textures.borders, words) &&
                  (words[2] & 0xfffu) == taken[i].min_lod &&
                  ((words[2] >> 12) & 0xfffu) == 4095u &&
                  ((words[1] >> 12) & 0x1fffu) == ((UINT)taken[i].bias & 0x1fffu));
            CHECK(sent->textures.allocations[1][0] == at &&
                  !osvgpu_textures_validate(&sent->textures, records, 5, sent->draw.target));
        }

        /* Refused, with nothing copied: a level the four-level chain does not
         * have, a bias the packet cannot hold (16, a step below -16, a NaN, both
         * infinities, the largest float), and another mip filter. */
        static const D3DDDIARG_TEXTURESTAGESTATE refused[] = {
            {0, D3DDDITSS_MAXMIPLEVEL, 4}, {0, D3DDDITSS_MAXMIPLEVEL, 16},
            {0, D3DDDITSS_MAXMIPLEVEL, 0x01000000u},
            {0, D3DDDITSS_MAXMIPLEVEL, 0xffffffffu},
            {0, D3DDDITSS_MIPMAPLODBIAS, 0x41800000u},
            /* Below 16, but its 256ths round to 4096, one past the packet's. */
            {0, D3DDDITSS_MIPMAPLODBIAS, 0x417fffffu},
            {0, D3DDDITSS_MIPMAPLODBIAS, 0xc1800800u},
            {0, D3DDDITSS_MIPMAPLODBIAS, 0x7fc00000u},
            {0, D3DDDITSS_MIPMAPLODBIAS, 0x7f800000u},
            {0, D3DDDITSS_MIPMAPLODBIAS, 0xff800000u},
            {0, D3DDDITSS_MIPMAPLODBIAS, 0x7f7fffffu},
            {0, D3DDDITSS_MIPFILTER, D3DTEXF_ANISOTROPIC},
        };
        largest.Value = biased.Value = 0;
        CHECK(funcs->pfnSetTextureStageState(device, &largest) == S_OK &&
              funcs->pfnSetTextureStageState(device, &biased) == S_OK);
        level_copy_count = 0;
        for (UINT i = 0; i < sizeof(refused) / sizeof(refused[0]); ++i) {
            D3DDDIARG_TEXTURESTAGESTATE other = refused[i];
            CHECK(funcs->pfnSetTextureStageState(device, &other) == S_OK);
            drawn = plain_draws;
            const HRESULT status = funcs->pfnDrawPrimitive2(device, &draw);
            if (status != D3DERR_NOTAVAILABLE || level_copy_count || plain_draws != drawn) {
                printf("refusal %u: status 0x%08lx, %u copies\n", i, (unsigned long)status,
                       level_copy_count);
                return 1;
            }
            other.Value = other.State == D3DDDITSS_MIPFILTER ? D3DTEXF_LINEAR : 0;
            CHECK(funcs->pfnSetTextureStageState(device, &other) == S_OK);
            CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
            CHECK(level_copy_count == 4);
            level_copy_count = 0;
        }

        /* Without a mip filter the bias is left out, as before, and MAXMIPLEVEL
         * names the one level through a view, not through the sampler. */
        filter.Value = D3DTEXF_NONE;
        largest.Value = 2;
        biased.Value = 0x3f800000u;
        CHECK(funcs->pfnSetTextureStageState(device, &filter) == S_OK &&
              funcs->pfnSetTextureStageState(device, &largest) == S_OK &&
              funcs->pfnSetTextureStageState(device, &biased) == S_OK);
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
        CHECK(!level_copy_count && !sent->textures.samplers[1][0].mip_filter &&
              !sent->textures.samplers[1][0].min_lod &&
              !sent->textures.samplers[1][0].lod_bias &&
              sent->textures.views[1][0].format == OSVGPU_TEXTURE_LINEAR_LEVEL_VIEW &&
              sent->textures.views[1][0].first == 2 &&
              draw_list[sent->textures.allocations[1][0]].hAllocation == 4);
        filter.Value = D3DTEXF_LINEAR;
        largest.Value = biased.Value = 0;
        CHECK(funcs->pfnSetTextureStageState(device, &filter) == S_OK &&
              funcs->pfnSetTextureStageState(device, &largest) == S_OK &&
              funcs->pfnSetTextureStageState(device, &biased) == S_OK);
        level_copy_count = 0;

        /* The copy goes with its chain. */
        CHECK(own[copy].live);
        CHECK(funcs->pfnDestroyResource(device, chain.hResource) == S_OK);
        CHECK(!own[copy].live);

        /* An X8R8G8B8 chain is the same bytes, and is taken too. */
        chain.hResource = &runtime_texture;
        chain.Format = D3DDDIFMT_X8R8G8B8;
        CHECK(create_resource(funcs, device, &chain) == S_OK);
        CHECK(funcs->pfnSetTexture(device, 0, chain.hResource) == S_OK);
        drawn = plain_draws;
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
        CHECK(plain_draws == drawn + 1u && level_copy_count == 4 &&
              sent->textures.samplers[1][0].mip_filter == 2);
        CHECK(funcs->pfnDestroyResource(device, chain.hResource) == S_OK);

        CHECK(!check_converted_chains(device, funcs, &chain, &draw));

        /* A texture of one level has nothing to filter to: no copy, and neither
         * a level nor a bias in the sampler. */
        chain.hResource = &runtime_texture;
        chain.Format = D3DDDIFMT_A8R8G8B8;
        chain.pSurfList = &surface;
        chain.SurfCount = chain.MipLevels = 1;
        CHECK(create_resource(funcs, device, &chain) == S_OK);
        CHECK(funcs->pfnSetTexture(device, 0, chain.hResource) == S_OK);
        filter.Value = D3DTEXF_LINEAR;
        largest.Value = 3;
        biased.Value = 0x3f800000u;
        CHECK(funcs->pfnSetTextureStageState(device, &filter) == S_OK &&
              funcs->pfnSetTextureStageState(device, &largest) == S_OK &&
              funcs->pfnSetTextureStageState(device, &biased) == S_OK);
        level_copy_count = 0;
        CHECK(funcs->pfnDrawPrimitive2(device, &draw) == S_OK);
        CHECK(!level_copy_count && !sent->textures.samplers[1][0].mip_filter &&
              !sent->textures.samplers[1][0].min_lod &&
              !sent->textures.samplers[1][0].lod_bias &&
              !sent->textures.views[1][0].format &&
              draw_list[sent->textures.allocations[1][0]].hAllocation == 4);
        CHECK(funcs->pfnDestroyResource(device, chain.hResource) == S_OK);

        /* A mip-filtered draw past one draw's capacity (card #356): 1026 vertices
         * of the combiner's 64 bytes are two parts, each behind its own four
         * copies of the chain. */
        chain.hResource = &runtime_texture;
        chain.pSurfList = chain_surfaces;
        chain.SurfCount = chain.MipLevels = 4;
        CHECK(create_resource(funcs, device, &chain) == S_OK);
        CHECK(funcs->pfnSetTexture(device, 0, chain.hResource) == S_OK);
        static const D3DDDIARG_TEXTURESTAGESTATE added[] = {
            {0, D3DDDITSS_COLOROP, D3DTOP_ADD}, {0, D3DDDITSS_COLORARG1, D3DTA_TEXTURE},
            {0, D3DDDITSS_COLORARG2, D3DTA_DIFFUSE}, {0, D3DDDITSS_MIPFILTER, D3DTEXF_LINEAR},
            {0, D3DDDITSS_MAXMIPLEVEL, 0}, {0, D3DDDITSS_MIPMAPLODBIAS, 0},
        };
        for (UINT i = 0; i < ARRAYSIZE(added); ++i)
            CHECK(funcs->pfnSetTextureStageState(device, &added[i]) == S_OK);
        static const BYTE many[1026 * 28];
        CHECK(funcs->pfnSetStreamSourceUm(device, &source, many) == S_OK);
        const D3DDDIARG_DRAWPRIMITIVE2 large = {.PrimitiveType = D3DPT_TRIANGLELIST,
                                                .PrimitiveCount = 342};
        level_copy_count = 0;
        const unsigned parts_before = plain_draws, draws_made = plain_draws + counted_draws;
        CHECK(funcs->pfnDrawPrimitive2(device, &large) == S_OK);
        CHECK(plain_draws == parts_before + 2u && level_copy_count == 8);
        for (UINT i = 0; i < 8; ++i)
            CHECK(level_copy[i].draws_before == draws_made + i / 4u &&
                  level_copy[i].packet.level.destination_level == i % 4u);
        CHECK(sent->draw.operation == OSVGPU_WDDM_COMMAND_TEXTURED_DRAW &&
              sent->draw.count == 3 && sent->draw.buffers[0].stride == 64 &&
              sent->textures.samplers[1][0].mip_filter == 2 &&
              draw_list[sent->textures.allocations[1][0]].hAllocation ==
                  level_copy[7].to.hAllocation);
        level_copy_count = 0;
        CHECK(funcs->pfnDestroyResource(device, chain.hResource) == S_OK);
        CHECK(funcs->pfnDestroyResource(device, zbuffer.hResource) == S_OK);
        CHECK(funcs->pfnDestroyDevice(device) == S_OK);
        CHECK(adapter_funcs.pfnCloseAdapter(adapter.hAdapter) == S_OK);
    }
    CHECK(!unexpected_callback);
    puts("D3D9 mip filter on a chain: point and linear drawn from a block-linear copy "
         "filled before each draw; MAXMIPLEVEL and LOD bias in the sampler; refusals passed");
    return 0;
}
#endif

int main(void)
{
    HMODULE dll = LoadLibraryW(L"osvgpu-wddm-umd.dll");
    CHECK(dll != NULL);
    FARPROC proc = GetProcAddress(dll, "OpenAdapter");
    PFND3DDDI_OPENADAPTER open;
    CHECK(proc != NULL);
    _Static_assert(sizeof(open) == sizeof(proc), "export pointer ABI");
    memcpy(&open, &proc, sizeof(open));

    D3DDDI_ADAPTERCALLBACKS adapter_callbacks = {.pfnQueryAdapterInfoCb = query_info};
    D3DDDI_ADAPTERFUNCS adapter_funcs = {0};
    D3DDDIARG_OPENADAPTER adapter = {
        .hAdapter = &runtime_device, .Interface = 9,
        .pAdapterCallbacks = &adapter_callbacks, .pAdapterFuncs = &adapter_funcs,
    };
    CHECK(open(&adapter) == S_OK);
#if OSVGPU_INTERNAL_D3D9_HAL
    CHECK(adapter.DriverVersion == D3D_UMD_INTERFACE_VERSION_WDDM2_0);
#else
    CHECK(adapter.DriverVersion == D3D_UMD_INTERFACE_VERSION);
#endif

    D3DDDI_DEVICECALLBACKS callbacks = {.pfnCreateContextCb = create_context};
#if OSVGPU_INTERNAL_D3D9_HAL
    callbacks.pfnCreatePagingQueueCb = create_queue;
    callbacks.pfnDestroyPagingQueueCb = destroy_queue;
    callbacks.pfnMakeResidentCb = make_resident;
    callbacks.pfnWaitForSynchronizationObjectFromCpuCb = wait_paging;
#endif
    D3DDDI_DEVICEFUNCS funcs;
    unsigned char original_funcs[sizeof(funcs)];
    D3DDDIARG_CREATEDEVICE args = {
        .hDevice = &runtime_device, .Interface = 9,
        .Flags = {.AllowMultithreading = 1, .AllowFlipBatching = 1},
        .pCallbacks = &callbacks, .pDeviceFuncs = &funcs,
    };
    D3DDDIARG_CREATEDEVICE original;
    memcpy(&original, &args, sizeof(args));
    memset(&funcs, 0xa5, sizeof(funcs));
    memcpy(original_funcs, &funcs, sizeof(funcs));

    CHECK(adapter_funcs.pfnCreateDevice(adapter.hAdapter, &args) == E_INVALIDARG);
    CHECK(creates == 0 && destroys == 0);
    callbacks.pfnDestroyContextCb = destroy_context;
    args.Interface = 8;
    CHECK(adapter_funcs.pfnCreateDevice(adapter.hAdapter, &args) == D3DERR_NOTAVAILABLE);
    CHECK(creates == 0 && destroys == 0);
    args.Interface = 9;
    create_status = E_ACCESSDENIED;
    CHECK(adapter_funcs.pfnCreateDevice(adapter.hAdapter, &args) == E_ACCESSDENIED);
    CHECK(creates == 1 && destroys == 0);
    create_status = S_OK;
    omit_context = TRUE;
    CHECK(adapter_funcs.pfnCreateDevice(adapter.hAdapter, &args) == E_FAIL);
    CHECK(creates == 2 && destroys == 0);
    CHECK(!memcmp(&args, &original, sizeof(args)));
    CHECK(!memcmp(&funcs, original_funcs, sizeof(funcs)));

    omit_context = FALSE;
    CHECK(adapter_funcs.pfnCreateDevice(adapter.hAdapter, &args) == S_OK);
    CHECK(creates == 3 && args.hDevice && args.hDevice != &runtime_device);
    original.hDevice = args.hDevice;
    CHECK(!memcmp(&args, &original, sizeof(args)));
    CHECK(funcs.pfnDestroyDevice && funcs.pfnDestroyResource &&
          funcs.pfnLock && funcs.pfnUnlock && funcs.pfnBlt);
#if OSVGPU_INTERNAL_D3D9_HAL
    /* What the runtime requires of a WDDM 2.0 device, and the calls it makes
     * while creating one and while drawing pre-transformed vertices. Without
     * pfnRename it locks its vertex buffer with pfnLock. */
    CHECK(!funcs.pfnCreateResource && !funcs.pfnFlush && !funcs.pfnPresent &&
          funcs.pfnFlush1 && funcs.pfnPresent1 && funcs.pfnSetRenderState &&
          funcs.pfnUpdateWInfo && funcs.pfnSetViewport && funcs.pfnSetScissorRect &&
          funcs.pfnSetDepthStencil && funcs.pfnDrawPrimitive2 && funcs.pfnDrawPrimitive &&
          funcs.pfnDrawIndexedPrimitive2 &&
          funcs.pfnDrawIndexedPrimitive && funcs.pfnSetIndices && funcs.pfnSetIndicesUm && !funcs.pfnAcquireResource &&
          !funcs.pfnReleaseResource);
#else
    CHECK(funcs.pfnCreateResource && funcs.pfnFlush && !funcs.pfnSetRenderState &&
          !funcs.pfnOpenResource &&
          !funcs.pfnSetViewport && !funcs.pfnSetScissorRect && !funcs.pfnSetDepthStencil);
#endif
#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WIN8
    CHECK(funcs.pfnCreateResource2 && funcs.pfnTexBlt1 && funcs.pfnVolBlt1 && funcs.pfnBufBlt1);
#endif
#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM1_3
#if OSVGPU_INTERNAL_D3D9_HAL
    CHECK(funcs.pfnCheckCounterInfo && funcs.pfnCheckCounter &&
          funcs.pfnUpdateSubresourceUP && funcs.pfnSetMarker && funcs.pfnSetMarkerMode);
#else
    CHECK(!funcs.pfnFlush1 && !funcs.pfnPresent1 && !funcs.pfnCheckCounterInfo &&
          !funcs.pfnCheckCounter && !funcs.pfnUpdateSubresourceUP &&
          !funcs.pfnSetMarker && !funcs.pfnSetMarkerMode);
#endif
#endif
#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM2_0
    D3DDDIARG_TRIMRESIDENCYSET trim = {.NumBytesToTrim = 4096};
    CHECK(funcs.pfnTrimResidencySet && funcs.pfnTrimResidencySet(args.hDevice, &trim) == S_OK);
#endif
    CHECK(check_resources(args.hDevice, &funcs) == 0);
    callbacks.pfnDestroyContextCb = NULL;
    CHECK(funcs.pfnDestroyDevice(args.hDevice) == S_OK && destroys == 1);

    callbacks.pfnDestroyContextCb = destroy_context;
    callbacks.pfnRenderCb = render_target;
    callbacks.pfnAllocateCb = allocate_target;
    callbacks.pfnDeallocateCb = deallocate_target;
    callbacks.pfnDeallocate2Cb = deallocate_synchronously;
    args.hDevice = &runtime_device;
    CHECK(adapter_funcs.pfnCreateDevice(adapter.hAdapter, &args) == S_OK && creates == 4);
    UINT pixel = 0x12345678;
    D3DDDI_SURFACEINFO surface = {.Width = 1, .Height = 1, .pSysMem = &pixel, .SysMemPitch = 4};
    D3DDDIARG_CREATERESOURCE live = {
        .hResource = &surface, .Pool = D3DDDIPOOL_SYSTEMMEM,
        .Format = D3DDDIFMT_X8R8G8B8, .pSurfList = &surface, .SurfCount = 1,
    };
    CHECK(create_resource(&funcs, args.hDevice, &live) == S_OK);
    CHECK(funcs.pfnSetRenderTarget && funcs.pfnClear && funcs.pfnColorFill);
    /* The device retains the callback given at creation. */
    callbacks.pfnRenderCb = NULL;
    CHECK(check_render_target(args.hDevice, &funcs, live.hResource) == 0);
    destroy_status = E_ACCESSDENIED;
    CHECK(funcs.pfnDestroyDevice(args.hDevice) == E_ACCESSDENIED && destroys == 2);
    CHECK(funcs.pfnDestroyDevice(NULL) == E_INVALIDARG && destroys == 2);
    /* The live target left on the device was never submitted. */
    CHECK(deallocations == 3 && synchronous_deallocations == 2 && !backing_committed());
    CHECK(address_committed(failed_target_backing));
    CHECK(VirtualFree((void *)failed_target_backing, 0, MEM_RELEASE));
    CHECK(pixel == 0x12345678);

    const D3DDDI_SURFACEINFO gpu_surface = {.Width = 65, .Height = 9};
    const D3DDDIARG_CLEAR clear = {.Flags = D3DCLEAR_TARGET, .FillColor = 0x341278e4};
    destroy_status = S_OK;
    short_replacement = FALSE;
    for (unsigned i = 0; i < 7; ++i) {
        callbacks.pfnRenderCb = i ? render_target : NULL;
        initial_command_size = i == 1 ? 1 : sizeof(commands[0]);
        initial_list_size = i == 2 ? 0 : 1;
        omit_command_buffer = i == 3;
        omit_allocation_list = i == 4;
        zero_next_command = i == 5;
        zero_next_list = i == 6;
        args.hDevice = &runtime_device;
        CHECK(adapter_funcs.pfnCreateDevice(adapter.hAdapter, &args) == S_OK);
        D3DDDIARG_CREATERESOURCE target = {
            .hResource = &runtime_target, .Pool = D3DDDIPOOL_VIDEOMEMORY,
            .Format = D3DDDIFMT_X8R8G8B8, .pSurfList = &gpu_surface, .SurfCount = 1,
            .Flags = {.RenderTarget = 1, .NotLockable = 1},
        };
        CHECK(create_resource(&funcs, args.hDevice, &target) == S_OK);
        D3DDDIARG_SETRENDERTARGET bind = {.hRenderTarget = target.hResource};
        CHECK(funcs.pfnSetRenderTarget(args.hDevice, &bind) == S_OK);
        if (zero_next_command || zero_next_list)
            CHECK(funcs.pfnClear(args.hDevice, &clear, 0, NULL) == S_OK);
        const unsigned submitted = renders;
        CHECK(funcs.pfnClear(args.hDevice, &clear, 0, NULL) == D3DERR_NOTAVAILABLE);
        CHECK(renders == submitted);
        CHECK(funcs.pfnDestroyDevice(args.hDevice) == S_OK);
    }
    callbacks.pfnLockCb = lock_readback;
    callbacks.pfnUnlockCb = unlock_readback;
    args.hDevice = &runtime_device;
    CHECK(adapter_funcs.pfnCreateDevice(adapter.hAdapter, &args) == S_OK);
    CHECK(check_readback(args.hDevice, &funcs) == 0);
    CHECK(check_alpha_fill(args.hDevice, &funcs) == 0);
    CHECK(funcs.pfnDestroyDevice(args.hDevice) == S_OK);
    CHECK(!unexpected_callback);
    CHECK(check_destroy_after_submission(&adapter_funcs, adapter.hAdapter, &args, &callbacks,
                                         &funcs) == 0);
#if OSVGPU_INTERNAL_D3D9_HAL
#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WIN8
    CHECK(check_flip_back_buffer(&adapter_funcs, adapter.hAdapter, &args, &callbacks,
                                 &funcs) == 0);
#endif
    CHECK(check_video_surface(&adapter_funcs, adapter.hAdapter, &args, &callbacks, &funcs) == 0);
    CHECK(check_hal_device(&adapter_funcs, adapter.hAdapter, &args, &callbacks, &funcs) == 0);
#ifdef OSVGPU_INDEX_PROBE
    CHECK(adapter_funcs.pfnCloseAdapter(adapter.hAdapter) == S_OK);
    CHECK(FreeLibrary(dll));
    return 0;
#endif
    CHECK(check_occlusion(&adapter_funcs, adapter.hAdapter, &args, &callbacks, &funcs) == 0);
    CHECK(check_level_views(open, &args, &callbacks, &funcs) == 0);
    CHECK(check_mip_filter(open, &args, &callbacks, &funcs) == 0);
    /* Every draw packet submitted through draw_render, counted or not. The
     * numbers are pinned: a check that stopped seeing some packets (the counted
     * ones, say) would still pass on the rest (card #346). A change that adds or
     * removes a draw in these tests changes them: update them here. */
    printf("D3D9 draw packets: the shared validator accepted all %u, %u of them textured, "
           "%u with a tiled backing\n", validated_draws, textured_validated, backed_draws);
    CHECK(!refused_draws && validated_draws == 12534 && textured_validated == 108 &&
          backed_draws == 9);
    CHECK(queue_creates && queue_destroys);
#endif
    CHECK(adapter_funcs.pfnCloseAdapter(adapter.hAdapter) == S_OK);
    CHECK(FreeLibrary(dll));
    puts("D3D9 exported device lifecycle, callback failures, CPU resource transfers, render-target lifetime, and clear submission passed"
         " (HAL switch " HAL_SWITCH ")");
    return 0;
}
