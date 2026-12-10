#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>
#include "osvgpu_umd_d3d9_context.h"
#include "osvgpu/umd_protocol.h"
#include "osvgpu_umd_d3d9_limits.h"
#include "osvgpu/wire.h"
#include <dxgiformat.h>
#include "osvgpu/compiler.h"
#include "osvgpu/draw.h"
#include "osvgpu/mip_layout.h"
#include "osvgpu/shader.h"
#include "osvgpu/spirv_graphics.h"
#include "osvgpu/texture.h"

#ifndef OSVGPU_INTERNAL_D3D9_HAL
#define OSVGPU_INTERNAL_D3D9_HAL 0
#endif
/* 8192 has fourteen levels. */
#define OSVGPU_D3D9_MAX_LEVELS 14u
/* Reporting a WDDM 2.0 interface makes residency the driver's job. */
#define OSVGPU_D3D9_RESIDENCY (OSVGPU_INTERNAL_D3D9_HAL && \
    D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM2_0)
/* D3DRS_POINTSIZE is a float in the state's bits. */
#define OSVGPU_D3D9_POINT_SIZE_ONE 0x3f800000u

#if OSVGPU_D3D9_RESIDENCY
/* A driver allocation with no runtime resource. */
typedef struct osvgpu_d3d9_internal {
    void *pages;
    D3DKMT_HANDLE allocation;
    BOOL submitted;
} osvgpu_d3d9_internal;
#endif

typedef struct osvgpu_d3d9_resource {
    struct osvgpu_d3d9_resource *next;
    BYTE *pixels;
    HANDLE runtime_resource;
    D3DKMT_HANDLE allocation;
    void *backing;
    UINT width, height, depth;
    UINT pitch, slice_pitch, bytes_per_element, volume_atlas_width;
    D3DDDIFORMAT format;
    UINT wddm_format; /* Of a render target's allocation. */
    BOOL buffer, volume, locked, cube, primary;
    BOOL video; /* A lockable video-memory surface: the CPU reaches it by LockCb. */
    BOOL submitted; /* A submission has named the allocation. */
#if OSVGPU_INTERNAL_D3D9_HAL
    /* A flip chain's shared back buffer (card #210): it has an allocation and no
     * pages of the driver's, as the miniport backs it with VidMm's. */
    BOOL section_backed;
    BOOL opened; /* The runtime's surface: only the destination of a present. */
    BOOL depth_surface; /* D24S8, for SetDepthStencil only. */
    BOOL dynamic; /* A lockable default-pool texture. */
    /* A lockable video texture of a widened or block-compressed format: the
     * application's own texels or blocks. A lock hands these out and a writing
     * unlock widens or unpacks the locked
     * area into video memory. Level 0 owns the memory of every level. */
    BYTE *shadow;
    UINT shadow_pitch;
    D3DDDIBOX shadow_area; /* Of the lock being held. */
    BOOL shadow_write;
#endif
#if OSVGPU_D3D9_RESIDENCY
    /* A block-linear copy: of a render target, which is drawn into beside a
     * depth buffer, or of a mip chain, which a mip-filtered draw samples. */
    osvgpu_d3d9_internal tiled;
    UINT tiled_pitch;
#endif
    /* A mip chain: this is level 0, and levels 1 and up are views in mips[].
     * A view shares the allocation, `offset` bytes in, and owns nothing. */
    struct osvgpu_d3d9_resource *mips, *cube_faces;
    UINT levels, offset;
} osvgpu_d3d9_resource;

#if OSVGPU_D3D9_RESIDENCY
typedef struct osvgpu_d3d9_program {
    osvgpu_d3d9_internal buffer;
    UINT code_bytes, gprs;
} osvgpu_d3d9_program;

#if OSVGPU_INTERNAL_D3D9_HAL
#include "osvgpu_d3d9_combiner.h"
/* The pixel shaders built for stage 0 combiners that are not a plain product.
 * When all are taken, the oldest makes room. */
#define OSVGPU_D3D9_COMBINER_PROGRAMS 32u
typedef struct osvgpu_d3d9_combiner_program {
    osvgpu_d3d9_combiner key;
    BYTE texture_alpha_one, alpha_test;
    osvgpu_d3d9_program ps;
} osvgpu_d3d9_combiner_program;
#endif
#endif

#if OSVGPU_INTERNAL_D3D9_HAL
typedef struct osvgpu_d3d9_query {
    struct osvgpu_d3d9_query *next;
    HANDLE completion; /* Signalled when the context reaches the last End. */
    D3DDDIQUERYTYPE type;
#if OSVGPU_D3D9_RESIDENCY
    osvgpu_d3d9_internal report; /* A timestamp query's, written by the GPU. */
    UINT marker; /* The last End's, which its report must carry. */
    /* An occlusion query's draws are the counted draws `first` to `end`; those
     * before `first` are already in `samples`. */
    UINT64 first, end, samples;
    BOOL counting; /* Between Begin and End. */
    BOOL lost; /* A report did not arrive. */
#endif
} osvgpu_d3d9_query;
#endif

typedef struct osvgpu_d3d9_shader {
    struct osvgpu_d3d9_shader *next;
    BOOL pixel;
    INT constant;
#if OSVGPU_D3D9_RESIDENCY
    BOOL translated, samples, cube;
    UINT cube_size, alpha_func, alpha_ref, input_slots;
    BOOL opaque;
    UINT words, targets, sample_mask, cube_mask, volume_mask;
    UINT64 generation;
    osvgpu_d3d9_program native;
    UINT code[];
#endif
} osvgpu_d3d9_shader;

typedef struct osvgpu_d3d9_stream {
    HANDLE buffer;
    const BYTE *user;
    UINT offset, stride;
} osvgpu_d3d9_stream;

typedef struct osvgpu_d3d9_device {
    HANDLE runtime_device;
    HANDLE context;
    void *command_buffer;
    UINT command_buffer_size;
    D3DDDI_ALLOCATIONLIST *allocation_list;
    UINT allocation_list_size;
    PFND3DDDI_RENDERCB render;
#if OSVGPU_INTERNAL_D3D9_HAL
    PFND3DDDI_SETDISPLAYMODECB set_mode;
    PFND3DDDI_PRESENTCB present;
    PFND3DDDI_SIGNALSYNCHRONIZATIONOBJECT2CB signal;
    osvgpu_d3d9_query *queries;
    BOOL timestamps; /* The miniport writes GPU times. */
    BOOL occlusion; /* The miniport takes counted draws. */
    BOOL level_views; /* A draw may name a smaller level of a chain. */
    BOOL mip_copies; /* The copies that fill a chain's block-linear copy. */
#endif
    PFND3DDDI_LOCKCB lock_allocation;
    PFND3DDDI_UNLOCKCB unlock_allocation;
    PFND3DDDI_ALLOCATECB allocate;
    PFND3DDDI_DEALLOCATECB deallocate;
#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM2_0
    PFND3DDDI_DEALLOCATE2CB deallocate2;
#endif
    PFND3DDDI_DESTROYCONTEXTCB destroy_context;
    osvgpu_d3d9_resource *resources;
    osvgpu_d3d9_resource *render_target;
#if OSVGPU_INTERNAL_D3D9_HAL
    struct osvgpu_d3d9_block *blocks;
    BOOL scissor_test;
    RECT scissor;
    osvgpu_d3d9_resource *depth_stencil;
    osvgpu_d3d9_resource *extra_targets[3];
    struct osvgpu_d3d9_decl *decls, *decl;
    DWORD states[256]; /* D3DDDIRENDERSTATETYPE */
    D3DDDIARG_VIEWPORTINFO viewport;
    HANDLE texture, extra_textures[15];
    DWORD extra_stage[15][D3DDDITSS_TEXTURECOLORKEYVAL + 1];
    DWORD stage[D3DDDITSS_TEXTURECOLORKEYVAL + 1]; /* stage 0's states */
    DWORD second_stage_operation; /* stage 1's colour operation */
    osvgpu_d3d9_resource *index_buffer;
    const BYTE *user_indices;
    UINT index_size;
    osvgpu_d3d9_shader *shaders, *vertex_shader, *pixel_shader;
    float vs_constants[256][4], ps_constants[224][4];
    INT int_constants[2][16][4];
    BOOL bool_constants[2][16];
    UINT64 shader_generation[2];
    D3DMATRIX world,view,projection;
    D3DDDIARG_SETMATERIAL material;
    struct { BOOL live,enabled; D3DDDI_LIGHT data; } lights[32];
    osvgpu_d3d9_shader *fixed_vs,*fixed_ps;
    BOOL fixed_color;
    D3DDDIARG_ZRANGE z_range;
    osvgpu_d3d9_stream extra_streams[7];
    UINT frequency[8];
    HANDLE stream;
    const BYTE *user_stream; /* or stream 0 in application memory */
    UINT stream_offset, stream_stride;
#endif
#if OSVGPU_D3D9_RESIDENCY
    D3DKMT_HANDLE paging_queue, paging_sync_object;
    PFND3DDDI_CREATEPAGINGQUEUECB create_paging_queue;
    PFND3DDDI_DESTROYPAGINGQUEUECB destroy_paging_queue;
    PFND3DDDI_MAKERESIDENTCB make_resident;
    PFND3DDDI_WAITFORSYNCHRONIZATIONOBJECTFROMCPUCB wait_cpu;
    osvgpu_compiler_compile_fn compile;
    osvgpu_compiler_free_fn free_program;
    osvgpu_d3d9_program vs, ps, textured_vs, textured_ps;
    osvgpu_d3d9_program alpha_ps, alpha_textured_vs, alpha_textured_ps;
#if OSVGPU_INTERNAL_D3D9_HAL
    osvgpu_d3d9_program pass_vs[12];
    osvgpu_d3d9_program combiner_vs[3]; /* passing 4, 5 and 6 attributes */
    osvgpu_d3d9_combiner_program combiners[OSVGPU_D3D9_COMBINER_PROGRAMS];
    UINT next_combiner;
#endif
    osvgpu_d3d9_internal vertices;
    /* While any occlusion query is counting, each draw writes the samples that
     * passed to the next report of this ring. Draws are numbered from zero; the
     * reports from `oldest_counted` up to `next_counted` are taken. */
    osvgpu_d3d9_internal sample_ring;
    UINT64 next_counted, oldest_counted;
    UINT counting_queries;
#endif
} osvgpu_d3d9_device;

#if OSVGPU_INTERNAL_D3D9_HAL
typedef struct osvgpu_d3d9_decl {
    struct osvgpu_d3d9_decl *next;
    UINT count;
    D3DDDIVERTEXELEMENT elements[];
} osvgpu_d3d9_decl;
#endif

#if OSVGPU_D3D9_RESIDENCY
#include "osvgpu_umd_d3d9_stateblock.inc"
#endif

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

/* The surface a runtime sub-resource index names. */
static osvgpu_d3d9_resource *level_of(osvgpu_d3d9_resource *resource, UINT index)
{
    if (resource && resource->cube)
        return index<6u*resource->levels ? &resource->cube_faces[index] : NULL;
    if (!resource || !index)
        return resource;
    return index < resource->levels ? &resource->mips[index - 1] : NULL;
}

static void free_resource(osvgpu_d3d9_resource *resource)
{
#if OSVGPU_INTERNAL_D3D9_HAL
    if (resource->shadow)
        HeapFree(GetProcessHeap(), 0, resource->shadow);
#endif
    if (resource->cube_faces) HeapFree(GetProcessHeap(),0,resource->cube_faces);
    if (resource->mips)
        HeapFree(GetProcessHeap(), 0, resource->mips);
    HeapFree(GetProcessHeap(), 0, resource);
}

/* The pages are the driver's memory, given to the kernel as pSystemMem.
 * DeallocateCb may return while DxgKrnl still holds the destruction back for
 * queued work that names the allocation (card #54). This device only submits
 * clears and fills and does not track their retirement, so it destroys an
 * allocation a submission has named synchronously: that call returns after the
 * work, and then the pages are free to go. Without that callback they are never
 * freed: a leak, not a use after free. On failure the pages are kept. */
static HRESULT release_backing(osvgpu_d3d9_device *device, osvgpu_d3d9_resource *resource)
{
    BOOL owned = resource->backing != NULL;
#if OSVGPU_INTERNAL_D3D9_HAL
    owned = owned || resource->section_backed;
#endif
    if (!owned)
        return S_OK;
    HRESULT status;
    BOOL finished = !resource->submitted;
#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM2_0
    if (resource->submitted && device->deallocate2) {
        D3DDDICB_DEALLOCATE2 synchronous = {.hResource = resource->runtime_resource};
        synchronous.Flags.SynchronousDestroy = 1;
        status = device->deallocate2(device->runtime_device, &synchronous);
        finished = TRUE;
    } else
#endif
    {
        const D3DDDICB_DEALLOCATE deallocate = {.hResource = resource->runtime_resource};
        status = device->deallocate(device->runtime_device, &deallocate);
    }
    if (SUCCEEDED(status)) {
        if (finished && resource->backing)
            VirtualFree(resource->backing, 0, MEM_RELEASE);
        resource->backing = NULL;
#if OSVGPU_INTERNAL_D3D9_HAL
        resource->section_backed = FALSE;
#endif
    }
    return status;
}

#if OSVGPU_D3D9_RESIDENCY
/* Resident until the allocation is destroyed. */
static HRESULT make_allocation_resident(osvgpu_d3d9_device *device, D3DKMT_HANDLE allocation)
{
    D3DDDI_MAKERESIDENT resident = {
        .hPagingQueue = device->paging_queue, .NumAllocations = 1,
        .AllocationList = &allocation,
    };
    HRESULT status = device->make_resident(device->runtime_device, &resident);
    if (FAILED(status) && status != E_PENDING)
        return status;
    if (resident.NumAllocations != 1)
        return E_OUTOFMEMORY;
    if (!resident.PagingFenceValue)
        return status == E_PENDING ? E_FAIL : S_OK;
    D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wait = {
        .ObjectCount = 1, .ObjectHandleArray = &device->paging_sync_object,
        .FenceValueArray = &resident.PagingFenceValue,
    };
    return device->wait_cpu(device->runtime_device, &wait);
}

static HRESULT create_paging_queue(osvgpu_d3d9_device *device,
                                   const D3DDDI_DEVICECALLBACKS *callbacks)
{
    device->create_paging_queue = callbacks->pfnCreatePagingQueueCb;
    device->destroy_paging_queue = callbacks->pfnDestroyPagingQueueCb;
    device->make_resident = callbacks->pfnMakeResidentCb;
    device->wait_cpu = callbacks->pfnWaitForSynchronizationObjectFromCpuCb;
    if (!device->create_paging_queue || !device->destroy_paging_queue ||
        !device->make_resident || !device->wait_cpu)
        return E_INVALIDARG;
    D3DDDICB_CREATEPAGINGQUEUE create = {.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL};
    HRESULT status = device->create_paging_queue(device->runtime_device, &create);
    if (FAILED(status))
        return status;
    if (!create.hPagingQueue || !create.hSyncObject)
        return E_FAIL;
    device->paging_queue = create.hPagingQueue;
    device->paging_sync_object = create.hSyncObject;
    return S_OK;
}
#endif

#if OSVGPU_D3D9_RESIDENCY
/* In osvgpu_umd_d3d9_draw.inc. */
static void release_pipeline(osvgpu_d3d9_device *device);
static void release_internal(osvgpu_d3d9_device *device, osvgpu_d3d9_internal *buffer);
#endif

static HRESULT APIENTRY destroy_resource(HANDLE handle, HANDLE resource_handle)
{
    osvgpu_d3d9_device *device = handle;
    osvgpu_d3d9_resource **slot = resource_slot(device, resource_handle);
    if (slot == NULL)
        return E_INVALIDARG;
    osvgpu_d3d9_resource *resource = *slot;
    HRESULT status = release_backing(device, resource);
    if (FAILED(status))
        return status;
#if OSVGPU_D3D9_RESIDENCY
    forget_block_binding(device, resource);
    release_internal(device, &resource->tiled);
#endif
#if OSVGPU_INTERNAL_D3D9_HAL
    if (device->stream == resource) device->stream=NULL;
    for (UINT i=0;i<ARRAYSIZE(device->extra_streams);++i)
        if (device->extra_streams[i].buffer==resource) device->extra_streams[i].buffer=NULL;
    if (device->index_buffer == resource)
        device->index_buffer = NULL;
    for (UINT i = 0; i < ARRAYSIZE(device->extra_targets); ++i)
        if (device->extra_targets[i] == resource) device->extra_targets[i] = NULL;
    if (device->depth_stencil == resource)
        device->depth_stencil = NULL;
#endif
    if (device->render_target == resource)
        device->render_target = NULL;
#if OSVGPU_INTERNAL_D3D9_HAL
    for (UINT i=0;i<ARRAYSIZE(device->extra_textures);++i)
        if (device->extra_textures[i]==resource) device->extra_textures[i]=NULL;
    if (device->texture == resource)
        device->texture = NULL;
#endif
    *slot = resource->next;
    free_resource(resource);
    return S_OK;
}

#if OSVGPU_INTERNAL_D3D9_HAL
#if OSVGPU_D3D9_RESIDENCY
/* osvgpu_umd_d3d9_draw.inc */
static HRESULT submit_timestamp(osvgpu_d3d9_device *device, osvgpu_d3d9_internal *report,
                                UINT marker);
static HRESULT prepare_sample_ring(osvgpu_d3d9_device *device);
static void collect_samples(const osvgpu_d3d9_device *device, osvgpu_d3d9_query *query,
                            UINT64 upto);
#endif

static void free_query(osvgpu_d3d9_device *device, osvgpu_d3d9_query *query)
{
#if OSVGPU_D3D9_RESIDENCY
    if (query->counting)
        --device->counting_queries;
    release_internal(device, &query->report);
#else
    (void)device;
#endif
    if (query->completion)
        CloseHandle(query->completion);
    HeapFree(GetProcessHeap(), 0, query);
}

static osvgpu_d3d9_query **query_slot(osvgpu_d3d9_device *device, HANDLE handle)
{
    if (!device || !handle)
        return NULL;
    for (osvgpu_d3d9_query **slot = &device->queries; *slot; slot = &(*slot)->next)
        if (*slot == handle)
            return slot;
    return NULL;
}

static HRESULT APIENTRY create_query(HANDLE handle, D3DDDIARG_CREATEQUERY *args)
{
    osvgpu_d3d9_device *device = handle;
    if (!device || !args)
        return E_INVALIDARG;
    const BOOL timing = args->QueryType == D3DDDIQUERYTYPE_TIMESTAMP ||
        args->QueryType == D3DDDIQUERYTYPE_TIMESTAMPDISJOINT ||
        args->QueryType == D3DDDIQUERYTYPE_TIMESTAMPFREQ;
    if ((args->QueryType != D3DDDIQUERYTYPE_EVENT && !(timing && device->timestamps) &&
         !(args->QueryType == D3DDDIQUERYTYPE_OCCLUSION && device->occlusion)) ||
        !device->signal)
        return D3DERR_NOTAVAILABLE;
    osvgpu_d3d9_query *query = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*query));
    if (!query)
        return E_OUTOFMEMORY;
    query->type = args->QueryType;
    query->next = device->queries;
    device->queries = query;
    args->hQuery = query;
    return S_OK;
}

static HRESULT APIENTRY destroy_query(HANDLE handle, HANDLE query)
{
    osvgpu_d3d9_query **slot = query_slot(handle, query);
    if (!slot)
        return E_INVALIDARG;
    osvgpu_d3d9_query *found = *slot;
    *slot = found->next;
    free_query(handle, found);
    return S_OK;
}

/* A new event that is set when the context reaches this point. Every command is
 * submitted as it is made, so that follows all of them. */
static HRESULT signal_context(osvgpu_d3d9_device *device, HANDLE *event)
{
    *event = NULL;
    HANDLE completion = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!completion)
        return E_OUTOFMEMORY;
    D3DDDICB_SIGNALSYNCHRONIZATIONOBJECT2 signal = {
        .hContext = device->context, .CpuEventHandle = completion,
    };
    signal.Flags.EnqueueCpuEvent = TRUE;
    const HRESULT status = device->signal(device->runtime_device, &signal);
    if (FAILED(status)) {
        CloseHandle(completion);
        return status;
    }
    *event = completion;
    return S_OK;
}

/* Each End gets a new event: an earlier signal cannot satisfy it. */
static HRESULT APIENTRY issue_query(HANDLE handle, const D3DDDIARG_ISSUEQUERY *args)
{
    osvgpu_d3d9_device *device = handle;
    osvgpu_d3d9_query **slot = args ? query_slot(device, args->hQuery) : NULL;
    if (!slot)
        return E_INVALIDARG;
    osvgpu_d3d9_query *query = *slot;
    /* A disjoint query's beginning needs nothing from the GPU. */
    if (query->type == D3DDDIQUERYTYPE_TIMESTAMPDISJOINT && args->Flags.Begin &&
        !args->Flags.End)
        return S_OK;
#if OSVGPU_D3D9_RESIDENCY
    /* A second Begin starts the count again. */
    if (query->type == D3DDDIQUERYTYPE_OCCLUSION && args->Flags.Begin && !args->Flags.End) {
        const HRESULT prepared = prepare_sample_ring(device);
        if (FAILED(prepared))
            return prepared;
        if (query->completion)
            CloseHandle(query->completion);
        query->completion = NULL;
        if (!query->counting)
            ++device->counting_queries;
        query->counting = TRUE;
        query->first = query->end = device->next_counted;
        query->samples = 0;
        query->lost = FALSE;
        return S_OK;
    }
#endif
    if (!args->Flags.End || args->Flags.Begin)
        return E_INVALIDARG;
    if (query->completion)
        CloseHandle(query->completion);
    query->completion = NULL;
#if OSVGPU_D3D9_RESIDENCY
    if (query->type == D3DDDIQUERYTYPE_OCCLUSION) {
        if (query->counting) {
            query->counting = FALSE;
            --device->counting_queries;
        } else { /* An End without a Begin counts nothing. */
            query->first = device->next_counted;
            query->samples = 0;
            query->lost = FALSE;
        }
        query->end = device->next_counted;
    }
    if (query->type == D3DDDIQUERYTYPE_TIMESTAMP) {
        query->marker = query->marker + 1u ? query->marker + 1u : 1u;
        const HRESULT submitted = submit_timestamp(device, &query->report, query->marker);
        if (FAILED(submitted))
            return submitted;
    }
#endif
    return signal_context(device, &query->completion);
}

static HRESULT APIENTRY get_query_data(HANDLE handle, const D3DDDIARG_GETQUERYDATA *args)
{
    osvgpu_d3d9_query **slot = args ? query_slot(handle, args->hQuery) : NULL;
    if (!slot)
        return E_INVALIDARG;
    /* Without a successful End there is nothing that could complete. */
    if (!(*slot)->completion)
        return E_FAIL;
    const DWORD wait = WaitForSingleObject((*slot)->completion, 0);
    if (wait == WAIT_TIMEOUT)
        return S_FALSE;
    if (wait != WAIT_OBJECT_0)
        return E_FAIL;
    osvgpu_d3d9_query *query = *slot;
    UINT64 time = 0;
#if OSVGPU_D3D9_RESIDENCY
    if (query->type == D3DDDIQUERYTYPE_OCCLUSION) {
        collect_samples(handle, query, query->end);
        if (query->lost)
            return E_FAIL;
    }
    if (query->type == D3DDDIQUERYTYPE_TIMESTAMP) {
        const volatile struct osvgpu_timestamp_report *report = query->report.pages;
        MemoryBarrier();
        if (!report || report->marker != query->marker)
            return E_FAIL; /* The context passed, the report did not arrive. */
        time = report->nanoseconds;
    }
#endif
    if (!args->pData)
        return S_OK;
    switch (query->type) {
    case D3DDDIQUERYTYPE_TIMESTAMP:
        memcpy(args->pData, &time, sizeof(time));
        break;
    case D3DDDIQUERYTYPE_TIMESTAMPFREQ:
        time = 1000000000u; /* The GPU's timer counts nanoseconds. */
        memcpy(args->pData, &time, sizeof(time));
        break;
    case D3DDDIQUERYTYPE_TIMESTAMPDISJOINT:
        *(BOOL *)args->pData = FALSE; /* No break in the timer is detected. */
        break;
#if OSVGPU_D3D9_RESIDENCY
    case D3DDDIQUERYTYPE_OCCLUSION: /* The result is a DWORD. */
        *(UINT *)args->pData = query->samples > UINT_MAX ? UINT_MAX : (UINT)query->samples;
        break;
#endif
    default:
        *(BOOL *)args->pData = TRUE;
        break;
    }
    return S_OK;
}
#endif

static HRESULT APIENTRY destroy_device(HANDLE handle)
{
    osvgpu_d3d9_device *device = handle;
    if (device == NULL)
        return E_INVALIDARG;

    HRESULT status = S_OK;
    while (device->resources) {
        osvgpu_d3d9_resource *resource = device->resources;
        HRESULT result = release_backing(device, resource);
        if (SUCCEEDED(status) && FAILED(result))
            status = result;
#if OSVGPU_D3D9_RESIDENCY
        release_internal(device, &resource->tiled);
#endif
        /* On terminal teardown, backing still owned by the kernel must stay pinned. */
        device->resources = resource->next;
        free_resource(resource);
    }

#if OSVGPU_INTERNAL_D3D9_HAL
    while (device->queries) {
        osvgpu_d3d9_query *query = device->queries;
        device->queries = query->next;
        free_query(device, query);
    }
#if OSVGPU_D3D9_RESIDENCY
    while (device->blocks) {
        osvgpu_d3d9_block *block=device->blocks;
        device->blocks=block->next;
        HeapFree(GetProcessHeap(),0,block);
    }
    release_internal(device, &device->sample_ring);
#endif
    while (device->shaders) {
        osvgpu_d3d9_shader *shader = device->shaders;
        device->shaders = shader->next;
#if OSVGPU_D3D9_RESIDENCY
        release_internal(device, &shader->native.buffer);
#endif
        HeapFree(GetProcessHeap(), 0, shader);
    }
    while (device->decls) {
        osvgpu_d3d9_decl *decl = device->decls;
        device->decls = decl->next;
        HeapFree(GetProcessHeap(), 0, decl);
    }
#endif
#if OSVGPU_D3D9_RESIDENCY
    release_pipeline(device);
    D3DDDI_DESTROYPAGINGQUEUE queue = {.hPagingQueue = device->paging_queue};
    HRESULT queue_status = device->destroy_paging_queue(device->runtime_device, &queue);
    if (SUCCEEDED(status) && FAILED(queue_status))
        status = queue_status;
#endif
    D3DDDICB_DESTROYCONTEXT destroy = {.hContext = device->context};
    HRESULT result = device->destroy_context(device->runtime_device, &destroy);
    HeapFree(GetProcessHeap(), 0, device);
    return FAILED(status) ? status : result;
}

#if OSVGPU_INTERNAL_D3D9_HAL
/* d3d9.dll asks for an offscreen plain surface with no flags, and for a
 * default-pool texture with Texture and NotLockable, or with Dynamic for one the
 * application locks. */
static BOOL plain_surface_flags(D3DDDI_RESOURCEFLAGS flags)
{
    if (flags.Texture) {
        flags.Texture = 0;
        flags.NotLockable = 0;
        flags.Dynamic = 0;
        flags.AutogenMipmap = 0;
    }
    return !flags.Value;
}
#endif

/* Texture formats narrower than 32 bits. System memory holds the application's
 * texels; a video texture holds each one widened to B8G8R8A8, which the
 * miniport already samples. Returns the application's texel size, or 0. */
static UINT widened_texel_bytes(D3DDDIFORMAT format)
{
#if OSVGPU_INTERNAL_D3D9_HAL
    switch (format) {
    case D3DDDIFMT_L8:
    case D3DDDIFMT_A8:
        return 1;
    case D3DDDIFMT_R5G6B5:
    case D3DDDIFMT_A1R5G5B5:
    case D3DDDIFMT_X1R5G5B5:
    case D3DDDIFMT_A4R4G4B4:
    case D3DDDIFMT_A8L8:
        return 2;
    default:
        return 0;
    }
#else
    (void)format;
    return 0;
#endif
}

/* One row. A missing colour channel of A8 reads as zero, a missing alpha as
 * one. A narrow channel is a fraction of its largest value, rounded to the
 * nearest fraction of 255. */
static void widen_row(D3DDDIFORMAT format, BYTE *to, const BYTE *from, UINT width)
{
    for (UINT i = 0; i < width; ++i) {
        UINT texel;
        if (format == D3DDDIFMT_L8) {
            texel = 0xff000000u | from[i] * 0x010101u;
        } else if (format == D3DDDIFMT_A8) {
            texel = (UINT)from[i] << 24;
        } else {
            WORD packed;
            memcpy(&packed, from + 2u * i, sizeof(packed));
            if (format == D3DDDIFMT_R5G6B5) {
                const UINT red = packed >> 11, green = (packed >> 5) & 63u,
                           blue = packed & 31u;
                texel = 0xff000000u | ((red * 255u + 15u) / 31u << 16) |
                    ((green * 255u + 31u) / 63u << 8) | (blue * 255u + 15u) / 31u;
            } else if (format == D3DDDIFMT_A4R4G4B4) {
                /* Fifteenths are exact: each nibble times 17. */
                texel = ((packed >> 12) * 17u << 24) | (((packed >> 8) & 15u) * 17u << 16) |
                    (((packed >> 4) & 15u) * 17u << 8) | (packed & 15u) * 17u;
            } else if (format == D3DDDIFMT_A8L8) {
                texel = (UINT)(packed >> 8) << 24 | (packed & 255u) * 0x010101u;
            } else {
                const UINT red = (packed >> 10) & 31u, green = (packed >> 5) & 31u,
                           blue = packed & 31u;
                texel = (format == D3DDDIFMT_X1R5G5B5 || packed >> 15 ? 0xff000000u : 0) |
                    ((red * 255u + 15u) / 31u << 16) | ((green * 255u + 15u) / 31u << 8) |
                    (blue * 255u + 15u) / 31u;
            }
        }
        memcpy(to + 4u * i, &texel, sizeof(texel));
    }
}

/* DXT1, DXT3 and DXT5 are textures in the same way: 4x4 blocks in system
 * memory, decoded to B8G8R8A8 by the copy into video memory. Returns the bytes
 * of one block, or 0. A system surface of these has bytes_per_element 0, as no
 * texel has an address of its own. */
static UINT block_bytes(D3DDDIFORMAT format)
{
#if OSVGPU_INTERNAL_D3D9_HAL
    switch (format) {
    case D3DDDIFMT_DXT1:
        return 8;
    case D3DDDIFMT_DXT3:
    case D3DDDIFMT_DXT5:
        return 16;
    default:
        return 0;
    }
#else
    (void)format;
    return 0;
#endif
}

/* The 16 texels of one block, row by row, as B8G8R8A8. */
static void decode_block(D3DDDIFORMAT format, const BYTE *block, UINT texels[16])
{
    const BYTE *colour = block + (format == D3DDDIFMT_DXT1 ? 0 : 8);
    const UINT first = colour[0] | (UINT)colour[1] << 8;
    const UINT second = colour[2] | (UINT)colour[3] << 8;
    UINT end[2][3], palette[4];
    for (UINT i = 0; i < 2; ++i) {
        const UINT packed = i ? second : first;
        end[i][0] = ((packed >> 11) * 255u + 15u) / 31u;
        end[i][1] = (((packed >> 5) & 63u) * 255u + 31u) / 63u;
        end[i][2] = ((packed & 31u) * 255u + 15u) / 31u;
    }
    /* Only DXT1 has the three-colour mode, whose fourth entry is transparent. */
    const BOOL three = format == D3DDDIFMT_DXT1 && first <= second;
    for (UINT entry = 0; entry < 4; ++entry) {
        UINT texel = 0xff000000u;
        for (UINT channel = 0; channel < 3; ++channel) {
            const UINT a = end[0][channel], b = end[1][channel];
            const UINT value = entry == 0 ? a : entry == 1 ? b :
                three ? (a + b) / 2u :
                entry == 2 ? (2u * a + b + 1u) / 3u : (a + 2u * b + 1u) / 3u;
            texel |= value << (16u - 8u * channel);
        }
        palette[entry] = three && entry == 3 ? 0 : texel;
    }
    const UINT indices = colour[4] | (UINT)colour[5] << 8 | (UINT)colour[6] << 16 |
        (UINT)colour[7] << 24;
    for (UINT i = 0; i < 16; ++i)
        texels[i] = palette[(indices >> (2u * i)) & 3u];

    if (format == D3DDDIFMT_DXT3) {
        /* Four bits of alpha for each texel. */
        for (UINT i = 0; i < 16; ++i)
            texels[i] = (texels[i] & 0x00ffffffu) |
                (UINT)((block[i / 2u] >> (4u * (i & 1u))) & 15u) * 17u << 24;
    } else if (format == D3DDDIFMT_DXT5) {
        const UINT a = block[0], b = block[1];
        UINT alpha[8] = {a, b};
        for (UINT entry = 2; entry < 8; ++entry)
            alpha[entry] = a > b ?
                ((8u - entry) * a + (entry - 1u) * b + 3u) / 7u :
                entry < 6 ? ((6u - entry) * a + (entry - 1u) * b + 2u) / 5u :
                entry == 6 ? 0u : 255u;
        UINT64 bits = 0;
        for (UINT i = 0; i < 6; ++i)
            bits |= (UINT64)block[2 + i] << (8u * i);
        for (UINT i = 0; i < 16; ++i)
            texels[i] = (texels[i] & 0x00ffffffu) | alpha[(bits >> (3u * i)) & 7u] << 24;
    }
}

/* Texels [left, left + width) of row y of a block-compressed system surface. */
static void decode_row(D3DDDIFORMAT format, BYTE *to, const BYTE *blocks, UINT pitch,
                       UINT left, UINT y, UINT width)
{
    UINT texels[16], decoded = UINT_MAX;
    for (UINT x = left; x < left + width; ++x) {
        if (x / 4u != decoded) {
            decoded = x / 4u;
            decode_block(format, blocks + (size_t)(y / 4u) * pitch +
                         (size_t)decoded * block_bytes(format), texels);
        }
        memcpy(to + 4u * (x - left), &texels[4u * (y & 3u) + (x & 3u)], sizeof(UINT));
    }
}

#if OSVGPU_INTERNAL_D3D9_HAL
/* A8R8G8B8 and X8R8G8B8 have the same memory layout; the X byte is ignored
 * for rendering but preserved by copies and stretches. */
static BOOL same_texel_layout(D3DDDIFORMAT a, D3DDDIFORMAT b)
{
    return a == b ||
        (a == D3DDDIFMT_A8R8G8B8 && b == D3DDDIFMT_X8R8G8B8) ||
        (a == D3DDDIFMT_X8R8G8B8 && b == D3DDDIFMT_A8R8G8B8);
}
#endif

static UINT mip_extent(UINT extent, UINT level)
{
    return extent >> level ? extent >> level : 1;
}

/* The bytes one row of a system surface needs: of texels, or of 4x4 blocks. */
static UINT64 row_bytes_of(UINT width, UINT element, UINT block)
{
    return block ? (UINT64)(width / 4u + !!(width % 4u)) * block : (UINT64)width * element;
}

static UINT row_pitch(UINT width)
{
    return (width * 4u + OSVGPU_UMD_ROW_ALIGNMENT - 1u) & ~(OSVGPU_UMD_ROW_ALIGNMENT - 1u);
}

/* One surface, or (as a HAL) the whole chain of a mipmapped 2D texture. */
static BOOL supported_surface_count(const D3DDDIARG_CREATERESOURCE *args)
{
    if (args->SurfCount == 1)
        return args->MipLevels <= 1 || (OSVGPU_D3D9_RESIDENCY && args->Flags.AutogenMipmap);
#if OSVGPU_INTERNAL_D3D9_HAL
    if (!args->SurfCount || args->MipLevels != args->SurfCount ||
        args->SurfCount > OSVGPU_D3D9_MAX_LEVELS || !args->Flags.Texture ||
        args->Flags.RenderTarget || args->Flags.Volume ||
        args->Flags.VertexBuffer || args->Flags.IndexBuffer)
        return FALSE;
    /* Each level halves the one above it, and nothing follows 1x1. */
    const D3DDDI_SURFACEINFO *top = args->pSurfList;
    for (UINT i = 1; i < args->SurfCount; ++i)
        if (args->pSurfList[i].Width != mip_extent(top->Width, i) ||
            args->pSurfList[i].Height != mip_extent(top->Height, i) ||
            (args->pSurfList[i - 1].Width == 1 && args->pSurfList[i - 1].Height == 1))
            return FALSE;
    return TRUE;
#else
    return FALSE;
#endif
}

#if OSVGPU_INTERNAL_D3D9_HAL
/* A depth surface nobody locks; the runtime may allow Present to discard it. */
static BOOL depth_surface_flags(D3DDDI_RESOURCEFLAGS flags)
{
    if (!flags.ZBuffer) return FALSE;
    flags.ZBuffer = 0;
    flags.NotLockable = 0;
    flags.DiscardRenderTarget = 0;
    return !flags.Value;
}
#endif

#if OSVGPU_INTERNAL_D3D9_HAL
/* A shadow row holds texels of the application's format, or a row of blocks. */
static UINT shadow_row_pitch(D3DDDIFORMAT format, UINT width)
{
    if (block_bytes(format))
        return (width + 3u) / 4u * block_bytes(format);
    return (width * widened_texel_bytes(format) + 3u) & ~3u;
}

static UINT shadow_rows(D3DDDIFORMAT format, UINT height)
{
    return block_bytes(format) ? (height + 3u) / 4u : height;
}

/* A rectangle of a block-compressed surface: it starts on a block and ends on
 * one or at the surface's edge. */
static BOOL block_aligned(const D3DDDIBOX *box, UINT width, UINT height)
{
    return !(box->Left & 3u) && !(box->Top & 3u) &&
        (!(box->Right & 3u) || box->Right == width) &&
        (!(box->Bottom & 3u) || box->Bottom == height);
}

/* A copy into a lockable block-compressed texture moves whole blocks, so that
 * its shadow and its video texels stay the same picture: the rectangle is
 * widened to block edges (UpdateTexture's lower levels cut through blocks).
 * Refused where source and destination lie differently within their blocks, or
 * where the copy would leave part of a block inside the destination. */
static BOOL whole_blocks(const osvgpu_d3d9_resource *dst, const osvgpu_d3d9_resource *src,
                         UINT *x, UINT *y, D3DDDIBOX *box)
{
    if ((*x & 3u) != (box->Left & 3u) || (*y & 3u) != (box->Top & 3u))
        return FALSE;
    *x -= box->Left & 3u;
    *y -= box->Top & 3u;
    box->Left &= ~3u;
    box->Top &= ~3u;
    box->Right = (box->Right + 3u) & ~3u;
    box->Bottom = (box->Bottom + 3u) & ~3u;
    if (box->Right > src->width)
        box->Right = src->width;
    if (box->Bottom > src->height)
        box->Bottom = src->height;
    if (box->Right - box->Left > dst->width - *x)
        box->Right = box->Left + (dst->width - *x);
    if (box->Bottom - box->Top > dst->height - *y)
        box->Bottom = box->Top + (dst->height - *y);
    const UINT width = box->Right - box->Left, height = box->Bottom - box->Top;
    return (!(width & 3u) || *x + width == dst->width) &&
        (!(height & 3u) || *y + height == dst->height);
}

/* Zeroed shadow texels for level 0 and for every level that can be locked. The
 * sizes are bounded by those of the widened video levels. */
static BOOL allocate_shadow(osvgpu_d3d9_resource *resource)
{
    const UINT levels = resource->levels ? resource->levels : 1;
    SIZE_T bytes = 0;
    for (UINT i = 0; i < levels; ++i) {
        const osvgpu_d3d9_resource *level = level_of(resource, i);
        if (level->video)
            bytes += (SIZE_T)shadow_row_pitch(level->format, level->width) *
                shadow_rows(level->format, level->height);
    }
    BYTE *next = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, bytes);
    if (!next)
        return FALSE;
    for (UINT i = 0; i < levels; ++i) {
        osvgpu_d3d9_resource *level = level_of(resource, i);
        if (!level->video)
            continue;
        level->shadow = next;
        level->shadow_pitch = shadow_row_pitch(level->format, level->width);
        next += (SIZE_T)level->shadow_pitch * shadow_rows(level->format, level->height);
    }
    return TRUE;
}
#endif

/* shared: the flip chain's back buffer, the one shared surface accepted. */
static HRESULT create_render_target(osvgpu_d3d9_device *device, D3DDDIARG_CREATERESOURCE *args,
                                    BOOL shared)
{
    const D3DDDI_RESOURCEFLAGS supported = {.RenderTarget = 1, .NotLockable = 1};
    const D3DDDI_SURFACEINFO *surface = args->pSurfList;
    D3DDDI_RESOURCEFLAGS flags = args->Flags;
    BOOL primary=FALSE;
    BOOL video_pool = args->Pool == D3DDDIPOOL_VIDEOMEMORY;
#if OSVGPU_INTERNAL_D3D9_HAL
    /* The runtime's swap chain asks for local video memory and a target whose
     * contents Present may discard, which keeping them satisfies. */
    video_pool = video_pool || args->Pool == D3DDDIPOOL_LOCALVIDMEM;
    primary=flags.Primary;
    if (primary) {
        if (args->VidPnSourceId || !flags.RenderTarget || args->SurfCount!=1) return D3DERR_NOTAVAILABLE;
        flags.Primary=0;
        flags.MatchGdiPrimary=0;
        flags.NotLockable=1;
    }
    flags.DiscardRenderTarget = 0;
    /* A render target that is also a texture (D3DUSAGE_RENDERTARGET): the same
     * linear allocation, which a draw can sample. Nobody locks it. */
    if (flags.RenderTarget && flags.Texture) {
        flags.Texture = 0;
        flags.NotLockable = 1;
    }
    if (shared)
        flags.SharedResource = 0;
#endif
    BOOL plain = FALSE, depth = FALSE;
#if OSVGPU_INTERNAL_D3D9_HAL
#if OSVGPU_D3D9_RESIDENCY
    depth = flags.ZBuffer;
#endif
    /* An offscreen plain surface or a one-level texture in the default pool:
     * the same linear allocation without the render-target use. */
    plain = !flags.RenderTarget && !depth;
#endif
    /* A widened or block-compressed format is only a texture. It may be locked,
     * through a copy of the application's texels or blocks. A compressed one
     * that is both dynamic and not lockable stays refused. */
    const BOOL widened =
        (widened_texel_bytes(args->Format) ||
         (block_bytes(args->Format) &&
          !(args->Flags.Dynamic && args->Flags.NotLockable))) &&
        args->Flags.Texture && !args->Flags.RenderTarget;
    if (!video_pool || (depth ? (args->Format != D3DDDIFMT_D24S8 && args->Format != D3DDDIFMT_D16) :
        args->Format != D3DDDIFMT_X8R8G8B8 && args->Format != D3DDDIFMT_A8R8G8B8 &&
        !widened) ||
#if OSVGPU_INTERNAL_D3D9_HAL
        (depth ? !depth_surface_flags(flags) :
         plain ? !plain_surface_flags(flags) : flags.Value != supported.Value) ||
#else
        flags.Value != supported.Value ||
#endif
        !device->allocate || !device->deallocate)
        return D3DERR_NOTAVAILABLE;
    if (surface->pSysMem || surface->Depth > 1 || !surface->Width || !surface->Height ||
        surface->Width > OSVGPU_UMD_MAX_TEXTURE_DIMENSION ||
        surface->Height > OSVGPU_UMD_MAX_TEXTURE_DIMENSION)
        return E_INVALIDARG;

    UINT pitch = row_pitch(surface->Width);
    UINT levels = args->SurfCount;
#if OSVGPU_D3D9_RESIDENCY
    if (args->Flags.AutogenMipmap) {
        if (!plain || !args->Flags.Texture || widened) return D3DERR_NOTAVAILABLE;
        levels = 1;
        for (UINT size = max(surface->Width, surface->Height); size > 1; size >>= 1) ++levels;
    }
#endif
    UINT64 used = (UINT64)pitch * surface->Height;
    for (UINT i = 1; i < levels; ++i)
        used += (UINT64)row_pitch(mip_extent(surface->Width, i)) *
            mip_extent(surface->Height, i);
#if OSVGPU_D3D9_RESIDENCY
    if (depth) {
        struct osvgpu_mip_level level;
        if (osvgpu_depth_layout_make(args->Format == D3DDDIFMT_D16 ? OSVGPU_DXGI_FORMAT_D16_UNORM : OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT,
                surface->Width, surface->Height, &level))
            return D3DERR_NOTAVAILABLE;
        pitch = level.row_bytes;
        used = level.bytes;
    }
#endif
    if (used > OSVGPU_RESOURCE_MAX_BYTES)
        return E_OUTOFMEMORY;
    const UINT bytes = ((UINT)used + OSVGPU_PAGE_BYTES - 1u) & ~(OSVGPU_PAGE_BYTES - 1u);

    osvgpu_d3d9_resource *resource = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*resource));
    if (!resource)
        return E_OUTOFMEMORY;
    /* A shared surface is opened by other processes, which cannot reach this
     * one's pages: no system memory and no address in the description, as the
     * D3D10/11 driver passes for its shared surfaces. */
    if (!shared && !primary) {
        resource->backing = VirtualAlloc(NULL, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!resource->backing) {
            HeapFree(GetProcessHeap(), 0, resource);
            return E_OUTOFMEMORY;
        }
    }
    if (levels > 1) {
        resource->mips = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                   (levels - 1) * sizeof(*resource));
        if (!resource->mips) {
            if (resource->backing)
                VirtualFree(resource->backing, 0, MEM_RELEASE);
            free_resource(resource);
            return E_OUTOFMEMORY;
        }
    }
    resource->runtime_resource = args->hResource;
    osvgpu_umd_resource_desc desc = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(desc), .width = surface->Width, .height = surface->Height,
        .pitch = pitch, .format = args->Format == D3DDDIFMT_A8R8G8B8 ?
            OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM : OSVGPU_DXGI_FORMAT_BGRX8_UNORM,
        .allocation_bytes = bytes,
        .user_address = (UINT64)(ULONG_PTR)resource->backing,
    };
#if OSVGPU_INTERNAL_D3D9_HAL
    /* The miniport draws to B8G8R8A8; the X byte of an X8 target is unused. */
    desc.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
#endif
#if OSVGPU_D3D9_RESIDENCY
    if (depth) {
        desc.format = args->Format == D3DDDIFMT_D16 ? OSVGPU_DXGI_FORMAT_D16_UNORM : OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT;
        desc.flags = OSVGPU_UMD_RESOURCE_DEPTH;
    }
#endif
#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WIN7
    D3DDDI_ALLOCATIONINFO2 info = {0};
    D3DDDICB_ALLOCATE allocate = {
        .hResource = resource->runtime_resource, .NumAllocations = 1, .pAllocationInfo2 = &info,
    };
#else
    D3DDDI_ALLOCATIONINFO info = {0};
    D3DDDICB_ALLOCATE allocate = {
        .hResource = resource->runtime_resource, .NumAllocations = 1, .pAllocationInfo = &info,
    };
#endif
    info.pSystemMem = resource->backing;
    info.pPrivateDriverData = &desc;
    info.PrivateDriverDataSize = sizeof(desc);
    osvgpu_umd_standard_desc scanout={0};
    if (primary) {
        scanout=(osvgpu_umd_standard_desc){.magic=OSVGPU_WDDM_PRIMARY_MAGIC,
            .version=OSVGPU_WDDM_PRIMARY_VERSION,.size=sizeof(scanout),.width=desc.width,
            .height=desc.height,.pitch=desc.pitch,.format=desc.format,.allocation_bytes=bytes};
        info.Flags.Primary=TRUE; info.VidPnSourceId=args->VidPnSourceId;
        info.pPrivateDriverData=&scanout; info.PrivateDriverDataSize=sizeof(scanout);
    }
    HRESULT status = device->allocate(device->runtime_device, &allocate);
    if (FAILED(status)) {
        if (resource->backing)
            VirtualFree(resource->backing, 0, MEM_RELEASE);
        free_resource(resource);
        return status;
    }
#if OSVGPU_INTERNAL_D3D9_HAL
    /* From here a rollback has an allocation to release, with or without pages. */
    resource->section_backed = shared || primary;
    resource->primary=primary;
#endif
    if (!info.hAllocation) {
        /*
         * Roll back while the runtime resource token is valid. If rollback
         * fails, keep the pages committed for the kernel's remaining access.
         */
        release_backing(device, resource);
        free_resource(resource);
        return E_FAIL;
    }

#if OSVGPU_D3D9_RESIDENCY
    status = make_allocation_resident(device, info.hAllocation);
    if (FAILED(status)) {
        release_backing(device, resource);
        free_resource(resource);
        return status;
    }
#endif
    resource->allocation = info.hAllocation;
    resource->width = desc.width;
    resource->height = desc.height;
    resource->depth = 1;
    resource->pitch = desc.pitch;
    resource->slice_pitch = pitch * surface->Height;
    resource->bytes_per_element = 4;
    resource->format = args->Format;
    resource->video = plain && !args->Flags.NotLockable;
#if OSVGPU_INTERNAL_D3D9_HAL
    resource->dynamic = resource->video && args->Flags.Dynamic;
#endif
    resource->wddm_format = desc.format;
    resource->levels = levels;
    for (UINT i = 1, offset = resource->slice_pitch; i < levels; ++i) {
        osvgpu_d3d9_resource *level = &resource->mips[i - 1];
        *level = (osvgpu_d3d9_resource){
            .allocation = resource->allocation, .offset = offset,
            .width = mip_extent(desc.width, i), .height = mip_extent(desc.height, i),
            .depth = 1, .bytes_per_element = 4, .format = args->Format,
            .wddm_format = desc.format,
        };
#if OSVGPU_INTERNAL_D3D9_HAL
        /* Every level of a dynamic texture can be locked. */
        level->video = level->dynamic = resource->dynamic;
#endif
        level->pitch = row_pitch(level->width);
        level->slice_pitch = level->pitch * level->height;
        offset += level->slice_pitch;
    }
#if OSVGPU_INTERNAL_D3D9_HAL
    resource->depth_surface = depth;
    if (resource->video &&
        (widened_texel_bytes(args->Format) || block_bytes(args->Format)) &&
        !allocate_shadow(resource)) {
        release_backing(device, resource);
        free_resource(resource);
        return E_OUTOFMEMORY;
    }
#endif
    resource->next = device->resources;
    device->resources = resource;
    args->hResource = resource;
#if OSVGPU_INTERNAL_D3D9_HAL
    /* The runtime creates the swap chain's back buffer first and clears it
     * without calling SetRenderTarget. */
    if (!plain && !depth && !device->render_target)
        device->render_target = resource;
#endif
    return S_OK;
}

#include "osvgpu_umd_d3d9_buffer.inc"

static HRESULT create_resource_as(HANDLE handle, D3DDDIARG_CREATERESOURCE *args, BOOL shared)
{
    osvgpu_d3d9_device *device = handle;
    const D3DDDI_RESOURCEFLAGS supported = {
        .Texture = 1, .Volume = 1, .VertexBuffer = 1, .IndexBuffer = 1,
        .CpuOptimized = 1, .HintStatic = 1,
    };
    if (device == NULL || args == NULL || args->hResource == NULL ||
        args->pSurfList == NULL || args->Flags.CaptureBuffer)
        return E_INVALIDARG;
#if OSVGPU_D3D9_RESIDENCY
    /* Four L8 voxels occupy one BGRA texel. The texture's CPU pitches describe
     * contiguous voxels; the generated shader addresses the same bytes via a 2D view. */
    if (args->Flags.Volume && args->Pool!=D3DDDIPOOL_SYSTEMMEM) {
        const D3DDDI_SURFACEINFO *top=args->pSurfList;
        UINT width,height;
        if (args->Format!=D3DDDIFMT_L8 || !args->Flags.Texture || args->SurfCount!=1 ||
            args->MipLevels>1 || shared || args->Flags.RenderTarget || args->Flags.CubeMap ||
            args->Flags.AutogenMipmap || top->pSysMem ||
            !d3d9_l8_volume_layout(top->Width,top->Height,top->Depth,&width,&height)) return D3DERR_NOTAVAILABLE;
        D3DDDI_SURFACEINFO atlas={.Width=width,.Height=height,.Depth=1};
        D3DDDIARG_CREATERESOURCE flat=*args;
        flat.pSurfList=&atlas; flat.Flags.Volume=0; flat.Format=D3DDDIFMT_A8R8G8B8;
        HRESULT hr=create_resource_as(device,&flat,FALSE);
        if (FAILED(hr)) return hr;
        osvgpu_d3d9_resource *vol=flat.hResource;
        vol->volume=TRUE; vol->volume_atlas_width=width;
        vol->width=vol->pitch=top->Width; vol->height=top->Height; vol->depth=top->Depth;
        vol->slice_pitch=vol->width*vol->height; vol->bytes_per_element=1; vol->format=args->Format;
        args->hResource=vol;
        return S_OK;
    }
    if (args->Flags.CubeMap) {
        const D3DDDI_SURFACEINFO *faces=args->pSurfList;
        if (!faces || !args->SurfCount || args->SurfCount%6) return E_INVALIDARG;
        UINT levels=args->SurfCount/6, edge=faces[0].Width;
        BOOL system=args->Pool==D3DDDIPOOL_SYSTEMMEM;
        if (!edge || edge>OSVGPU_UMD_MAX_TEXTURE_DIMENSION/6 ||
            levels>OSVGPU_D3D9_MAX_LEVELS || (levels>1 && (edge&(edge-1))) ||
            (levels>1u && (!(edge>>(levels-1)) || args->MipLevels!=levels)) ||
            args->Flags.RenderTarget || args->Flags.Volume || args->Flags.AutogenMipmap ||
            args->Flags.ZBuffer || shared || (args->Format!=D3DDDIFMT_A8R8G8B8 &&
            args->Format!=D3DDDIFMT_X8R8G8B8)) return D3DERR_NOTAVAILABLE;
        D3DDDI_SURFACEINFO flat[OSVGPU_D3D9_MAX_LEVELS];
        for (UINT i=0;i<args->SurfCount;++i) {
            UINT level=i%levels, size=mip_extent(edge,level);
            if (faces[i].Width!=size || faces[i].Height!=size || faces[i].Depth>1 ||
                (!!faces[i].pSysMem!=system) || (system && (faces[i].SysMemPitch<size*4 ||
                faces[i].SysMemPitch>UINT_MAX/size || (UINT_PTR)faces[i].pSysMem>
                UINTPTR_MAX-(SIZE_T)faces[i].SysMemPitch*size))) return E_INVALIDARG;
            if (i<levels) {
                flat[i]=faces[i];
                if (!system) flat[i].Height*=6;
            }
        }
        osvgpu_d3d9_resource *views=HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,
                                              args->SurfCount*sizeof(*views));
        if (!views) return E_OUTOFMEMORY;
        D3DDDIARG_CREATERESOURCE single=*args;
        single.Flags.CubeMap=0;
        single.Flags.Texture=1;
        single.MipLevels=single.SurfCount=levels;
        single.pSurfList=flat;
        HRESULT hr=create_resource_as(device,&single,FALSE);
        if (FAILED(hr)) { HeapFree(GetProcessHeap(),0,views); return hr; }
        osvgpu_d3d9_resource *cube=single.hResource;
        for (UINT i=0;i<args->SurfCount;++i) {
            const osvgpu_d3d9_resource *atlas=level_of(cube,i%levels);
            UINT size=faces[i].Width, pitch=system?faces[i].SysMemPitch:atlas->pitch;
            views[i]=(osvgpu_d3d9_resource){
                .width=size,.height=size,.depth=1,.format=cube->format,.wddm_format=cube->wddm_format,
                .pitch=pitch,.slice_pitch=pitch*size,.bytes_per_element=4,
                .pixels=(BYTE *)faces[i].pSysMem,.allocation=cube->allocation,
                .offset=system?0:atlas->offset+(i/levels)*pitch*size,
                .dynamic=cube->dynamic,.video=cube->video,
            };
        }
        cube->cube=TRUE;
        cube->levels=levels;
        cube->cube_faces=views;
        args->hResource=cube;
        return S_OK;
    }
#endif
    if (!supported_surface_count(args) ||
        args->MultisampleType != D3DDDIMULTISAMPLE_NONE ||
        args->MultisampleQuality ||
        (args->Rotation && args->Rotation != D3DDDI_ROTATION_IDENTITY))
        return D3DERR_NOTAVAILABLE;

    if (args->Flags.RenderTarget)
        return create_render_target(device, args, shared);
#if OSVGPU_D3D9_RESIDENCY
    if (args->Flags.ZBuffer)
        return create_render_target(device, args, FALSE);
#endif
#if OSVGPU_INTERNAL_D3D9_HAL
    if (plain_surface_flags(args->Flags) && (args->Pool == D3DDDIPOOL_VIDEOMEMORY ||
                                             args->Pool == D3DDDIPOOL_LOCALVIDMEM))
        return create_render_target(device, args, FALSE);
#endif
    D3DDDI_RESOURCEFLAGS requested = args->Flags;
#if OSVGPU_INTERNAL_D3D9_HAL
    /* The runtime's own buffers for software vertex processing. Hints about
     * how the application writes and the runtime reads system memory. */
    if (requested.VertexBuffer || requested.IndexBuffer) {
        requested.Dynamic = 0;
        requested.WriteOnly = 0;
        requested.MightDrawFromLocked = 0;
    }
#endif
    BOOL local_buffer = FALSE;
#if OSVGPU_INTERNAL_D3D9_HAL
    local_buffer = (requested.VertexBuffer || requested.IndexBuffer) && args->Flags.Dynamic &&
        (args->Pool == D3DDDIPOOL_VIDEOMEMORY || args->Pool == D3DDDIPOOL_LOCALVIDMEM ||
         args->Pool == D3DDDIPOOL_NONLOCALVIDMEM);
#endif
    if ((!local_buffer && args->Pool != D3DDDIPOOL_SYSTEMMEM) || (requested.Value & ~supported.Value))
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
               args->Format != D3DDDIFMT_X8R8G8B8 &&
               ((!widened_texel_bytes(args->Format) && !block_bytes(args->Format)) || (volume && args->Format!=D3DDDIFMT_L8))) {
        return D3DERR_NOTAVAILABLE;
    }

    /* The draw path expands indexed vertices into its own GPU allocation before
     * returning. Dynamic application buffers can therefore live in CPU memory. */
    if (local_buffer) {
        if (shared || args->SurfCount!=1 || surface->pSysMem || !surface->Width ||
            surface->Height>1 || surface->Depth>1 || surface->Width>OSVGPU_RESOURCE_MAX_BYTES)
            return E_INVALIDARG;
        return create_dynamic_buffer(device,args,surface->Width);
    }
    const UINT narrow = widened_texel_bytes(args->Format);
    const UINT block = buffer ? 0 : block_bytes(args->Format);
    const UINT element = buffer ? 1 : block ? 0 : narrow ? narrow : 4;
    const UINT height = buffer ? 1 : surface->Height;
    const UINT depth = volume ? surface->Depth : 1;
    const UINT pitch = buffer ? surface->Width : surface->SysMemPitch;
    const UINT rows = block ? height / 4u + !!(height % 4u) : height;
    if (!surface->pSysMem || !surface->Width || !height || !depth ||
        row_bytes_of(surface->Width, element, block) > pitch || rows > UINT_MAX / pitch)
        return E_INVALIDARG;
    const UINT slice = volume ? surface->SysMemSlicePitch : rows * pitch;
    if (slice < rows * pitch || depth > UINT_MAX / slice ||
        (UINT_PTR)surface->pSysMem > UINTPTR_MAX - (UINT64)slice * depth)
        return E_INVALIDARG;

    for (UINT i = 1; i < args->SurfCount; ++i) {
        const D3DDDI_SURFACEINFO *level = &surface[i];
        if (!level->pSysMem ||
            row_bytes_of(level->Width, element, block) > level->SysMemPitch ||
            level->Height > UINT_MAX / level->SysMemPitch ||
            (UINT_PTR)level->pSysMem >
                UINTPTR_MAX - (UINT64)level->SysMemPitch * level->Height)
            return E_INVALIDARG;
    }

    osvgpu_d3d9_resource *resource = HeapAlloc(GetProcessHeap(), 0, sizeof(*resource));
    if (resource == NULL)
        return E_OUTOFMEMORY;
    *resource = (osvgpu_d3d9_resource){
        .next = device->resources, .pixels = (BYTE *)surface->pSysMem,
        .width = surface->Width, .height = height, .depth = depth,
        .pitch = pitch, .slice_pitch = slice, .bytes_per_element = element,
        .format = args->Format, .buffer = buffer, .volume = volume,
        .levels = args->SurfCount,
    };
    if (args->SurfCount > 1) {
        resource->mips = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                   (args->SurfCount - 1) * sizeof(*resource));
        if (!resource->mips) {
            free_resource(resource);
            return E_OUTOFMEMORY;
        }
        for (UINT i = 1; i < args->SurfCount; ++i)
            resource->mips[i - 1] = (osvgpu_d3d9_resource){
                .pixels = (BYTE *)surface[i].pSysMem,
                .width = surface[i].Width, .height = surface[i].Height, .depth = 1,
                .pitch = surface[i].SysMemPitch,
                .slice_pitch = surface[i].SysMemPitch *
                    (block ? (surface[i].Height + 3u) / 4u : surface[i].Height),
                .bytes_per_element = element, .format = args->Format,
            };
    }
    device->resources = resource;
    args->hResource = resource;
    return S_OK;
}

#if !OSVGPU_INTERNAL_D3D9_HAL
static HRESULT APIENTRY create_resource(HANDLE handle, D3DDDIARG_CREATERESOURCE *args)
{
    return create_resource_as(handle, args, FALSE);
}
#endif

#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WIN8
#if OSVGPU_INTERNAL_D3D9_HAL
/* D3DDDI_RESOURCEFLAGS2.IsDisplayable, by value: the headers name the bit only
 * from the WDDM 2.0 interface on. */
#define OSVGPU_D3D9_FLAGS2_DISPLAYABLE 0x8u

/* The flip-model back buffer as d3d9.dll was seen to ask for it (card #169): a
 * displayable, shared render target that is also a texture, one surface. Any
 * other request with a second flag word stays refused. */
static BOOL flip_buffer_request(const D3DDDIARG_CREATERESOURCE2 *args)
{
    const D3DDDI_RESOURCEFLAGS seen = {
        .RenderTarget = 1, .NotLockable = 1, .SharedResource = 1, .Texture = 1};
    return args->Flags2.Value == OSVGPU_D3D9_FLAGS2_DISPLAYABLE &&
        args->Flags.Value == seen.Value && args->SurfCount == 1;
}
#endif

static HRESULT APIENTRY create_resource2(HANDLE device, D3DDDIARG_CREATERESOURCE2 *args)
{
    if (args == NULL)
        return E_INVALIDARG;
    /* Before the refusals, so that a trace shows every call. */
    OSVGPU_D3D9_TRACE("D3D9CreateResource2 entry format flags flags2 surfaces",
        args->Format, args->Flags.Value, args->Flags2.Value, args->SurfCount);
    /* Labels are cut at 32 characters. */
    OSVGPU_D3D9_TRACE("D3D9CR2 w h pool ms rotation",
        args->pSurfList && args->SurfCount ? args->pSurfList->Width : 0,
        args->pSurfList && args->SurfCount ? args->pSurfList->Height : 0,
        args->Pool, args->MultisampleType, args->Rotation);
    if (args->Flags.CaptureBuffer)
        return E_INVALIDARG;
    BOOL shared = FALSE;
#if OSVGPU_INTERNAL_D3D9_HAL
    shared = flip_buffer_request(args);
#endif
    if (args->Flags2.Value && !shared && !(args->Flags.Primary && args->Flags2.Value==0x8u))
        return D3DERR_NOTAVAILABLE;
    D3DDDIARG_CREATERESOURCE legacy = {
        .Format = args->Format, .Pool = args->Pool,
        .MultisampleType = args->MultisampleType, .MultisampleQuality = args->MultisampleQuality,
        .pSurfList = args->pSurfList, .SurfCount = args->SurfCount,
        .MipLevels = args->MipLevels, .Fvf = args->Fvf, .VidPnSourceId = args->VidPnSourceId,
        .RefreshRate = args->RefreshRate, .hResource = args->hResource,
        .Flags = args->Flags, .Rotation = args->Rotation,
    };
    HRESULT status = create_resource_as(device, &legacy, shared);
    OSVGPU_D3D9_TRACE("D3D9CreateResource2 format pool flags surfaces",
        args->Format, args->Pool, args->Flags.Value, args->SurfCount);
    if (args->pSurfList && args->SurfCount)
        OSVGPU_D3D9_TRACE("D3D9CreateResource2 width height mips ms status",
            args->pSurfList->Width, args->pSurfList->Height, args->MipLevels,
            args->MultisampleType, (UINT)status);
    if (SUCCEEDED(status))
        args->hResource = legacy.hResource;
    return status;
}
#endif

static BOOL region_fits(UINT start, UINT extent, UINT limit)
{
    return extent && start <= limit && extent <= limit - start;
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

/* The CPU address of a surface: the application's own memory, or the video
 * allocation locked through the runtime. The lock waits for submitted work,
 * unless no_wait is set: then, with the work still running, pfnLockCb fails with
 * D3DERR_WASSTILLDRAWING (card #332). That is the number pfnLock returns as
 * D3DDDIERR_WASSTILLDRAWING, so the result is passed on as it is. */
static HRESULT map_surface(osvgpu_d3d9_device *device, const osvgpu_d3d9_resource *resource,
                           BOOL write, BOOL no_wait, BYTE **base)
{
    if (resource->pixels) {
        *base = resource->pixels;
        return S_OK;
    }
    if (!device->lock_allocation || !device->unlock_allocation)
        return D3DERR_NOTAVAILABLE;
    D3DDDICB_LOCK lock = {0};
    lock.hAllocation = resource->allocation;
    lock.Flags.LockEntire = TRUE;
    lock.Flags.ReadOnly = !write;
    lock.Flags.DonotWait = !!no_wait;
    HRESULT status = device->lock_allocation(device->runtime_device, &lock);
    if (FAILED(status))
        return status;
    if (!lock.pData) {
        const D3DDDICB_UNLOCK unlock = {1, &lock.hAllocation};
        status = device->unlock_allocation(device->runtime_device, &unlock);
        return FAILED(status) ? status : E_FAIL;
    }
    *base = (BYTE *)lock.pData + resource->offset;
    return S_OK;
}

static HRESULT unmap_surface(osvgpu_d3d9_device *device, const osvgpu_d3d9_resource *resource)
{
    if (resource->pixels)
        return S_OK;
    D3DKMT_HANDLE allocation = resource->allocation;
    const D3DDDICB_UNLOCK unlock = {1, &allocation};
    return device->unlock_allocation(device->runtime_device, &unlock);
}

static BYTE *byte_at(BYTE *base, const osvgpu_d3d9_resource *resource, UINT x, UINT y, UINT z)
{
    return base + z * resource->slice_pitch + y * resource->pitch +
        x * resource->bytes_per_element;
}

static HRESULT APIENTRY lock_resource(HANDLE device, D3DDDIARG_LOCK *args)
{
    if (args == NULL)
        return E_INVALIDARG;
    osvgpu_d3d9_resource *resource = level_of(find_resource(device, args->hResource),
                                              args->SubResourceIndex);
    const D3DDDI_LOCKFLAGS supported = {
        .ReadOnly = 1, .WriteOnly = 1, .RangeValid = 1, .AreaValid = 1,
        .BoxValid = 1, .NotifyOnly = 1, .DoNotWait = 1,
    };
    D3DDDI_LOCKFLAGS requested = args->Flags;
#if OSVGPU_INTERNAL_D3D9_HAL
    /* Hints for a buffer in system memory: a draw reads it during the call, so
     * handing out the same memory satisfies them. */
    if (resource && resource->buffer && !resource->allocation) {
        requested.Discard = 0;
        requested.NoOverwrite = 0;
        requested.MightDrawFromLocked = 0;
    }
    /* Discard lets the driver give up the old contents. Keeping them, and
     * waiting in the lock for the work that reads them, is allowed too. */
    if (resource && resource->dynamic)
        requested.Discard = 0;
#endif
    if (resource == NULL || resource->locked || (requested.Value & ~supported.Value) ||
        (args->Flags.ReadOnly && args->Flags.WriteOnly) ||
        args->Flags.RangeValid + args->Flags.AreaValid + args->Flags.BoxValid > 1)
        return E_INVALIDARG;

    if (!resource->pixels && !resource->video)
        return D3DERR_NOTAVAILABLE;
    if (resource->pixels && block_bytes(resource->format) && args->Flags.AreaValid)
        return D3DERR_NOTAVAILABLE;
    UINT offset_x = 0, offset_y = 0, offset_z = 0;
    if (args->Flags.RangeValid) {
        if (!resource->buffer || !region_fits(args->Range.Offset, args->Range.Size, resource->width))
            return E_INVALIDARG;
        offset_x = args->Range.Offset;
    } else if (args->Flags.AreaValid || args->Flags.BoxValid) {
        const D3DDDIBOX box = args->Flags.AreaValid ? rect_box(&args->Area) : args->Box;
        if (resource->buffer || !!args->Flags.BoxValid != resource->volume ||
            !box_fits(resource, &box))
            return E_INVALIDARG;
        offset_x = box.Left;
        offset_y = box.Top;
        offset_z = box.Front;
    }
#if OSVGPU_INTERNAL_D3D9_HAL
    if (resource->shadow) {
        /* Nothing to wait for until the unlock writes video memory. */
        const D3DDDIBOX area = args->Flags.AreaValid ? rect_box(&args->Area) :
            (D3DDDIBOX){.Right = resource->width, .Bottom = resource->height, .Back = 1};
        const UINT block = block_bytes(resource->format);
        if (block && !block_aligned(&area, resource->width, resource->height))
            return E_INVALIDARG;
        resource->shadow_area = area;
        resource->shadow_write = !args->Flags.ReadOnly;
        resource->locked = TRUE;
        args->pSurfData = resource->shadow +
            (SIZE_T)(block ? offset_y / 4u : offset_y) * resource->shadow_pitch +
            (block ? (SIZE_T)(offset_x / 4u) * block :
             (SIZE_T)offset_x * widened_texel_bytes(resource->format));
        args->Pitch = resource->shadow_pitch;
        args->SlicePitch = resource->shadow_pitch *
            shadow_rows(resource->format, resource->height);
        return S_OK;
    }
#endif
    BYTE *base;
    /* The driver keeps the contents, so it never passes Discard to the
     * runtime, and it also leaves DonotWait clear when the application's
     * lock says Discard: such a lock waits by the driver's choice (pfnLockCb's
     * DonotWait-beside-Discard rule is about the runtime call's Discard). */
    HRESULT status = map_surface(device, resource, !args->Flags.ReadOnly,
                                 args->Flags.DoNotWait && !args->Flags.Discard, &base);
    if (FAILED(status))
        return status;
    resource->locked = TRUE;
    args->pSurfData = byte_at(base, resource, offset_x, offset_y, offset_z);
    args->Pitch = resource->pitch;
    args->SlicePitch = resource->slice_pitch;
    return S_OK;
}

#if OSVGPU_INTERNAL_D3D9_HAL
/* The locked area of the shadow, widened or unpacked into video memory. The
 * runtime's lock waits for submitted work that samples the old texels. */
static HRESULT widen_shadow(osvgpu_d3d9_device *device, const osvgpu_d3d9_resource *resource)
{
    BYTE *base;
    const HRESULT status = map_surface(device, resource, TRUE, FALSE, &base);
    if (FAILED(status))
        return status;
    const D3DDDIBOX *area = &resource->shadow_area;
    const UINT narrow = widened_texel_bytes(resource->format);
    for (UINT y = area->Top; y < area->Bottom; ++y)
        if (block_bytes(resource->format))
            decode_row(resource->format, byte_at(base, resource, area->Left, y, 0),
                       resource->shadow, resource->shadow_pitch, area->Left, y,
                       area->Right - area->Left);
        else
            widen_row(resource->format, byte_at(base, resource, area->Left, y, 0),
                      resource->shadow + (SIZE_T)y * resource->shadow_pitch +
                          (SIZE_T)area->Left * narrow,
                      area->Right - area->Left);
    return unmap_surface(device, resource);
}
#endif

static HRESULT APIENTRY unlock_resource(HANDLE device, const D3DDDIARG_UNLOCK *args)
{
    if (args == NULL || args->Flags.Reserved)
        return E_INVALIDARG;
    osvgpu_d3d9_resource *resource = level_of(find_resource(device, args->hResource),
                                              args->SubResourceIndex);
    if (resource == NULL || !resource->locked)
        return E_INVALIDARG;
    resource->locked = FALSE;
#if OSVGPU_INTERNAL_D3D9_HAL
    if (resource->shadow)
        return resource->shadow_write ? widen_shadow(device, resource) : S_OK;
#endif
    return unmap_surface(device, resource);
}

/* Whether the CPU may copy into this destination. Without the HAL switch only
 * system-memory surfaces are written, and only video targets are read back. */
static BOOL copy_destination(const osvgpu_d3d9_resource *resource)
{
#if OSVGPU_INTERNAL_D3D9_HAL
    return !resource->opened && (resource->pixels || resource->allocation);
#else
    return resource->pixels && !resource->allocation;
#endif
}

static BOOL copy_source(const osvgpu_d3d9_resource *src, const osvgpu_d3d9_resource *dst)
{
    if (src->pixels)
        return TRUE;
#if OSVGPU_INTERNAL_D3D9_HAL
    if (src->opened)
        return FALSE;
#endif
    if (!src->allocation || src->volume || (src->format != D3DDDIFMT_X8R8G8B8 &&
                                            src->format != D3DDDIFMT_A8R8G8B8))
        return FALSE;
#if OSVGPU_INTERNAL_D3D9_HAL
    (void)dst;
    return TRUE;
#else
    return !dst->allocation;
#endif
}

/* One surface, or two levels of one video allocation. */
static BOOL same_mapping(const osvgpu_d3d9_resource *src, const osvgpu_d3d9_resource *dst)
{
    return src == dst || (src->allocation && src->allocation == dst->allocation);
}

/* Maps both surfaces of a copy; one allocation is locked once. */
static HRESULT map_pair(osvgpu_d3d9_device *device, const osvgpu_d3d9_resource *src,
                        const osvgpu_d3d9_resource *dst, BYTE **src_base, BYTE **dst_base)
{
    HRESULT status = map_surface(device, src, same_mapping(src, dst), FALSE, src_base);
    if (FAILED(status))
        return status;
    if (same_mapping(src, dst)) {
        *dst_base = *src_base - src->offset + dst->offset;
        return S_OK;
    }
    status = map_surface(device, dst, TRUE, FALSE, dst_base);
    if (FAILED(status))
        (void)!unmap_surface(device, src); /* The mapping failure is the result. */
    return status;
}

static HRESULT unmap_pair(osvgpu_d3d9_device *device, const osvgpu_d3d9_resource *src,
                          const osvgpu_d3d9_resource *dst)
{
    HRESULT status = unmap_surface(device, src);
    if (!same_mapping(src, dst)) {
        const HRESULT other = unmap_surface(device, dst);
        if (SUCCEEDED(status))
            status = other;
    }
    return status;
}

static HRESULT copy_box(osvgpu_d3d9_device *device, const osvgpu_d3d9_resource *dst,
                        const osvgpu_d3d9_resource *src,
                        UINT x, UINT y, UINT z, const D3DDDIBOX *box, BOOL volume)
{
    UINT width = box->Right - box->Left;
    UINT height = box->Bottom - box->Top;
    const UINT depth = box->Back - box->Front;
    if (!dst || !src || dst->locked || src->locked || dst->buffer || src->buffer ||
        dst->volume != volume || src->volume != volume || dst->format != src->format ||
        !box_fits(src, box) || !region_fits(x, width, dst->width) ||
        !region_fits(y, height, dst->height) || !region_fits(z, depth, dst->depth))
        return E_INVALIDARG;
#if OSVGPU_INTERNAL_D3D9_HAL
    D3DDDIBOX grown = *box;
    if (dst->shadow && block_bytes(dst->format)) {
        if (!whole_blocks(dst, src, &x, &y, &grown))
            return E_INVALIDARG;
        box = &grown;
        width = box->Right - box->Left;
        height = box->Bottom - box->Top;
    }
#endif
    /* Texel sizes differ only between an application's narrow texels and their
     * widened video copy, and only that direction is made. */
    const BOOL widen = src->bytes_per_element != dst->bytes_per_element;
    const BOOL blocks = !!block_bytes(src->format) && widen;
    if (!copy_destination(dst) || !copy_source(src, dst) ||
        (widen && (!src->pixels || !dst->allocation)) ||
        (!widen && !src->bytes_per_element))
        return D3DERR_NOTAVAILABLE;

    BYTE *src_base, *dst_base;
    HRESULT status = map_pair(device, src, dst, &src_base, &dst_base);
    if (FAILED(status))
        return status;
    const BYTE *first_src = byte_at(src_base, src, box->Left, box->Top, box->Front);
    BYTE *first_dst = byte_at(dst_base, dst, x, y, z);
    const UINT row_bytes = width * src->bytes_per_element;
    const BYTE *end_src = byte_at(src_base, src, box->Left, box->Bottom - 1, box->Back - 1) +
        row_bytes;
    BYTE *end_dst = byte_at(dst_base, dst, x, y + height - 1, z + depth - 1) + row_bytes;
    /* Aliased pitches can differ. Snapshot the source before any destination write. */
    BYTE *snapshot = NULL;
    const SIZE_T slice_bytes = (SIZE_T)row_bytes * height;
    if (!blocks &&
        (UINT_PTR)first_src < (UINT_PTR)end_dst && (UINT_PTR)first_dst < (UINT_PTR)end_src) {
        if (slice_bytes <= (SIZE_T)-1 / depth)
            snapshot = HeapAlloc(GetProcessHeap(), 0, slice_bytes * depth);
        if (!snapshot) {
            status = unmap_pair(device, src, dst);
            return FAILED(status) ? status : E_OUTOFMEMORY;
        }
        for (UINT slice = 0; slice < depth; ++slice)
            for (UINT row = 0; row < height; ++row)
                memcpy(snapshot + slice * slice_bytes + (SIZE_T)row * row_bytes,
                       byte_at(src_base, src, box->Left, box->Top + row, box->Front + slice),
                       row_bytes);
    }

    for (UINT slice = 0; slice < depth; ++slice) {
        for (UINT row = 0; row < height; ++row) {
            const BYTE *input = snapshot ? snapshot + slice * slice_bytes + (SIZE_T)row * row_bytes
                : byte_at(src_base, src, box->Left, box->Top + row, box->Front + slice);
            if (blocks)
                decode_row(src->format, byte_at(dst_base, dst, x, y + row, z + slice),
                           src_base, src->pitch, box->Left, box->Top + row, width);
            else if (widen) {
                widen_row(src->format, byte_at(dst_base, dst, x, y + row, z + slice), input,
                          width);
#if OSVGPU_INTERNAL_D3D9_HAL
                /* A later lock reads what was copied in. */
                if (dst->shadow)
                    memcpy(dst->shadow + (SIZE_T)(y + row) * dst->shadow_pitch +
                               (SIZE_T)x * src->bytes_per_element, input, row_bytes);
#endif
            }
            else
                memcpy(byte_at(dst_base, dst, x, y + row, z + slice), input, row_bytes);
        }
    }
    if (snapshot)
        HeapFree(GetProcessHeap(), 0, snapshot);
#if OSVGPU_INTERNAL_D3D9_HAL
    /* The blocks themselves, for a later lock. */
    if (blocks && dst->shadow)
        for (UINT row = 0; row < (height + 3u) / 4u; ++row)
            memcpy(dst->shadow + (SIZE_T)(y / 4u + row) * dst->shadow_pitch +
                       (SIZE_T)(x / 4u) * block_bytes(src->format),
                   src_base + (SIZE_T)(box->Top / 4u + row) * src->pitch +
                       (SIZE_T)(box->Left / 4u) * block_bytes(src->format),
                   (SIZE_T)((width + 3u) / 4u) * block_bytes(src->format));
#endif
    return unmap_pair(device, src, dst);
}

/* Where destination pixel i of `to` samples, on a source axis of `limit` texels,
 * a span of `from` texels starting at `origin`, with its centre mapped between
 * the two: texel *first, and *weight 256ths of the way to texel *second. As
 * Windows does, this blends with texels just outside the span, and takes the
 * edge texel only beyond the surface's outermost texel centres. */
static void linear_axis(UINT i, UINT origin, UINT from, UINT to, UINT limit,
                        UINT *first, UINT *second, UINT *weight)
{
    INT64 at = (INT64)(((2 * (UINT64)i + 1) * from << 15) / to) - 32768 +
        ((INT64)origin << 16);
    const INT64 last = (INT64)(limit - 1) << 16;
    at = at < 0 ? 0 : at > last ? last : at;
    *first = (UINT)(at >> 16);
    *second = *first + 1 < limit ? *first + 1 : *first;
    *weight = (UINT)(at >> 8) & 255u;
}

/* Four 8-bit channels of four texels, blended. */
static UINT blend_texels(const UINT texel[4], UINT across, UINT down)
{
    UINT out = 0;
    for (UINT shift = 0; shift < 32; shift += 8) {
        const UINT top = ((texel[0] >> shift) & 255u) * (256u - across) +
            ((texel[1] >> shift) & 255u) * across;
        const UINT bottom = ((texel[2] >> shift) & 255u) * (256u - across) +
            ((texel[3] >> shift) & 255u) * across;
        out |= (top * (256u - down) + bottom * down + 32768u) >> 16 << shift;
    }
    return out;
}

static HRESULT APIENTRY blt(HANDLE device, const D3DDDIARG_BLT *args)
{
    if (!args)
        return E_INVALIDARG;
    const D3DDDIBOX box = rect_box(&args->SrcRect);
    const D3DDDIBOX dst = rect_box(&args->DstRect);
    D3DDDI_BLTFLAGS flags = args->Flags;
    BOOL linear = FALSE;
#if OSVGPU_INTERNAL_D3D9_HAL
    /* StretchRect names its filter. A copy of equal sizes reads whole texels,
     * so either filter gives the source's own values. A stretch samples the
     * nearest texel or, with the linear filter, blends the four around. */
    if (args->SrcRect.right - args->SrcRect.left != args->DstRect.right - args->DstRect.left ||
        args->SrcRect.bottom - args->SrcRect.top != args->DstRect.bottom - args->DstRect.top)
        linear = flags.Linear;
    flags.Linear = 0;
    flags.Point = 0;
#endif
    OSVGPU_D3D9_TRACE("D3D9Blt flags srcw dstw dsth", args->Flags.Value,
        (UINT)(args->SrcRect.right - args->SrcRect.left),
        (UINT)(args->DstRect.right - args->DstRect.left),
        (UINT)(args->DstRect.bottom - args->DstRect.top));
    if (flags.Value)
        return D3DERR_NOTAVAILABLE;
    if (args->SrcRect.left < 0 || args->SrcRect.top < 0 ||
        args->DstRect.left < 0 || args->DstRect.top < 0 ||
        args->SrcRect.right <= args->SrcRect.left ||
        args->SrcRect.bottom <= args->SrcRect.top ||
        args->DstRect.right <= args->DstRect.left ||
        args->DstRect.bottom <= args->DstRect.top)
        return E_INVALIDARG;
    const UINT src_width = box.Right - box.Left, src_height = box.Bottom - box.Top;
    const UINT dst_width = dst.Right - dst.Left, dst_height = dst.Bottom - dst.Top;
    const osvgpu_d3d9_resource *src = level_of(find_resource(device, args->hSrcResource),
                                               args->SrcSubResourceIndex);
    osvgpu_d3d9_resource *target = level_of(find_resource(device, args->hDstResource),
                                            args->DstSubResourceIndex);
    /* A copy moves texels as they are. Between A8R8G8B8 and X8R8G8B8 an equal
     * size goes through the loops below like a stretch, which maps each pixel to
     * its own texel and gives an A8R8G8B8 destination its alpha. */
    BOOL converting = FALSE;
#if OSVGPU_INTERNAL_D3D9_HAL
    converting = src && target && src->format != target->format &&
        same_texel_layout(src->format, target->format);
#endif
    if (src_width == dst_width && src_height == dst_height && !converting)
        return copy_box(device, target, src, dst.Left, dst.Top, 0, &box, FALSE);

    if (!src || !target || src->locked || target->locked ||
        src->buffer || target->buffer || src->volume || target->volume ||
#if OSVGPU_INTERNAL_D3D9_HAL
        !same_texel_layout(src->format, target->format) ||
#else
        src->format != target->format ||
#endif
        !box_fits(src, &box) || !box_fits(target, &dst))
        return E_INVALIDARG;
    const BOOL video = !src->pixels || !target->pixels;
    /* The linear filter blends 8-bit channels, and only StretchRect asks it of
     * video surfaces. */
    if (linear && (!video || src->bytes_per_element != 4 || target->bytes_per_element != 4 ||
                   (src->format != D3DDDIFMT_A8R8G8B8 && src->format != D3DDDIFMT_X8R8G8B8)))
        return D3DERR_NOTAVAILABLE;
#if OSVGPU_INTERNAL_D3D9_HAL
    if ((video && (!copy_destination(target) || !copy_source(src, target))) ||
        src->bytes_per_element != target->bytes_per_element || !src->bytes_per_element)
        return D3DERR_NOTAVAILABLE;
#else
    if (video)
        return D3DERR_NOTAVAILABLE;
#endif

    /* A snapshot also handles an overlapping blit within one surface. The linear
     * filter reads one texel around the source rectangle, where there is one. */
    D3DDDIBOX read = box;
    if (linear) {
        read.Left -= box.Left ? 1 : 0;
        read.Top -= box.Top ? 1 : 0;
        read.Right += box.Right < src->width ? 1 : 0;
        read.Bottom += box.Bottom < src->height ? 1 : 0;
    }
    const UINT read_height = read.Bottom - read.Top;
    const SIZE_T row_bytes = (SIZE_T)(read.Right - read.Left) * src->bytes_per_element;
    if (row_bytes > (SIZE_T)-1 / read_height)
        return E_OUTOFMEMORY;
    BYTE *snapshot = HeapAlloc(GetProcessHeap(), 0, row_bytes * read_height);
    if (!snapshot)
        return E_OUTOFMEMORY;
    BYTE *src_base, *dst_base;
    HRESULT status = map_pair(device, src, target, &src_base, &dst_base);
    if (FAILED(status)) {
        HeapFree(GetProcessHeap(), 0, snapshot);
        return status;
    }
    for (UINT y = 0; y < read_height; ++y)
        memcpy(snapshot + y * row_bytes, byte_at(src_base, src, read.Left, read.Top + y, 0),
               row_bytes);
    /* StretchRect on video surfaces takes the texel under each destination
     * pixel's centre. A stretch between system surfaces keeps its rule, the
     * texel under the pixel's top-left corner. */
    const UINT centre = video ? 1 : 0;
    /* An X8R8G8B8 texel has no alpha: in an A8R8G8B8 destination it is one. */
    const BOOL opaque = src->format == D3DDDIFMT_X8R8G8B8 &&
        target->format == D3DDDIFMT_A8R8G8B8;
    for (UINT y = 0; linear && y < dst_height; ++y) {
        UINT upper, lower, down;
        linear_axis(y, box.Top, src_height, dst_height, src->height, &upper, &lower, &down);
        for (UINT x = 0; x < dst_width; ++x) {
            UINT left, right, across, texel[4];
            linear_axis(x, box.Left, src_width, dst_width, src->width, &left, &right, &across);
            const UINT at[4][2] = {{left, upper}, {right, upper}, {left, lower}, {right, lower}};
            for (UINT i = 0; i < 4; ++i)
                memcpy(&texel[i], snapshot + (size_t)(at[i][1] - read.Top) * row_bytes +
                       (size_t)(at[i][0] - read.Left) * 4, 4);
            UINT blended = blend_texels(texel, across, down);
            if (opaque)
                blended |= 0xFF000000u;
            memcpy(byte_at(dst_base, target, dst.Left + x, dst.Top + y, 0), &blended, 4);
        }
    }
    for (UINT y = 0; !linear && y < dst_height; ++y) {
        const UINT sy = (UINT)((2 * (UINT64)y + centre) * src_height / (2 * (UINT64)dst_height));
        for (UINT x = 0; x < dst_width; ++x) {
            const UINT sx = (UINT)((2 * (UINT64)x + centre) * src_width /
                                   (2 * (UINT64)dst_width));
            const BYTE *from = snapshot + sy * row_bytes +
                sx * src->bytes_per_element;
            BYTE *to = byte_at(dst_base, target, dst.Left + x, dst.Top + y, 0);
            if (opaque) { /* four bytes a texel */
                UINT texel;
                memcpy(&texel, from, sizeof(texel));
                texel |= 0xFF000000u;
                memcpy(to, &texel, sizeof(texel));
            } else {
                memcpy(to, from, src->bytes_per_element);
            }
        }
    }
    HeapFree(GetProcessHeap(), 0, snapshot);
    return unmap_pair(device, src, target);
}

#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WIN8
/* These system-memory copies finish synchronously. There is no outstanding GPU
 * reader to wait on for NO_OVERWRITE or backing to rename for DISCARD. */
static BOOL supported_copy_flags(UINT flags)
{
    return flags == 0 || flags == D3DDDI_COPY_NO_OVERWRITE || flags == D3DDDI_COPY_DISCARD;
}

#if OSVGPU_INTERNAL_D3D9_HAL
/* UpdateTexture from a chain that starts larger than the destination: the
 * destination takes the source level of its own size and those below it (card
 * #204). Only the whole source is handled, as d3d9.dll was seen to pass it (card
 * #213): level 0's whole rectangle and the origin. How it would pass a part is
 * not known, so a part stays refused. */
static HRESULT copy_larger_chain(osvgpu_d3d9_device *device, osvgpu_d3d9_resource *dst,
                                 osvgpu_d3d9_resource *src, const D3DDDIARG_TEXBLT1 *args)
{
    const UINT count = dst->levels ? dst->levels : 1;
    UINT skip = 1;
    while (skip < src->levels && (mip_extent(src->width, skip) != dst->width ||
                                  mip_extent(src->height, skip) != dst->height))
        ++skip;
    if (skip >= src->levels || count > src->levels - skip ||
        args->DstPoint.x || args->DstPoint.y ||
        args->SrcRect.left || args->SrcRect.top ||
        args->SrcRect.right != (LONG)src->width || args->SrcRect.bottom != (LONG)src->height)
        return D3DERR_NOTAVAILABLE;
    HRESULT status = S_OK;
    for (UINT i = 0; i < count && SUCCEEDED(status); ++i) {
        const osvgpu_d3d9_resource *from = level_of(src, skip + i);
        const D3DDDIBOX whole = {.Right = from->width, .Bottom = from->height, .Back = 1};
        status = copy_box(device, level_of(dst, i), from, 0, 0, 0, &whole, FALSE);
    }
    return status;
}
#endif

static HRESULT APIENTRY tex_blt1(HANDLE device, const D3DDDIARG_TEXBLT1 *args)
{
    if (!args || (UINT)args->CubeMapFace >= 6) return E_INVALIDARG;
    if (!supported_copy_flags(args->CopyFlags))
        return D3DERR_NOTAVAILABLE;
    osvgpu_d3d9_resource *dst = find_resource(device, args->hDstResource);
    osvgpu_d3d9_resource *src = find_resource(device, args->hSrcResource);
    UINT face_start_src=0, face_start_dst=0;
    if ((src && src->cube) || (dst && dst->cube) || args->CubeMapFace) {
        if (!src || !dst || !src->cube || !dst->cube) return E_INVALIDARG;
        if (src->width!=dst->width || src->levels<dst->levels) return D3DERR_NOTAVAILABLE;
        face_start_dst=args->CubeMapFace*dst->levels;
        face_start_src=args->CubeMapFace*src->levels;
    }
    const D3DDDIBOX box = rect_box(&args->SrcRect);
    if (!dst || !src || (!dst->cube && dst->levels <= 1 && src->levels <= 1))
        return copy_box(device, dst, src, args->DstPoint.x, args->DstPoint.y, 0, &box, FALSE);
    /* The rectangle is level 0's; each lower level covers the same area at half
     * the size, rounded outwards. Chains that start at different sizes are
     * handled only as copy_larger_chain does, and a destination with more levels
     * than the source not at all. */
#if OSVGPU_INTERNAL_D3D9_HAL
    if (!dst->cube && (dst->width != src->width || dst->height != src->height))
        return copy_larger_chain(device, dst, src, args);
#endif
    if (dst->width != src->width || (!dst->cube && dst->height != src->height) || dst->levels > src->levels)
        return D3DERR_NOTAVAILABLE;
    if (!box_fits(level_of(src,face_start_src), &box) || args->DstPoint.x < 0 || args->DstPoint.y < 0)
        return E_INVALIDARG;
    HRESULT status = S_OK;
    for (UINT i = 0; i < (dst->levels ? dst->levels : 1) && SUCCEEDED(status); ++i) {
        osvgpu_d3d9_resource *to = level_of(dst, face_start_dst+i);
        const osvgpu_d3d9_resource *from = level_of(src, face_start_src+i);
        const UINT x = (UINT)args->DstPoint.x >> i, y = (UINT)args->DstPoint.y >> i;
        D3DDDIBOX part = {
            .Left = box.Left >> i, .Top = box.Top >> i,
            .Right = (box.Right + (1u << i) - 1u) >> i,
            .Bottom = (box.Bottom + (1u << i) - 1u) >> i,
            .Front = 0, .Back = 1,
        };
        if (x < to->width && part.Right - part.Left > to->width - x)
            part.Right = part.Left + (to->width - x);
        if (y < to->height && part.Bottom - part.Top > to->height - y)
            part.Bottom = part.Top + (to->height - y);
        status = copy_box(device, to, from, x, y, 0, &part, FALSE);
    }
    return status;
}

static HRESULT APIENTRY vol_blt1(HANDLE device, const D3DDDIARG_VOLUMEBLT1 *args)
{
    if (!args)
        return E_INVALIDARG;
    if (!supported_copy_flags(args->CopyFlags))
        return D3DERR_NOTAVAILABLE;
    return copy_box(device, find_resource(device, args->hDstResource),
                    find_resource(device, args->hSrcResource),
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

static HRESULT APIENTRY set_render_target(HANDLE handle, const D3DDDIARG_SETRENDERTARGET *args)
{
    osvgpu_d3d9_device *device = handle;
    if (!device || !args || args->SubResourceIndex ||
        args->RenderTargetIndex >= (OSVGPU_D3D9_RESIDENCY ? 4u : 1u))
        return E_INVALIDARG;

    osvgpu_d3d9_resource *target = find_resource(device, args->hRenderTarget);
    if (args->hRenderTarget && (!target || !target->allocation))
        return E_INVALIDARG;
#if OSVGPU_INTERNAL_D3D9_HAL
    if (target && (target->depth_surface || target->volume))
        return E_INVALIDARG;
#endif
#if OSVGPU_INTERNAL_D3D9_HAL
    if (target && target->opened)
        return D3DERR_NOTAVAILABLE;
#endif
#if OSVGPU_D3D9_RESIDENCY
    if (target) {
        if (target->cube || (args->RenderTargetIndex && target == device->render_target))
            return E_INVALIDARG;
        for (UINT i=0; i<ARRAYSIZE(device->extra_targets); ++i)
            if (args->RenderTargetIndex != i+1 && device->extra_targets[i] == target)
                return E_INVALIDARG;
    }
    if (args->RenderTargetIndex)
        device->extra_targets[args->RenderTargetIndex-1] = target;
    else
#endif
        device->render_target = target;
    return S_OK;
}

static HRESULT submit_clear(osvgpu_d3d9_device *device,
                            osvgpu_d3d9_resource *target, UINT operation,
                            const FLOAT value[4])
{
    osvgpu_wddm_command command = {
        .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = sizeof(command), .operation = operation,
        .width = target->width, .height = target->height, .pitch = target->pitch,
        .format = target->wddm_format,
    };
    if (!device->render || !device->command_buffer ||
        device->command_buffer_size < sizeof(command) ||
        !device->allocation_list || !device->allocation_list_size)
        return D3DERR_NOTAVAILABLE;
    memcpy(command.rgba, value, sizeof(command.rgba));
    const D3DDDI_ALLOCATIONLIST allocation = {
        .hAllocation = target->allocation, .WriteOperation = TRUE,
    };
    memcpy(device->command_buffer, &command, sizeof(command));
    device->allocation_list[0] = allocation;

    D3DDDICB_RENDER render = {
        .CommandLength = sizeof(command), .NumAllocations = 1, .hContext = device->context,
    };
    target->submitted = TRUE; /* Even if the call fails. */
    HRESULT status = device->render(device->runtime_device, &render);
    if (FAILED(status))
        return status;

    device->command_buffer = render.pNewCommandBuffer;
    device->command_buffer_size = render.NewCommandBufferSize;
    device->allocation_list = render.pNewAllocationList;
    device->allocation_list_size = render.NewAllocationListSize;
    return status;
}

static HRESULT submit_color_clear(osvgpu_d3d9_device *device,
                                  osvgpu_d3d9_resource *target, D3DCOLOR color)
{
    const FLOAT rgba[4] = {
        ((color >> 16) & 0xffu) / 255.0f,
        ((color >> 8) & 0xffu) / 255.0f,
        (color & 0xffu) / 255.0f,
        target->format == D3DDDIFMT_A8R8G8B8 ? ((color >> 24) & 0xffu) / 255.0f : 1.0f,
    };
    return submit_clear(device, target, OSVGPU_WDDM_COMMAND_CLEAR_TARGET, rgba);
}

#if OSVGPU_D3D9_RESIDENCY
static HRESULT APIENTRY depth_fill(HANDLE handle, const D3DDDIARG_DEPTHFILL *args)
{
    if (!handle || !args || args->SubResourceIndex) return E_INVALIDARG;
    osvgpu_d3d9_resource *dst = find_resource(handle, args->hResource);
    if (!dst || !dst->depth_surface || dst->format != D3DDDIFMT_D24S8) return E_INVALIDARG;
    const RECT *r = &args->DstRect;
    if (r->left || r->top || r->right != (LONG)dst->width || r->bottom != (LONG)dst->height)
        return D3DERR_NOTAVAILABLE;
    const FLOAT depth[4] = {(float)(args->Depth >> 8) / 16777215.f};
    return submit_clear(handle, dst, OSVGPU_WDDM_COMMAND_CLEAR_DEPTH, depth);
}

static HRESULT APIENTRY generate_mips(HANDLE handle, const D3DDDIARG_GENERATEMIPSUBLEVELS *args)
{
    if (!handle || !args) return E_INVALIDARG;
    osvgpu_d3d9_resource *tex = find_resource(handle, args->hResource);
    if (!tex || tex->buffer || tex->volume || tex->depth_surface || tex->opened) return E_INVALIDARG;
    if (tex->cube) return D3DERR_NOTAVAILABLE;
    if ((tex->format != D3DDDIFMT_A8R8G8B8 && tex->format != D3DDDIFMT_X8R8G8B8) ||
        (args->Filter != D3DDDITEXF_POINT && args->Filter != D3DDDITEXF_LINEAR))
        return D3DERR_NOTAVAILABLE;
    for (UINT i = 1; i < tex->levels; ++i) {
        osvgpu_d3d9_resource *src = level_of(tex,i-1), *dst = level_of(tex,i);
        const D3DDDIARG_BLT copy = {
            .hSrcResource=tex, .hDstResource=tex, .SrcSubResourceIndex=i-1, .DstSubResourceIndex=i,
            .SrcRect={0,0,(LONG)src->width,(LONG)src->height},
            .DstRect={0,0,(LONG)dst->width,(LONG)dst->height},
            .Flags = {.Linear = args->Filter == D3DDDITEXF_LINEAR},
        };
        HRESULT hr = blt(handle,&copy);
        if (FAILED(hr)) return hr;
    }
    return S_OK;
}
#endif

static HRESULT APIENTRY clear_target(HANDLE handle, const D3DDDIARG_CLEAR *args,
                                     UINT rect_count, const RECT *rects)
{
    osvgpu_d3d9_device *device = handle;
    if (!device || !args || (rect_count && !rects)) return E_INVALIDARG;
    osvgpu_d3d9_resource *target = device->render_target;
    if (!target) return E_INVALIDARG;
    UINT clearable = D3DCLEAR_TARGET;
    osvgpu_d3d9_resource *depth = NULL;
#if OSVGPU_INTERNAL_D3D9_HAL
    depth = device->depth_stencil;
    if (depth) clearable |= D3DCLEAR_ZBUFFER;
    if (depth && depth->format == D3DDDIFMT_D24S8) clearable |= D3DCLEAR_STENCIL;
#endif
    const BOOL clear_depth = (args->Flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL)) != 0;
    if (!args->Flags || (args->Flags & ~clearable) || rect_count > 1 ||
        (rect_count && (rects[0].left || rects[0].top ||
                        rects[0].right != (LONG)target->width ||
                        rects[0].bottom != (LONG)target->height)) ||
        /* A rectangle as large as the target does not cover a larger depth buffer. */
        (clear_depth && rect_count &&
         (depth->width != target->width || depth->height != target->height)))
        return D3DERR_NOTAVAILABLE;
    if ((args->Flags & D3DCLEAR_ZBUFFER) &&
        !(args->FillDepth >= 0.0f && args->FillDepth <= 1.0f))
        return E_INVALIDARG;
#if OSVGPU_INTERNAL_D3D9_HAL
    /* The scissor test also limits Clear; only whole-target clears exist. */
    if (device->scissor_test &&
        (device->scissor.left > 0 || device->scissor.top > 0 ||
         device->scissor.right < (LONG)target->width ||
         device->scissor.bottom < (LONG)target->height))
        return D3DERR_NOTAVAILABLE;
#endif
    HRESULT status = S_OK;
    if (args->Flags & D3DCLEAR_TARGET)
        status = submit_color_clear(device, target, args->FillColor);
#if OSVGPU_D3D9_RESIDENCY
    for (UINT i=0; SUCCEEDED(status) && (args->Flags & D3DCLEAR_TARGET) &&
            i<ARRAYSIZE(device->extra_targets); ++i) {
        if (device->extra_targets[i]) status = submit_color_clear(device, device->extra_targets[i], args->FillColor);
    }
#endif
    if (SUCCEEDED(status) && clear_depth) {
        FLOAT value[4] = {0};
        if (args->Flags & D3DCLEAR_ZBUFFER)
            value[0] = args->FillDepth;
        if (args->Flags & D3DCLEAR_STENCIL) {
            const UINT stencil = args->FillStencil & 0xffu;
            const UINT aspects = OSVGPU_CLEAR_STENCIL_ASPECT |
                ((args->Flags & D3DCLEAR_ZBUFFER) ? OSVGPU_CLEAR_DEPTH_ASPECT : 0);
            memcpy(&value[1], &stencil, sizeof(stencil));
            memcpy(&value[2], &aspects, sizeof(aspects));
        }
        status = submit_clear(device, depth, OSVGPU_WDDM_COMMAND_CLEAR_DEPTH, value);
    }
    return status;
}

static HRESULT APIENTRY color_fill(HANDLE handle, const D3DDDIARG_COLORFILL *args)
{
    osvgpu_d3d9_device *device = handle;
    if (!device || !args || !args->hResource) return E_INVALIDARG;
    osvgpu_d3d9_resource *target = find_resource(device, args->hResource);
    if (!target || !target->allocation) return E_INVALIDARG;
#if OSVGPU_INTERNAL_D3D9_HAL
    if (target->opened) return D3DERR_NOTAVAILABLE;
#endif
    if (args->SubResourceIndex || args->Flags.Value ||
        (target->format != D3DDDIFMT_X8R8G8B8 &&
         target->format != D3DDDIFMT_A8R8G8B8)) return D3DERR_NOTAVAILABLE;
    if (args->DstRect.left < 0 || args->DstRect.top < 0 ||
        args->DstRect.right <= args->DstRect.left ||
        args->DstRect.bottom <= args->DstRect.top ||
        args->DstRect.right > (LONG)target->width ||
        args->DstRect.bottom > (LONG)target->height) return E_INVALIDARG;
    if (args->DstRect.left || args->DstRect.top ||
        args->DstRect.right != (LONG)target->width ||
        args->DstRect.bottom != (LONG)target->height) {
        const osvgpu_wddm_rect_fill command = {
            .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
            .size = sizeof(command), .operation = OSVGPU_WDDM_COMMAND_FILL_RECT,
            .left = args->DstRect.left, .top = args->DstRect.top,
            .right = args->DstRect.right, .bottom = args->DstRect.bottom,
            .color = target->format == D3DDDIFMT_A8R8G8B8 ?
                args->Color : args->Color | 0xff000000u,
        };
        if (!device->render || !device->command_buffer ||
            device->command_buffer_size < sizeof(command) ||
            !device->allocation_list || !device->allocation_list_size)
            return D3DERR_NOTAVAILABLE;
        memcpy(device->command_buffer, &command, sizeof(command));
        device->allocation_list[0] = (D3DDDI_ALLOCATIONLIST){
            .hAllocation = target->allocation, .WriteOperation = TRUE,
        };
        D3DDDICB_RENDER render = {
            .CommandLength = sizeof(command), .NumAllocations = 1,
            .hContext = device->context,
        };
        target->submitted = TRUE;
        HRESULT status = device->render(device->runtime_device, &render);
        if (FAILED(status)) return status;
        device->command_buffer = render.pNewCommandBuffer;
        device->command_buffer_size = render.NewCommandBufferSize;
        device->allocation_list = render.pNewAllocationList;
        device->allocation_list_size = render.NewAllocationListSize;
        return status;
    }
    return submit_color_clear(device, target, args->Color);
}

static HRESULT APIENTRY flush(HANDLE device)
{
    /* CPU transfers complete inline and clears are submitted immediately. */
    return device ? S_OK : E_INVALIDARG;
}

#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM2_0
static HRESULT APIENTRY trim_residency_set(HANDLE device, D3DDDIARG_TRIMRESIDENCYSET *args)
{
    /* The runtime manages residency for allocation-list submissions. */
    return device && args ? S_OK : E_INVALIDARG;
}
#endif

#if OSVGPU_INTERNAL_D3D9_HAL
/* The calls d3d9.dll makes while it creates a HAL device. This device offers no
 * draws, so the state has no effect, except the scissor test on Clear. */
static HRESULT APIENTRY set_texture(HANDLE handle, UINT stage, HANDLE texture)
{
    osvgpu_d3d9_device *device = handle;
    if (!device) return E_INVALIDARG;
    /* The programmable pixel path has sixteen sampler slots. */
    if (stage>ARRAYSIZE(device->extra_textures)) return S_OK;
    const osvgpu_d3d9_resource *resource = texture ? find_resource(handle, texture) : NULL;
    if (texture && !resource) return E_INVALIDARG;
    OSVGPU_D3D9_TRACE("D3D9Tex alloc w h levels", resource ? resource->allocation : 0,
        resource ? resource->width : 0, resource ? resource->height : 0,
        resource ? resource->levels : 0);
    HANDLE *slot=stage ? &device->extra_textures[stage-1] : &device->texture;
    if (*slot!=texture) { *slot=texture; ++device->shader_generation[1]; }
    return S_OK;
}

static HRESULT APIENTRY set_texture_stage_state(HANDLE handle,
                                                const D3DDDIARG_TEXTURESTAGESTATE *args)
{
    osvgpu_d3d9_device *device = handle;
    if (!device || !args) return E_INVALIDARG;
#if OSVGPU_DDI_TRACE
    if (!args->Stage && args->State == D3DDDITSS_MAXMIPLEVEL)
        OSVGPU_D3D9_TRACE("D3D9Tex MAXMIPLEVEL", args->Value);
#endif
    if (args->Stage<16 && (args->State==D3DDDITSS_ADDRESSU || args->State==D3DDDITSS_ADDRESSV ||
        args->State==D3DDDITSS_ADDRESSW || args->State==D3DDDITSS_MINFILTER || args->State==D3DDDITSS_MAGFILTER))
        ++device->shader_generation[1];
    if (!args->Stage && (UINT)args->State < ARRAYSIZE(device->stage))
        device->stage[args->State] = args->Value;
    if (args->Stage && args->Stage<=ARRAYSIZE(device->extra_stage) &&
        (UINT)args->State<ARRAYSIZE(device->stage))
        device->extra_stage[args->Stage-1][args->State]=args->Value;
    if (args->Stage == 1 && args->State == D3DDDITSS_COLOROP)
        device->second_stage_operation = args->Value;
    return S_OK;
}

static HRESULT APIENTRY set_render_state(HANDLE handle, const D3DDDIARG_RENDERSTATE *args)
{
    osvgpu_d3d9_device *device = handle;
    if (!device || !args) return E_INVALIDARG;
    if ((args->State==D3DDDIRS_FOGENABLE || args->State==D3DDDIRS_FOGCOLOR ||
         args->State==D3DDDIRS_SPECULARENABLE) && device->states[args->State]!=args->Value)
        ++device->shader_generation[1];
    if ((UINT)args->State < ARRAYSIZE(device->states) && device->states[args->State]!=args->Value)
        ++device->shader_generation[0];
    if ((UINT)args->State < ARRAYSIZE(device->states))
        device->states[args->State] = args->Value;
    if (args->State == D3DDDIRS_SCISSORTESTENABLE)
        device->scissor_test = args->Value != 0;
    return S_OK;
}

static HRESULT APIENTRY set_scissor_rect(HANDLE handle, const RECT *rect)
{
    osvgpu_d3d9_device *device = handle;
    if (!device || !rect) return E_INVALIDARG;
    device->scissor = *rect;
    return S_OK;
}

static HRESULT APIENTRY create_vertex_decl(HANDLE handle, D3DDDIARG_CREATEVERTEXSHADERDECL *args,
                                           const D3DDDIVERTEXELEMENT *elements)
{
    osvgpu_d3d9_device *device = handle;
    if (!device || !args || !elements || !args->NumVertexElements ||
        args->NumVertexElements > MAXD3DDECLLENGTH)
        return E_INVALIDARG;
    const SIZE_T bytes = args->NumVertexElements * sizeof(*elements);
    osvgpu_d3d9_decl *decl = HeapAlloc(GetProcessHeap(), 0, sizeof(*decl) + bytes);
    if (!decl) return E_OUTOFMEMORY;
    decl->count = args->NumVertexElements;
    memcpy(decl->elements, elements, bytes);
    decl->next = device->decls;
    device->decls = decl;
    args->ShaderHandle = decl;
    return S_OK;
}

static osvgpu_d3d9_decl **decl_slot(osvgpu_d3d9_device *device, HANDLE handle)
{
    for (osvgpu_d3d9_decl **slot = &device->decls; *slot; slot = &(*slot)->next)
        if (*slot == handle) return slot;
    return NULL;
}

static HRESULT APIENTRY set_vertex_decl(HANDLE handle, HANDLE decl)
{
    osvgpu_d3d9_device *device = handle;
    if (!device) return E_INVALIDARG;
    if (!decl) { device->decl = NULL; return S_OK; }
    osvgpu_d3d9_decl **slot = decl_slot(device, decl);
    if (!slot) return E_INVALIDARG;
    device->decl = *slot;
    return S_OK;
}

static HRESULT APIENTRY delete_vertex_decl(HANDLE handle, HANDLE decl)
{
    osvgpu_d3d9_device *device = handle;
    if (!device) return E_INVALIDARG;
    osvgpu_d3d9_decl **slot = decl_slot(device, decl);
    if (!slot) return E_INVALIDARG;
    osvgpu_d3d9_decl *gone = *slot;
    *slot = gone->next;
#if OSVGPU_D3D9_RESIDENCY
    forget_block_binding(device, gone);
#endif
    if (device->decl == gone) device->decl = NULL;
    HeapFree(GetProcessHeap(), 0, gone);
    return S_OK;
}

static HRESULT APIENTRY set_viewport(HANDLE handle, const D3DDDIARG_VIEWPORTINFO *args)
{
    osvgpu_d3d9_device *device = handle;
    if (!device || !args) return E_INVALIDARG;
    device->viewport = *args;
    return S_OK;
}

static HRESULT APIENTRY update_w_info(HANDLE device, const D3DDDIARG_WINFO *args)
{
    return device && args ? S_OK : E_INVALIDARG;
}

#if OSVGPU_DDI_TRACE
/* What an open asks for: the allocation count, the first allocation's private
 * data size, its first word (the miniport's magic for a standard surface) and
 * whether it has an allocation handle. Zeros where there is nothing to read. */
static void trace_open_entry(const D3DDDIARG_OPENRESOURCE *args)
{
    UINT count = 0, size = 0, first = 0, allocation = 0;
    if (args && args->NumAllocations && args->pOpenAllocationInfo) {
#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM2_0
        const D3DDDI_OPENALLOCATIONINFO2 *info = args->pOpenAllocationInfo2;
#else
        const D3DDDI_OPENALLOCATIONINFO *info = args->pOpenAllocationInfo;
#endif
        size = info->PrivateDriverDataSize;
        if (info->pPrivateDriverData && size >= sizeof(first))
            memcpy(&first, info->pPrivateDriverData, sizeof(first));
        allocation = info->hAllocation != 0;
    }
    if (args)
        count = args->NumAllocations;
    OSVGPU_D3D9_TRACE("D3D9OpenResourceEntry allocations private first handle",
        count, size, first, allocation);
}
#endif

/* For a windowed Present the runtime opens the redirection surface DWM composes
 * the window from. Only the miniport's standard-allocation surface is accepted.
 * The allocation is the runtime's: DestroyResource drops the driver's record. */
static HRESULT APIENTRY open_resource(HANDLE handle, D3DDDIARG_OPENRESOURCE *args)
{
    osvgpu_d3d9_device *device = handle;
#if OSVGPU_DDI_TRACE
    /* Every entry, before any refusal: the refusals below write nothing. */
    trace_open_entry(args);
#endif
    if (!device || !args || !args->hResource || !args->pOpenAllocationInfo)
        return E_INVALIDARG;
    if (args->NumAllocations != 1)
        return D3DERR_NOTAVAILABLE;
#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM2_0
    const D3DDDI_OPENALLOCATIONINFO2 *info = args->pOpenAllocationInfo2;
#else
    const D3DDDI_OPENALLOCATIONINFO *info = args->pOpenAllocationInfo;
#endif
    osvgpu_umd_standard_desc desc;
    if (!info->hAllocation || !info->pPrivateDriverData ||
        info->PrivateDriverDataSize != sizeof(desc))
        return D3DERR_NOTAVAILABLE;
    memcpy(&desc, info->pPrivateDriverData, sizeof(desc));
    if (desc.magic != OSVGPU_WDDM_STANDARD_MAGIC ||
        desc.version != OSVGPU_WDDM_PRIMARY_VERSION || desc.size != sizeof(desc) ||
        (desc.format != OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM &&
         desc.format != OSVGPU_DXGI_FORMAT_BGRX8_UNORM) ||
        !desc.width || !desc.height ||
        desc.width > OSVGPU_UMD_MAX_TEXTURE_DIMENSION ||
        desc.height > OSVGPU_UMD_MAX_TEXTURE_DIMENSION ||
        (UINT64)desc.width * 4u > desc.pitch ||
        (UINT64)desc.pitch * desc.height > desc.allocation_bytes)
        return D3DERR_NOTAVAILABLE;

    osvgpu_d3d9_resource *resource = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*resource));
    if (!resource)
        return E_OUTOFMEMORY;
#if OSVGPU_D3D9_RESIDENCY
    HRESULT status = make_allocation_resident(device, info->hAllocation);
    if (FAILED(status)) {
        HeapFree(GetProcessHeap(), 0, resource);
        return status;
    }
#endif
    resource->opened = TRUE;
    resource->runtime_resource = args->hResource;
    resource->allocation = info->hAllocation;
    resource->width = desc.width;
    resource->height = desc.height;
    resource->depth = 1;
    resource->pitch = desc.pitch;
    resource->slice_pitch = desc.pitch * desc.height;
    resource->bytes_per_element = 4;
    resource->format = desc.format == OSVGPU_DXGI_FORMAT_BGRX8_UNORM ?
        D3DDDIFMT_X8R8G8B8 : D3DDDIFMT_A8R8G8B8;
    resource->next = device->resources;
    device->resources = resource;
    args->hResource = resource;
    OSVGPU_D3D9_TRACE("D3D9OpenResource width height pitch format",
        desc.width, desc.height, desc.pitch, desc.format);
    return S_OK;
}

static HRESULT APIENTRY set_depth_stencil(HANDLE handle,
                                          const D3DDDIARG_SETDEPTHSTENCIL *args)
{
    osvgpu_d3d9_device *device = handle;
    if (!device || !args) return E_INVALIDARG;
    osvgpu_d3d9_resource *depth = args->hZBuffer ?
        find_resource(device, args->hZBuffer) : NULL;
    if (args->hZBuffer && (!depth || !depth->depth_surface))
        return D3DERR_NOTAVAILABLE;
    device->depth_stencil = depth;
    return S_OK;
}
#endif

#if OSVGPU_D3D9_RESIDENCY
#include "osvgpu_umd_d3d9_translate.inc"
#include "osvgpu_umd_d3d9_shader.inc"
#include "osvgpu_umd_d3d9_fixed.inc"
#include "osvgpu_umd_d3d9_draw.inc"
#include "osvgpu_umd_d3d9_unsupported.inc"

/* The WDDM 1.3 slots. d3d9.dll flushes through pfnFlush1 only when the device
 * fills this group: with any of CheckCounterInfo, CheckCounter,
 * UpdateSubresourceUP, SetMarker or SetMarkerMode null (varied one at a time),
 * CreateDevice calls a null pointer. */
static HRESULT APIENTRY flush1(HANDLE device, UINT flags)
{
    (void)flags;
    return flush(device);
}

/* There are no device counters. */
static VOID APIENTRY check_counter_info(HANDLE device, D3DDDIARG_COUNTER_INFO *info)
{
    (void)device;
    if (info)
        *info = (D3DDDIARG_COUNTER_INFO){0};
}

static HRESULT APIENTRY check_counter(HANDLE device, D3DDDIQUERYTYPE query,
    D3DDDI_COUNTER_TYPE *type, UINT *active, LPSTR name, UINT *name_length,
    LPSTR units, UINT *units_length, LPSTR description, UINT *description_length)
{
    (void)device; (void)query; (void)type; (void)active; (void)name; (void)name_length;
    (void)units; (void)units_length; (void)description; (void)description_length;
    return E_INVALIDARG; /* There is no counter to describe. */
}

static HRESULT APIENTRY update_subresource_up(HANDLE device,
                                              const D3DDDIARG_UPDATESUBRESOURCEUP *args)
{
    return device && args ? D3DERR_NOTAVAILABLE : E_INVALIDARG;
}

/* Markers only annotate a capture; nothing records them. */
static HRESULT APIENTRY set_marker(HANDLE device)
{
    return device ? S_OK : E_INVALIDARG;
}

static HRESULT APIENTRY set_marker_mode(HANDLE device, D3DDDI_MARKERTYPE type, UINT flags)
{
    (void)type; (void)flags;
    return set_marker(device);
}

#if OSVGPU_INTERNAL_D3D9_HAL
/* A FLIPEX present names no destination (cards #241, #269): the kernel is given
 * the chain's shared back buffer alone, as the D3D10/11 driver gives it a
 * flip-model back buffer. Another process may read the buffer, so the work that
 * draws into it must have run first: a lock of it waits for that. */
static HRESULT present_flip_buffer(osvgpu_d3d9_device *device, osvgpu_d3d9_resource *source, D3DDDI_FLIPINTERVAL_TYPE interval)
{
    (void)interval;
    BYTE *unread;
    HRESULT status = map_surface(device, source, FALSE, FALSE, &unread);
    if (SUCCEEDED(status))
        status = unmap_surface(device, source);
    OSVGPU_D3D9_TRACE("D3D9Present1Flip waited", (UINT)status);
    if (FAILED(status))
        return status;
    D3DDDICB_PRESENT present = {
        .hSrcAllocation = source->allocation,
        .hContext = device->context,
#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM2_2_2
        .SyncIntervalOverrideValid=TRUE,.SyncIntervalOverride=interval,
#endif
    };
    source->submitted = TRUE; /* Even if the call fails. */
    return device->present(device->runtime_device, &present);
}

/* A windowed copy present: the kernel blits the back buffer into the opened
 * redirection surface, after the work already queued on this context. The
 * scheduler receives the requested interval. Destinationless flips use a
 * section-backed FLIPEX buffer or the allocated scanout primary. */
static HRESULT present_copy(osvgpu_d3d9_device *device, const D3DDDIARG_PRESENT1 *args)
{
    const D3DDDI_PRESENTFLAGS blt_only = {.Blt = 1};
    if (!args->phSrcResources || args->SrcResources != 1 ||
        (args->Flags.Value!=blt_only.Value && !(args->Flags.Value==4 && !args->hDstResource)) ||
        args->phSrcResources[0].SubResourceIndex || args->DstSubResourceIndex)
        return D3DERR_NOTAVAILABLE;
    osvgpu_d3d9_resource *source = find_resource(device, args->phSrcResources[0].hResource);
    if (!args->hDstResource) {
        if (!source || !source->section_backed || !source->allocation || !device->present)
            return D3DERR_NOTAVAILABLE;
        if (args->Flags.Flip && !source->primary) return D3DERR_NOTAVAILABLE;
        return present_flip_buffer(device, source,args->FlipInterval);
    }
    const osvgpu_d3d9_resource *destination = find_resource(device, args->hDstResource);
    if (!source || !destination || !destination->opened ||
        source->opened || !source->allocation)
        return E_INVALIDARG;
    if (!device->present)
        return D3DERR_NOTAVAILABLE;
    D3DDDICB_PRESENT present = {
        .hSrcAllocation = source->allocation,
        .hDstAllocation = destination->allocation,
        .hContext = device->context,
#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM2_2_2
        .SyncIntervalOverrideValid=TRUE,.SyncIntervalOverride=args->FlipInterval,
#endif
    };
    source->submitted = TRUE; /* Even if the call fails. */
    return device->present(device->runtime_device, &present);
}
#endif

#if OSVGPU_DDI_TRACE
/* The arguments present_copy can refuse on. destination: bit 0 hDstResource
 * given, bit 1 a resource of this device, bit 2 opened by open_resource.
 * source: bit 0 an array and at least one entry, bit 1 a resource of this
 * device, bit 2 with an allocation, bit 3 opened. Subresources: ~0 unread. */
static void trace_present_args(osvgpu_d3d9_device *device, const D3DDDIARG_PRESENT1 *args)
{
    UINT destination = 0, source = 0, source_sub = ~0u;
    if (args->hDstResource) {
        const osvgpu_d3d9_resource *found = find_resource(device, args->hDstResource);
        destination = 1u | (found ? 2u : 0u) | (found && found->opened ? 4u : 0u);
    }
    if (args->phSrcResources && args->SrcResources) {
        const osvgpu_d3d9_resource *found =
            find_resource(device, args->phSrcResources[0].hResource);
        source = 1u | (found ? 2u : 0u) | (found && found->allocation ? 4u : 0u) |
            (found && found->opened ? 8u : 0u);
        source_sub = args->phSrcResources[0].SubResourceIndex;
    }
    OSVGPU_D3D9_TRACE("D3D9Present1Args destination source source_sub destination_sub",
        destination, source, source_sub, args->DstSubResourceIndex);
}
#endif

/* A WDDM 2.0 device must fill this slot. Without the HAL switch it refuses. */
#if OSVGPU_D3D9_RESIDENCY
static HRESULT APIENTRY set_display_mode(HANDLE handle,const D3DDDIARG_SETDISPLAYMODE *args)
{
    osvgpu_d3d9_device *dev=handle;
    if (!dev || !args || args->SubResourceIndex) return E_INVALIDARG;
    const osvgpu_d3d9_resource *res=find_resource(dev,args->hResource);
    if (!res || !res->primary || !dev->set_mode) return D3DERR_NOTAVAILABLE;
    D3DDDICB_SETDISPLAYMODE mode={.hPrimaryAllocation=res->allocation};
    return dev->set_mode(dev->runtime_device,&mode);
}
#endif

static HRESULT APIENTRY present1(HANDLE device, D3DDDIARG_PRESENT1 *args)
{
    if (!device || !args)
        return E_INVALIDARG;
#if OSVGPU_INTERNAL_D3D9_HAL
#if OSVGPU_DDI_TRACE
    trace_present_args(device, args);
#endif
    const HRESULT status = present_copy(device, args);
    OSVGPU_D3D9_TRACE("D3D9Present1 sources flags interval status",
        args->SrcResources, args->Flags.Value, (UINT)args->FlipInterval, (UINT)status);
    return status;
#else
    return D3DERR_NOTAVAILABLE;
#endif
}
#endif

HRESULT osvgpu_d3d9_create_device_state(D3DDDIARG_CREATEDEVICE *args, BOOL timestamps,
                                        BOOL occlusion, BOOL level_views,
                                        BOOL mip_copies)
{
    static const D3DDDI_DEVICEFUNCS funcs = {
        .pfnDestroyDevice = destroy_device,
        .pfnSetRenderTarget = set_render_target, .pfnClear = clear_target,
        .pfnColorFill = color_fill,
#if !OSVGPU_INTERNAL_D3D9_HAL
        /* As a HAL it must be null: the runtime takes pfnCreateResource2 only. */
        .pfnCreateResource = create_resource,
#endif
        .pfnDestroyResource = destroy_resource,
        .pfnLock = lock_resource, .pfnUnlock = unlock_resource, .pfnBlt = blt,
#if OSVGPU_INTERNAL_D3D9_HAL
        .pfnSetRenderState = set_render_state, .pfnUpdateWInfo = update_w_info,
        .pfnSetViewport = set_viewport, .pfnSetScissorRect = set_scissor_rect,
        .pfnSetTexture = set_texture, .pfnSetTextureStageState = set_texture_stage_state,
        .pfnSetDepthStencil = set_depth_stencil, .pfnOpenResource = open_resource,
        .pfnCreateQuery = create_query, .pfnDestroyQuery = destroy_query,
        .pfnIssueQuery = issue_query, .pfnGetQueryData = get_query_data,
        .pfnCreateVertexShaderDecl = create_vertex_decl,
        .pfnSetVertexShaderDecl = set_vertex_decl,
        .pfnDeleteVertexShaderDecl = delete_vertex_decl,
#endif
#if OSVGPU_D3D9_RESIDENCY
        /* Beside pfnFlush1 the runtime requires pfnFlush to be null. */
        .pfnValidateDevice = unsupported_ValidateDevice,
        .pfnSetPixelShader = set_ps,
        .pfnSetPixelShaderConst = ps_const,
        .pfnSetIndices = set_indices,
        .pfnSetIndicesUm = set_indices_um,
        .pfnDrawIndexedPrimitive = draw_indexed_primitive,
        .pfnDrawRectPatch = unsupported_DrawRectPatch,
        .pfnDrawTriPatch = unsupported_DrawTriPatch,
        .pfnStateSet = state_set,
        .pfnSetPriority = unsupported_SetPriority,
        .pfnUpdatePalette = unsupported_UpdatePalette,
        .pfnSetPalette = unsupported_SetPalette,
        .pfnSetVertexShaderConst = vs_const,
        .pfnMultiplyTransform = multiply_transform,
        .pfnSetTransform = set_transform,
        .pfnSetZRange = set_z_range,
        .pfnSetMaterial = set_material,
        .pfnSetLight = set_light,
        .pfnCreateLight = create_light,
        .pfnDestroyLight = destroy_light,
        .pfnSetClipPlane = unsupported_SetClipPlane,
        .pfnGetInfo = unsupported_GetInfo,
        .pfnSetDisplayMode = set_display_mode,
        .pfnCreateVertexShaderFunc = create_vs,
        .pfnDeleteVertexShaderFunc = delete_vs,
        .pfnSetVertexShaderFunc = set_vs,
        .pfnSetVertexShaderConstI = vs_const_i,
        .pfnSetVertexShaderConstB = vs_const_b,
        .pfnSetStreamSourceFreq = set_stream_freq,
        .pfnSetConvolutionKernelMono = unsupported_SetConvolutionKernelMono,
        .pfnComposeRects = unsupported_ComposeRects,
        .pfnDepthFill = depth_fill,
        .pfnGenerateMipSubLevels = generate_mips,
        .pfnSetPixelShaderConstI = ps_const_i,
        .pfnSetPixelShaderConstB = ps_const_b,
        .pfnCreatePixelShader = create_ps,
        .pfnDeletePixelShader = delete_ps,
        .pfnCreateDecodeDevice = unsupported_CreateDecodeDevice,
        .pfnDestroyDecodeDevice = unsupported_DestroyDecodeDevice,
        .pfnSetDecodeRenderTarget = unsupported_SetDecodeRenderTarget,
        .pfnDecodeBeginFrame = unsupported_DecodeBeginFrame,
        .pfnDecodeEndFrame = unsupported_DecodeEndFrame,
        .pfnDecodeExecute = unsupported_DecodeExecute,
        .pfnDecodeExtensionExecute = unsupported_DecodeExtensionExecute,
        .pfnCreateVideoProcessDevice = unsupported_CreateVideoProcessDevice,
        .pfnDestroyVideoProcessDevice = unsupported_DestroyVideoProcessDevice,
        .pfnVideoProcessBeginFrame = unsupported_VideoProcessBeginFrame,
        .pfnVideoProcessEndFrame = unsupported_VideoProcessEndFrame,
        .pfnSetVideoProcessRenderTarget = unsupported_SetVideoProcessRenderTarget,
        .pfnVideoProcessBlt = unsupported_VideoProcessBlt,
        .pfnCreateExtensionDevice = unsupported_CreateExtensionDevice,
        .pfnDestroyExtensionDevice = unsupported_DestroyExtensionDevice,
        .pfnExtensionExecute = unsupported_ExtensionExecute,
        .pfnCreateOverlay = unsupported_CreateOverlay,
        .pfnUpdateOverlay = unsupported_UpdateOverlay,
        .pfnFlipOverlay = unsupported_FlipOverlay,
        .pfnGetOverlayColorControls = unsupported_GetOverlayColorControls,
        .pfnSetOverlayColorControls = unsupported_SetOverlayColorControls,
        .pfnDestroyOverlay = unsupported_DestroyOverlay,
        .pfnQueryResourceResidency = unsupported_QueryResourceResidency,
        .pfnGetCaptureAllocationHandle = unsupported_GetCaptureAllocationHandle,
        .pfnCaptureToSysMem = unsupported_CaptureToSysMem,
        .pfnLockAsync = unsupported_LockAsync,
        .pfnUnlockAsync = unsupported_UnlockAsync,
        .pfnCreateVideoProcessor = unsupported_CreateVideoProcessor,
        .pfnSetVideoProcessBltState = unsupported_SetVideoProcessBltState,
        .pfnGetVideoProcessBltStatePrivate = unsupported_GetVideoProcessBltStatePrivate,
        .pfnSetVideoProcessStreamState = unsupported_SetVideoProcessStreamState,
        .pfnGetVideoProcessStreamStatePrivate = unsupported_GetVideoProcessStreamStatePrivate,
        .pfnVideoProcessBltHD = unsupported_VideoProcessBltHD,
        .pfnDestroyVideoProcessor = unsupported_DestroyVideoProcessor,
        .pfnCreateAuthenticatedChannel = unsupported_CreateAuthenticatedChannel,
        .pfnAuthenticatedChannelKeyExchange = unsupported_AuthenticatedChannelKeyExchange,
        .pfnQueryAuthenticatedChannel = unsupported_QueryAuthenticatedChannel,
        .pfnConfigureAuthenticatedChannel = unsupported_ConfigureAuthenticatedChannel,
        .pfnDestroyAuthenticatedChannel = unsupported_DestroyAuthenticatedChannel,
        .pfnCreateCryptoSession = unsupported_CreateCryptoSession,
        .pfnCryptoSessionKeyExchange = unsupported_CryptoSessionKeyExchange,
        .pfnDestroyCryptoSession = unsupported_DestroyCryptoSession,
        .pfnEncryptionBlt = unsupported_EncryptionBlt,
        .pfnGetPitch = unsupported_GetPitch,
        .pfnStartSessionKeyRefresh = unsupported_StartSessionKeyRefresh,
        .pfnFinishSessionKeyRefresh = unsupported_FinishSessionKeyRefresh,
        .pfnGetEncryptionBltKey = unsupported_GetEncryptionBltKey,
        .pfnDecryptionBlt = unsupported_DecryptionBlt,
        .pfnResolveSharedResource = unsupported_ResolveSharedResource,
        .pfnDiscard = unsupported_Discard,
        .pfnOfferResources = unsupported_OfferResources,
        .pfnReclaimResources = unsupported_ReclaimResources,
        .pfnCheckDirectFlipSupport = unsupported_CheckDirectFlipSupport,
        .pfnCheckMultiPlaneOverlaySupport = unsupported_CheckMultiPlaneOverlaySupport,
        .pfnPresentMultiPlaneOverlay = unsupported_PresentMultiPlaneOverlay,
        .pfnCheckPresentDurationSupport = unsupported_CheckPresentDurationSupport,
        .pfnFlush1 = flush1, .pfnPresent1 = present1,
        .pfnCheckCounterInfo = check_counter_info, .pfnCheckCounter = check_counter,
        .pfnUpdateSubresourceUP = update_subresource_up,
        .pfnSetMarker = set_marker, .pfnSetMarkerMode = set_marker_mode,
        .pfnSetStreamSource = set_stream_source, .pfnDrawPrimitive2 = draw_primitive2,
        .pfnSetStreamSourceUm = set_stream_source_um, .pfnDrawPrimitive = draw_primitive,
        .pfnDrawIndexedPrimitive2 = draw_indexed_primitive2,
#else
        .pfnFlush = flush,
#endif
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

    (void)timestamps;
    (void)level_views;
    (void)mip_copies;
    (void)occlusion;
    device->runtime_device = args->hDevice;
#if OSVGPU_INTERNAL_D3D9_HAL
    /* The runtime sets every state; these hold until it does. */
    device->z_range.MaxZ = 1.f;
    for (UINT i=0;i<4;++i)
        device->world.m[i][i]=device->view.m[i][i]=device->projection.m[i][i]=1.f;
    device->material.Diffuse=(D3DCOLORVALUE){1,1,1,1};
    device->states[D3DDDIRS_LIGHTING]=device->states[D3DDDIRS_COLORVERTEX]=TRUE;
    device->states[D3DDDIRS_DIFFUSEMATERIALSOURCE]=D3DMCS_COLOR1;
    device->states[D3DDDIRS_FILLMODE] = D3DFILL_SOLID;
    device->states[D3DDDIRS_FOGEND]=device->states[D3DDDIRS_FOGDENSITY]=0x3f800000u;
    device->states[D3DDDIRS_SHADEMODE] = D3DSHADE_GOURAUD;
    device->states[D3DDDIRS_POINTSIZE] = OSVGPU_D3D9_POINT_SIZE_ONE;
    device->states[D3DDDIRS_CULLMODE] = D3DCULL_CCW;
    device->states[D3DDDIRS_COLORWRITEENABLE] = 0xf;
    device->states[D3DDDIRS_COLORWRITEENABLE1] = device->states[D3DDDIRS_COLORWRITEENABLE2] =
        device->states[D3DDDIRS_COLORWRITEENABLE3] = 0xf;
    device->stage[D3DDDITSS_MAXANISOTROPY] = 1;
    device->states[D3DDDIRS_SRCBLEND] = device->states[D3DDDIRS_SRCBLENDALPHA] =
        D3DBLEND_ONE;
    device->states[D3DDDIRS_DESTBLEND] = device->states[D3DDDIRS_DESTBLENDALPHA] =
        D3DBLEND_ZERO;
    device->states[D3DDDIRS_BLENDOP] = device->states[D3DDDIRS_BLENDOPALPHA] =
        D3DBLENDOP_ADD;
    device->states[D3DDDIRS_BLENDFACTOR] = 0xffffffffu;
    device->states[D3DDDIRS_ZWRITEENABLE] = TRUE;
    device->states[D3DDDIRS_ZFUNC] = D3DCMP_LESSEQUAL;
    device->states[D3DDDIRS_ALPHAFUNC] = D3DCMP_ALWAYS;
    device->stage[D3DDDITSS_COLOROP] = D3DTOP_MODULATE;
    device->stage[D3DDDITSS_ALPHAOP] = D3DTOP_SELECTARG1;
    device->stage[D3DDDITSS_COLORARG1] = device->stage[D3DDDITSS_ALPHAARG1] = D3DTA_TEXTURE;
    device->stage[D3DDDITSS_COLORARG2] = device->stage[D3DDDITSS_ALPHAARG2] = D3DTA_CURRENT;
    device->stage[D3DDDITSS_COLORARG0] = device->stage[D3DDDITSS_ALPHAARG0] = D3DTA_CURRENT;
    device->states[D3DDDIRS_TEXTUREFACTOR] = 0xffffffffu;
    device->stage[D3DDDITSS_ADDRESSW] = device->stage[D3DDDITSS_ADDRESSU] = device->stage[D3DDDITSS_ADDRESSV] = D3DTADDRESS_WRAP;
    device->stage[D3DDDITSS_MINFILTER] = device->stage[D3DDDITSS_MAGFILTER] = D3DTEXF_POINT;
    for (UINT i=0;i<ARRAYSIZE(device->extra_stage);++i) {
        DWORD *stage=device->extra_stage[i];
        memcpy(stage,device->stage,sizeof(device->stage));
        stage[D3DDDITSS_COLOROP]=stage[D3DDDITSS_ALPHAOP]=D3DTOP_DISABLE;
        stage[D3DDDITSS_TEXCOORDINDEX]=i+1;
    }
    device->second_stage_operation = D3DTOP_DISABLE;
    device->states[D3DDDIRS_LOCALVIEWER]=TRUE;
    device->states[D3DDDIRS_SPECULARMATERIALSOURCE]=D3DMCS_COLOR2;
    device->states[D3DDDIRS_STENCILFAIL] = device->states[D3DDDIRS_STENCILZFAIL] =
        device->states[D3DDDIRS_STENCILPASS] = D3DSTENCILOP_KEEP;
    device->states[D3DDDIRS_CCW_STENCILFAIL] =
        device->states[D3DDDIRS_CCW_STENCILZFAIL] =
        device->states[D3DDDIRS_CCW_STENCILPASS] = D3DSTENCILOP_KEEP;
    device->states[D3DDDIRS_STENCILFUNC] =
        device->states[D3DDDIRS_CCW_STENCILFUNC] = D3DCMP_ALWAYS;
    device->states[D3DDDIRS_STENCILMASK] =
        device->states[D3DDDIRS_STENCILWRITEMASK] = 0xffffffffu;
#endif
    device->allocate = args->pCallbacks->pfnAllocateCb;
    device->deallocate = args->pCallbacks->pfnDeallocateCb;
#if D3D_UMD_INTERFACE_VERSION >= D3D_UMD_INTERFACE_VERSION_WDDM2_0
    device->deallocate2 = args->pCallbacks->pfnDeallocate2Cb;
#endif
    device->destroy_context = args->pCallbacks->pfnDestroyContextCb;

    HRESULT status = args->pCallbacks->pfnCreateContextCb(device->runtime_device, &create);
    if (FAILED(status) || create.hContext == NULL) {
        HeapFree(GetProcessHeap(), 0, device);
        return FAILED(status) ? status : E_FAIL;
    }

    device->context = create.hContext;
    device->render = args->pCallbacks->pfnRenderCb;
#if OSVGPU_INTERNAL_D3D9_HAL
    device->set_mode = args->pCallbacks->pfnSetDisplayModeCb;
    device->present = args->pCallbacks->pfnPresentCb;
    device->signal = args->pCallbacks->pfnSignalSynchronizationObject2Cb;
    device->timestamps = OSVGPU_D3D9_RESIDENCY && timestamps;
    device->occlusion = OSVGPU_D3D9_RESIDENCY && occlusion;
    device->level_views = level_views;
    device->mip_copies = mip_copies;
#endif
    device->lock_allocation = args->pCallbacks->pfnLockCb;
    device->unlock_allocation = args->pCallbacks->pfnUnlockCb;
#if OSVGPU_D3D9_RESIDENCY
    status = create_paging_queue(device, args->pCallbacks);
    if (FAILED(status)) {
        D3DDDICB_DESTROYCONTEXT destroy = {.hContext = create.hContext};
        /* The queue's error is the one to report. */
        if (FAILED(args->pCallbacks->pfnDestroyContextCb(device->runtime_device, &destroy)))
            OSVGPU_D3D9_TRACE("D3D9CreateDevice context left behind", status);
        HeapFree(GetProcessHeap(), 0, device);
        return status;
    }
#endif
    device->command_buffer = create.pCommandBuffer;
    device->command_buffer_size = create.CommandBufferSize;
    device->allocation_list = create.pAllocationList;
    device->allocation_list_size = create.AllocationListSize;
    *args->pDeviceFuncs = funcs;
    args->hDevice = device;
    return S_OK;
}
