/* D3D12 command queues, command pools, recorders and command lists, and their
 * submission (card #28, first piece), compiled with OSVGPU_INTERNAL_D3D12.
 *
 * A queue is a kernel context with GPU virtual addressing, which needs a
 * miniport built with OSVGPU_INTERNAL_GPUMMU, and command buffers of its own:
 * system memory made into buffer allocations, mapped at a GPU virtual address
 * and made resident. A command list records push buffer words in ordinary
 * memory. ExecuteCommandLists copies each list into a free slot of a command
 * buffer, appends a release of the submission's number into the first buffer's
 * last page, and submits the slot by its GPU address. A slot is free again once
 * the release of its last submission has arrived. An empty list is submitted
 * too, as the release alone.
 *
 * With no free slot the queue takes another buffer instead of waiting: a queue
 * may be waiting for a fence that the thread submitting to it signals later.
 * It waits only when it has all the buffers it may have, or cannot make one.
 *
 * The commands that are recorded are WriteBufferImmediate and, once the
 * miniport has bound the copy object (card #264), CopyBufferRegion between
 * buffers (osvgpu_umd_d3d12_copy.inc). Empty state resets and diagnostic
 * markers record no words. Unsupported commands fail the list. The driver's
 * Signal and Wait only name the one adapter: the design takes the runtime to
 * signal and wait its monitored fences on the queue's context itself.
 *
 * A refused submission reports the device as removed, as do the execution of a
 * list that is not a closed, unfailed one and a GPU that does not release a
 * slot, or finish a destroyed queue's work, in time. No wait here is
 * unbounded. None of this has run under Windows or on a GPU. */

#include "osvgpu/escape.h"

#define OSVGPU_D3D12_QUEUE_MAGIC 0x51323144u
#define OSVGPU_D3D12_LIST_MAGIC 0x4c323144u

/* Queue creation leaves a line per step and per refusal in a build with
 * OSVGPU_DDI_TRACE (osvgpu_trace_status in osvgpu_umd_stub.c); a test may
 * supply its own. */
#if defined(OSVGPU_D3D12_TRACE)
#define OSVGPU_D3D12_TRACE_ENABLED 1
#elif defined(OSVGPU_DDI_TRACE) && OSVGPU_DDI_TRACE
#define OSVGPU_D3D12_TRACE_ENABLED 1
#define OSVGPU_D3D12_TRACE(label, value) osvgpu_trace_status((label), (HRESULT)(value))
#else
#define OSVGPU_D3D12_TRACE_ENABLED 0
#define OSVGPU_D3D12_TRACE(label, value) ((void)0)
#endif

/* A paging operation that did not finish in osvgpu_d3d12_wait_ms. */
#define OSVGPU_D3D12_E_PAGING_TIMEOUT HRESULT_FROM_WIN32(ERROR_TIMEOUT)

#define OSVGPU_D3D12_SLOTS 8u /* in a command buffer */
#define OSVGPU_D3D12_BUFFERS 32u /* at most, in a queue */
#define OSVGPU_D3D12_SLOT_BYTES 16384u
/* A list has to fit a slot together with the release behind it. */
#define OSVGPU_D3D12_LIST_DWORDS \
    (OSVGPU_D3D12_SLOT_BYTES / 4u - OSVGPU_HOST_SEMA_DWORDS)
/* A buffer is its slots and one page more; the first buffer's last page is
 * the one the releases go to. */
#define OSVGPU_D3D12_PROGRESS_OFFSET (OSVGPU_D3D12_SLOTS * OSVGPU_D3D12_SLOT_BYTES)
#define OSVGPU_D3D12_BUFFER_BYTES (OSVGPU_D3D12_PROGRESS_OFFSET + 4096u)

/* The longest wait for the paging queue or for the GPU. The miniport reports a
 * packet that has not completed after 5 s. */
static DWORD osvgpu_d3d12_wait_ms = 10000;

/* Each recorded draw refers to immutable constant data. A submitted slot
 * keeps its chain alive through GPU retirement, including list reset/replay. */
struct osvgpu_d3d12_constants {
    LONG refs;
    struct osvgpu_d3d12_constants *previous;
    struct osvgpu_d3d12_heap_backing *backing;
};
static void osvgpu_d3d12_drop_constants(struct osvgpu_d3d12_constants *head);

struct osvgpu_d3d12_buffer {
    BYTE *memory;
    D3DKMT_HANDLE allocation;
    D3DGPU_VIRTUAL_ADDRESS address; /* 0: not mapped */
    struct osvgpu_d3d12_constants *constants[OSVGPU_D3D12_SLOTS];
    UINT32 used[OSVGPU_D3D12_SLOTS]; /* each slot's last submission */
    BOOL taken[OSVGPU_D3D12_SLOTS];  /* the slot has had one */
};

struct osvgpu_d3d12_queue {
    UINT magic;
    struct osvgpu_d3d12_device *device;
    D3D12DDI_HRTCOMMANDQUEUE runtime;
    UINT queue_class;
    SRWLOCK lock;
    HANDLE context;
    D3DKMT_HANDLE paging_queue;
    BOOL kernel_paging; /* the paging queue is the device's kernel callbacks' */
    HRESULT failure;    /* why the queue could not be made */
    const volatile UINT64 *paging_fence;
    UINT buffer_count;
    struct osvgpu_d3d12_buffer buffers[OSVGPU_D3D12_BUFFERS];
    UINT next;        /* the slot to look at first */
    UINT32 submitted; /* the last submission's number */
};

#include "osvgpu/wddm_compute_launch.h"
#if OSVGPU_INTERNAL_D3D12_COMPUTE_STATE
#include "osvgpu/wddm_compute_store_profile.h"
#define OSVGPU_D3D12_DISPATCH_BYTES 768u
#else
#define OSVGPU_D3D12_DISPATCH_BYTES 512u
#endif
#define OSVGPU_D3D12_DISPATCH_DWORDS (OSVGPU_D3D12_DISPATCH_BYTES / 4u)
struct osvgpu_d3d12_dispatch_record {
#if OSVGPU_INTERNAL_D3D12_COMPUTE_STATE
    UINT value;
#endif
    UINT word;
    struct osvgpu_wddm_compute_prepare packet;
    struct osvgpu_wddm_compute_range code, storage;
};

struct osvgpu_d3d12_chunk {
    struct osvgpu_d3d12_chunk *next;
    UINT count, dispatch_count;
    struct osvgpu_d3d12_dispatch_record dispatch[4];
    UINT32 words[];
};

struct osvgpu_d3d12_list {
    UINT magic;
    struct osvgpu_d3d12_device *device;
    D3D12DDI_HRTCOMMANDLIST runtime;
    UINT queue_class;
    BOOL recording;  /* between Reset and Close */
    BOOL executable; /* closed after a recording */
    HRESULT recording_error; /* first error, until the next Reset */
    SIZE_T unsupported_offset; /* zero unless an unsupported slot caused it */
    D3D12DDI_HPIPELINESTATE pipeline;
    D3D12DDI_HROOTSIGNATURE graphics_root, compute_root;
    struct osvgpu_d3d12_chunk *chunks, *last_chunk;
    struct osvgpu_d3d12_constants *snapshots;
    UINT graphics_constants[64][64];
    UINT64 compute_address[64];
    UINT dispatch_count;
    struct osvgpu_d3d12_dispatch_record dispatch[4];
    D3D12DDI_PRIMITIVE_TOPOLOGY topology;
    D3D12DDI_HRESOURCE render_target, second_target, depth_target;
    D3D12DDI_INDEX_BUFFER_VIEW index;
    D3D12DDI_HDESCRIPTORHEAP heaps[2];
    D3D12DDI_GPU_DESCRIPTOR_HANDLE tables[64];
    D3D12DDI_GPU_VIRTUAL_ADDRESS cbvs[64];
    D3D12DDI_VERTEX_BUFFER_VIEW vertices[32];
    D3D12DDI_VIEWPORT viewports[16];
    D3D12DDI_RECT scissors[16];
    UINT viewport_count, scissor_count;
    BOOL predication;
    BOOL protected_session;
    UINT count;
    UINT32 words[OSVGPU_D3D12_LIST_DWORDS];
};

/* Pools and recorders keep nothing: a list records into its own storage. */
struct osvgpu_d3d12_pool { void *unused; };
struct osvgpu_d3d12_recorder { void *unused; };

static void osvgpu_d3d12_remove_device(struct osvgpu_d3d12_device *device,
    HRESULT reason)
{
    (void)reason;
    if (InterlockedExchange(&device->removed, 1))
        return;
    OSVGPU_D3D12_TRACE("D3D12 device marked removed, reason", reason);
    if (device->core && device->core->pfnSetErrorCb)
        device->core->pfnSetErrorCb((D3D10DDI_HRTDEVICE){device->runtime_device},
            D3DDDIERR_DEVICEREMOVED);
}

static struct osvgpu_d3d12_queue *osvgpu_d3d12_queue_from(D3D12DDI_HCOMMANDQUEUE handle)
{
    struct osvgpu_d3d12_queue *queue = handle.pDrvPrivate;
    return queue && queue->magic == OSVGPU_D3D12_QUEUE_MAGIC ? queue : NULL;
}

static struct osvgpu_d3d12_list *osvgpu_d3d12_list_from(D3D12DDI_HCOMMANDLIST handle)
{
    struct osvgpu_d3d12_list *list = handle.pDrvPrivate;
    return list && list->magic == OSVGPU_D3D12_LIST_MAGIC ? list : NULL;
}

/* Host methods SEMAPHOREA to SEMAPHORED: a four byte release of `value` that
 * waits for the engine to be idle, as the miniport's own fences do. */
static void osvgpu_d3d12_encode_release(UINT32 *words, UINT64 address, UINT32 value)
{
    words[0] = OSVGPU_HOST_SEMA_HDR;
    words[1] = (UINT32)(address >> 32);
    words[2] = (UINT32)address;
    words[3] = value;
    words[4] = OSVGPU_HOST_SEMA_D & ~(1u << 20);
}

static BOOL osvgpu_d3d12_paging_done(const volatile UINT64 *fence, UINT64 value)
{
    const ULONGLONG start = GetTickCount64();
    while (*fence < value) {
        if (GetTickCount64() - start >= osvgpu_d3d12_wait_ms)
            return FALSE;
        Sleep(1);
    }
    return TRUE;
}

static UINT32 osvgpu_d3d12_progress(const struct osvgpu_d3d12_queue *queue)
{
    return *(const volatile UINT32 *)(queue->buffers[0].memory +
        OSVGPU_D3D12_PROGRESS_OFFSET);
}

/* Whether submission `number` has been released, waiting at most `wait_ms`.
 * The comparison survives the number wrapping. */
static BOOL osvgpu_d3d12_released(const struct osvgpu_d3d12_queue *queue, UINT32 number,
    DWORD wait_ms)
{
    const ULONGLONG start = GetTickCount64();
    while ((INT32)(osvgpu_d3d12_progress(queue) - number) < 0) {
        const ULONGLONG waited = GetTickCount64() - start;
        if (waited >= wait_ms)
            return FALSE;
        Sleep(waited < 2 ? 0 : 1); /* give up the processor on a long wait */
    }
    return TRUE;
}

/* Gives a buffer back, whole or partly made. False where the kernel keeps it:
 * its pages are then left alone. */
static BOOL osvgpu_d3d12_free_buffer(struct osvgpu_d3d12_device *device,
    struct osvgpu_d3d12_buffer *buffer)
{
    for (UINT i = 0; i < OSVGPU_D3D12_SLOTS; ++i) osvgpu_d3d12_drop_constants(buffer->constants[i]);
    if (buffer->address) {
        const D3DDDICB_FREEGPUVIRTUALADDRESS unmap = {
            .BaseAddress = buffer->address, .Size = OSVGPU_D3D12_BUFFER_BYTES,
        };
        if (FAILED(device->kernel->pfnFreeGpuVirtualAddressCb(
                device->runtime_device, &unmap)))
            return FALSE;
        buffer->address = 0;
    }
    if (buffer->allocation) {
        const D3D12DDICB_DEALLOCATE_0022 deallocate = {
            .NumAllocations = 1, .HandleList = &buffer->allocation,
        };
        if (FAILED(device->core->pfnDeallocateCb(
                (D3D12DDI_HRTDEVICE){device->runtime_device}, &deallocate)))
            return FALSE;
        buffer->allocation = 0;
    }
    if (buffer->memory)
        VirtualFree(buffer->memory, 0, MEM_RELEASE);
    memset(buffer, 0, sizeof(*buffer));
    return TRUE;
}

/* Records why the queue is not made: a callback's own failure, or
 * E_UNEXPECTED where it succeeded without what it should have given. */
static BOOL osvgpu_d3d12_refuse(struct osvgpu_d3d12_queue *queue, HRESULT status)
{
    queue->failure = FAILED(status) ? status : E_UNEXPECTED;
    return FALSE;
}

/* The command buffer test below, for the reason it gives when it fails. */
static BOOL osvgpu_d3d12_usable_address(D3DGPU_VIRTUAL_ADDRESS address)
{
    return address && !(address % 4096u) && address < OSVGPU_GPFIFO_GPU_VA_LIMIT &&
        OSVGPU_D3D12_BUFFER_BYTES <= OSVGPU_GPFIFO_GPU_VA_LIMIT - address;
}

/* Fills the empty `buffer`; a failure leaves what was made for the caller to
 * free and its reason in queue->failure. */
static BOOL osvgpu_d3d12_make_buffer(struct osvgpu_d3d12_queue *queue,
    struct osvgpu_d3d12_buffer *buffer)
{
    struct osvgpu_d3d12_device *device = queue->device;

    queue->failure = E_OUTOFMEMORY;
    buffer->memory = VirtualAlloc(NULL, OSVGPU_D3D12_BUFFER_BYTES,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!buffer->memory)
        return FALSE;
    /* The miniport has VidMm use these pages themselves (ExistingSysMem): the
     * GPU address below and this process's pointer are to reach one memory. */
    osvgpu_umd_resource_desc desc = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC,
        .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(desc),
        .width = OSVGPU_D3D12_BUFFER_BYTES,
        .height = 1,
        .pitch = OSVGPU_D3D12_BUFFER_BYTES,
        .flags = OSVGPU_UMD_RESOURCE_BUFFER,
        .allocation_bytes = OSVGPU_D3D12_BUFFER_BYTES,
        .user_address = (UINT64)(ULONG_PTR)buffer->memory,
    };
    D3D12DDI_ALLOCATION_INFO_0022 info = {
        .pSystemMem = buffer->memory,
        .pPrivateDriverData = &desc,
        .PrivateDriverDataSize = sizeof(desc),
    };
    D3D12DDICB_ALLOCATE_0022 allocate = {.NumAllocations = 1, .pAllocationInfo = &info};
    HRESULT status = device->core->pfnAllocateCb(
        (D3D12DDI_HRTDEVICE){device->runtime_device}, &allocate);
    OSVGPU_D3D12_TRACE("D3D12 queue AllocateCb", status);
    if (FAILED(status) || !info.hAllocation)
        return osvgpu_d3d12_refuse(queue, status);
    buffer->allocation = info.hAllocation;

    D3DDDI_MAPGPUVIRTUALADDRESS map = {
        .hPagingQueue = queue->paging_queue,
        .hAllocation = buffer->allocation,
        .SizeInPages = OSVGPU_D3D12_BUFFER_BYTES / 4096u,
    };
    map.Protection.Write = 1;
    status = device->kernel->pfnMapGpuVirtualAddressCb(device->runtime_device, &map);
    OSVGPU_D3D12_TRACE("D3D12 queue MapGpuVirtualAddressCb", status);
    if (FAILED(status) && status != E_PENDING)
        return osvgpu_d3d12_refuse(queue, status);
    buffer->address = map.VirtualAddress;
    OSVGPU_D3D12_TRACE("D3D12 queue buffer GPU VA high", buffer->address >> 32);
    OSVGPU_D3D12_TRACE("D3D12 queue buffer GPU VA low", (UINT32)buffer->address);
    queue->failure = osvgpu_d3d12_usable_address(buffer->address) ?
        OSVGPU_D3D12_E_PAGING_TIMEOUT : E_UNEXPECTED;
    /* Host semaphore methods carry 40 address bits. */
    if (!buffer->address || buffer->address % 4096u ||
        buffer->address >= OSVGPU_GPFIFO_GPU_VA_LIMIT ||
        OSVGPU_D3D12_BUFFER_BYTES > OSVGPU_GPFIFO_GPU_VA_LIMIT - buffer->address ||
        (status == E_PENDING && !osvgpu_d3d12_paging_done(queue->paging_fence, map.PagingFenceValue)))
        return FALSE;

    D3DDDI_MAKERESIDENT resident = {
        .hPagingQueue = queue->paging_queue,
        .NumAllocations = 1,
        .AllocationList = &buffer->allocation,
    };
    status = device->kernel->pfnMakeResidentCb(device->runtime_device, &resident);
    OSVGPU_D3D12_TRACE("D3D12 queue MakeResidentCb", status);
    queue->failure = status == E_PENDING ? OSVGPU_D3D12_E_PAGING_TIMEOUT : status;
    if (FAILED(status) && status != E_PENDING)
        return FALSE;
    return status != E_PENDING ||
        osvgpu_d3d12_paging_done(queue->paging_fence, resident.PagingFenceValue);
}

/* Also takes down a queue that was only partly made. Where the GPU may still be
 * reading the command buffers, they are left mapped and allocated: the kernel
 * takes them back with the device. */
static void osvgpu_d3d12_close_queue(struct osvgpu_d3d12_queue *queue)
{
    struct osvgpu_d3d12_device *device = queue->device;
    const BOOL idle = !queue->submitted || osvgpu_d3d12_released(queue, queue->submitted,
        InterlockedCompareExchange(&device->removed, 0, 0) ? 0 : osvgpu_d3d12_wait_ms);
    if (!idle)
        osvgpu_d3d12_remove_device(device, DXGI_ERROR_DEVICE_HUNG);
    BOOL release = idle;
    if (queue->context) {
        const D3DDDICB_DESTROYCONTEXT destroy = {.hContext = queue->context};
        if (FAILED(device->core->pfnDestroyContextCb(queue->runtime, &destroy)))
            release = FALSE;
    }
    /* The first buffer may be only partly made, and is not counted then. The
     * releases go to it, so it goes last. */
    for (UINT i = queue->buffer_count ? queue->buffer_count : 1u; release && i; --i)
        (void)osvgpu_d3d12_free_buffer(device, &queue->buffers[i - 1u]);
    if (queue->paging_queue) {
        const D3DDDI_DESTROYPAGINGQUEUE destroy = {.hPagingQueue = queue->paging_queue};
        const HRESULT destroyed = queue->kernel_paging ?
            device->kernel->pfnDestroyPagingQueueCb(device->runtime_device, &destroy) :
            device->core->pfnDestroyPagingQueueCb(queue->runtime, &destroy);
        (void)destroyed; /* nothing depends on it */
    }
    memset(queue, 0, sizeof(*queue));
}

static BOOL osvgpu_d3d12_build_queue(struct osvgpu_d3d12_queue *queue)
{
    struct osvgpu_d3d12_device *device = queue->device;

    D3DDDICB_CREATECONTEXTVIRTUAL context = {.NodeOrdinal = 0};
    HRESULT status = device->core->pfnCreateContextVirtualCb(queue->runtime, &context);
    OSVGPU_D3D12_TRACE("D3D12 queue CreateContextVirtualCb", status);
    if (FAILED(status) || !context.hContext)
        return osvgpu_d3d12_refuse(queue, status);
    queue->context = context.hContext;

    /* The paging queue is the device's: through the kernel callbacks when the
     * runtime leaves the core-layer pair out, as D3D12Core does (card #29). */
    D3DDDICB_CREATEPAGINGQUEUE paging = {.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL};
    status = queue->kernel_paging ?
        device->kernel->pfnCreatePagingQueueCb(device->runtime_device, &paging) :
        device->core->pfnCreatePagingQueueCb(queue->runtime, &paging);
    OSVGPU_D3D12_TRACE(queue->kernel_paging ? "D3D12 queue kernel CreatePagingQueueCb" :
        "D3D12 queue core CreatePagingQueueCb", status);
    if (FAILED(status) || !paging.hPagingQueue)
        return osvgpu_d3d12_refuse(queue, status);
    queue->paging_queue = paging.hPagingQueue;
    queue->paging_fence = paging.FenceValueCPUVirtualAddress;
    if (!queue->paging_fence)
        return osvgpu_d3d12_refuse(queue, E_UNEXPECTED);
    if (!osvgpu_d3d12_make_buffer(queue, &queue->buffers[0]))
        return FALSE;
    OSVGPU_D3D12_TRACE("D3D12 queue made", 0);
    queue->buffer_count = 1;
    return TRUE;
}

/* The copy object (card #264). Every queue of a process runs on that
 * process's one virtual channel, so the first queue to have a context asks the
 * miniport to bind FERMI_TWOD_A there, naming its context, and the answer holds
 * for the device. A refusal, a runtime without the callback, or no answer
 * fails only the lists that copy; nothing else changes. */
enum { OSVGPU_D3D12_COPY_UNKNOWN, OSVGPU_D3D12_COPY_BOUND, OSVGPU_D3D12_COPY_REFUSED };

/* Each escape's answer leaves trace lines in a build with OSVGPU_DDI_TRACE
 * (osvgpu_trace_status in osvgpu_umd_stub.c); a test may supply its own. */
#ifndef OSVGPU_D3D12_COPY_TRACE
#if defined(OSVGPU_DDI_TRACE) && OSVGPU_DDI_TRACE
#define OSVGPU_D3D12_COPY_TRACE(label, value) osvgpu_trace_status((label), (HRESULT)(value))
#else
#define OSVGPU_D3D12_COPY_TRACE(label, value) ((void)0)
#endif
#endif

/* One OSVGPU_ESCAPE_BIND_PROCESS_COPY through the runtime: its call result,
 * then the miniport's status and class from the packet, each traced under
 * `label`. TRUE if the object is bound. */
static BOOL osvgpu_d3d12_copy_escape(struct osvgpu_d3d12_device *device,
    struct osvgpu_d3d12_queue *queue, HANDLE runtime_device, const char *const labels[3],
    HRESULT *call, UINT32 *status)
{
    osvgpu_escape_packet packet = {
        .magic = OSVGPU_ESCAPE_MAGIC, .version = OSVGPU_ESCAPE_VERSION,
        .operation = OSVGPU_ESCAPE_BIND_PROCESS_COPY,
    };
    D3DDDICB_ESCAPE escape = {
        .hDevice = runtime_device,
        .pPrivateDriverData = &packet,
        .PrivateDriverDataSize = sizeof(packet),
        .hContext = queue->context,
    };
    (void)labels; /* used only by the trace */
    *call = device->kernel->pfnEscapeCb(device->runtime_adapter, &escape);
    OSVGPU_D3D12_COPY_TRACE(labels[0], *call);
    OSVGPU_D3D12_COPY_TRACE(labels[1], packet.status);
    OSVGPU_D3D12_COPY_TRACE(labels[2], packet.payload[0]);
    *status = packet.status;
    return SUCCEEDED(*call) && !packet.status && packet.payload[0] == OSVGPU_TWOD_CLASS;
}

/* Assumed, not yet measured on a guest (assumption 4 in
 * notes/d3d12-process-copy-20261203.md): that D3D12's pfnEscapeCb takes the
 * runtime's adapter handle (hRTAdapter) with hDevice NULL and the queue's
 * context. If that call itself fails and the miniport has written no answer
 * into the packet, it is made once more naming the runtime device. The trace
 * then tells the cases apart: the second call bound the object (the runtime
 * refused the NULL device handle), both calls failed alike (it refused the
 * adapter handle, or the escape), or the packet carries the miniport's own
 * refusal (GpuVaVirtualCopyStatusTrace in the miniport's registry key). */
static void osvgpu_d3d12_bind_copy(struct osvgpu_d3d12_queue *queue)
{
    static const char *const null_device[3] = {
        "D3D12 copy escape (hDevice NULL) call",
        "D3D12 copy escape (hDevice NULL) packet status",
        "D3D12 copy escape (hDevice NULL) class",
    };
    static const char *const runtime_device[3] = {
        "D3D12 copy escape (hDevice runtime) call",
        "D3D12 copy escape (hDevice runtime) packet status",
        "D3D12 copy escape (hDevice runtime) class",
    };
    struct osvgpu_d3d12_device *device = queue->device;
    if (InterlockedCompareExchange(&device->copy, 0, 0) != OSVGPU_D3D12_COPY_UNKNOWN)
        return;
    LONG answer = OSVGPU_D3D12_COPY_REFUSED;
    if (device->kernel->pfnEscapeCb && device->runtime_adapter && queue->context) {
        HRESULT call = S_OK;
        UINT32 status = 0;
        if (osvgpu_d3d12_copy_escape(device, queue, NULL, null_device, &call, &status))
            answer = OSVGPU_D3D12_COPY_BOUND;
        else if (FAILED(call) && !status && device->runtime_device &&
                 osvgpu_d3d12_copy_escape(device, queue, device->runtime_device,
                     runtime_device, &call, &status))
            answer = OSVGPU_D3D12_COPY_BOUND;
    } else {
        OSVGPU_D3D12_COPY_TRACE("D3D12 copy escape not made (no callback, adapter or context)",
            (device->kernel->pfnEscapeCb ? 1u : 0u) | (device->runtime_adapter ? 2u : 0u) |
            (queue->context ? 4u : 0u));
    }
    OSVGPU_D3D12_COPY_TRACE("D3D12 copy object bound", answer == OSVGPU_D3D12_COPY_BOUND);
    InterlockedCompareExchange(&device->copy, answer, OSVGPU_D3D12_COPY_UNKNOWN);
}

/* One direct queue (3D, with or without compute and copy) or a copy queue. */
static BOOL osvgpu_d3d12_queue_kind(D3D12DDI_COMMAND_QUEUE_FLAGS flags)
{
    /* And a compute queue (card #29). The flags name every engine a queue's
     * lists may use: the runtime gives 3D|COMPUTE|COPY (7) for a direct queue,
     * COMPUTE|COPY (6) for a compute queue and COPY (4) for a copy queue. All
     * run on the one virtual context; nothing recorded depends on the kind. */
    const UINT engines = D3D12DDI_COMMAND_QUEUE_FLAG_3D |
        D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE | D3D12DDI_COMMAND_QUEUE_FLAG_COPY;
    return flags && !((UINT)flags & ~engines);
}

/* The DDI engine mask may include lower-class commands. The highest
 * engine identifies the API list type for ExecuteCommandLists. */
static UINT osvgpu_d3d12_queue_class(UINT flags)
{
    if (flags & D3D12DDI_COMMAND_QUEUE_FLAG_3D)
        return D3D12DDI_COMMAND_QUEUE_FLAG_3D;
    if (flags & D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE)
        return D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE;
    return D3D12DDI_COMMAND_QUEUE_FLAG_COPY;
}

/* The label of the first callback a queue needs that the runtime left out, or
 * NULL. Sets *kernel_paging where only the kernel callbacks have the paging
 * queue pair. */
static const char *osvgpu_d3d12_missing_callback(const struct osvgpu_d3d12_device *device,
    BOOL *kernel_paging)
{
    const D3DDDI_DEVICECALLBACKS *kernel = device->kernel;
    const D3D12DDI_CORELAYER_DEVICECALLBACKS_0062 *core = device->core;
    if (!kernel)
        return "D3D12 queue refused: no kernel callbacks";
    if (!core)
        return "D3D12 queue refused: no core-layer callbacks";
    OSVGPU_D3D12_TRACE("D3D12 queue paging callbacks (1,2 core; 4,8 kernel)",
        (core->pfnCreatePagingQueueCb ? 1u : 0u) | (core->pfnDestroyPagingQueueCb ? 2u : 0u) |
        (kernel->pfnCreatePagingQueueCb ? 4u : 0u) |
        (kernel->pfnDestroyPagingQueueCb ? 8u : 0u));
    if (!kernel->pfnMapGpuVirtualAddressCb)
        return "D3D12 queue refused: no MapGpuVirtualAddressCb";
    if (!kernel->pfnFreeGpuVirtualAddressCb)
        return "D3D12 queue refused: no FreeGpuVirtualAddressCb";
    if (!kernel->pfnMakeResidentCb)
        return "D3D12 queue refused: no kernel MakeResidentCb";
    if (!kernel->pfnSubmitCommandCb)
        return "D3D12 queue refused: no SubmitCommandCb";
    if (!core->pfnSetErrorCb)
        return "D3D12 queue refused: no SetErrorCb";
    if (!core->pfnCreateContextVirtualCb)
        return "D3D12 queue refused: no CreateContextVirtualCb";
    if (!core->pfnDestroyContextCb)
        return "D3D12 queue refused: no DestroyContextCb";
    if (!core->pfnAllocateCb)
        return "D3D12 queue refused: no AllocateCb";
    if (!core->pfnDeallocateCb)
        return "D3D12 queue refused: no DeallocateCb";
    *kernel_paging = !core->pfnCreatePagingQueueCb || !core->pfnDestroyPagingQueueCb;
    if (*kernel_paging &&
        (!kernel->pfnCreatePagingQueueCb || !kernel->pfnDestroyPagingQueueCb))
        return "D3D12 queue refused: no paging queue callbacks";
    return NULL;
}

static HRESULT osvgpu_d3d12_queue_refused(const char *reason, HRESULT status)
{
    OSVGPU_D3D12_TRACE(reason, status);
    (void)reason;
    return status;
}

static SIZE_T APIENTRY osvgpu_d3d12_queue_size(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATECOMMANDQUEUE_0050 *args)
{
    (void)device;
    (void)args;
    return sizeof(struct osvgpu_d3d12_queue);
}

/* Each refusal has its own trace line, and its kind shows in the result
 * (card #29): E_INVALIDARG for arguments no queue can have, DXGI_ERROR_UNSUPPORTED
 * for a queue this driver does not make, E_NOTIMPL for a callback the runtime
 * did not give, and otherwise the failing callback's own result, E_OUTOFMEMORY
 * for this process's memory, E_UNEXPECTED for an answer that cannot be used or
 * HRESULT_FROM_WIN32(ERROR_TIMEOUT) for paging that did not finish. */
static HRESULT APIENTRY osvgpu_d3d12_create_queue(D3D12DDI_HDEVICE device_handle,
    const D3D12DDIARG_CREATECOMMANDQUEUE_0050 *args, D3D12DDI_HCOMMANDQUEUE handle,
    D3D12DDI_HRTCOMMANDQUEUE runtime)
{
    struct osvgpu_d3d12_device *device = osvgpu_d3d12_device_from(device_handle);
    struct osvgpu_d3d12_queue *queue = handle.pDrvPrivate;
    if (!args || !queue)
        return osvgpu_d3d12_queue_refused("D3D12 queue refused: no arguments or storage",
            E_INVALIDARG);
    memset(queue, 0, sizeof(*queue));
    OSVGPU_D3D12_TRACE("D3D12 CreateCommandQueue flags", args->QueueFlags);
    OSVGPU_D3D12_TRACE("D3D12 CreateCommandQueue node mask", args->NodeMask);
    if (!device)
        return osvgpu_d3d12_queue_refused("D3D12 queue refused: not our device", E_INVALIDARG);
    if (args->NodeMask > 1)
        return osvgpu_d3d12_queue_refused("D3D12 queue refused: node mask", E_INVALIDARG);
    if (!osvgpu_d3d12_queue_kind(args->QueueFlags))
        return osvgpu_d3d12_queue_refused("D3D12 queue refused: queue flags",
            DXGI_ERROR_UNSUPPORTED);
    if (args->QueueCreationFlags)
        return osvgpu_d3d12_queue_refused("D3D12 queue refused: creation flags",
            DXGI_ERROR_UNSUPPORTED);
    if (args->SchedulingGroup.pDrvPrivate)
        return osvgpu_d3d12_queue_refused("D3D12 queue refused: scheduling group",
            DXGI_ERROR_UNSUPPORTED);
    BOOL kernel_paging = FALSE;
    const char *missing = osvgpu_d3d12_missing_callback(device, &kernel_paging);
    if (missing)
        return osvgpu_d3d12_queue_refused(missing, E_NOTIMPL);
    queue->magic = OSVGPU_D3D12_QUEUE_MAGIC;
    queue->device = device;
    queue->runtime = runtime;
    queue->queue_class = osvgpu_d3d12_queue_class(args->QueueFlags);
    queue->kernel_paging = kernel_paging;
    InitializeSRWLock(&queue->lock);
    if (!osvgpu_d3d12_build_queue(queue)) {
        const HRESULT failure = queue->failure;
        osvgpu_d3d12_close_queue(queue);
        return osvgpu_d3d12_queue_refused("D3D12 queue refused: not made", failure);
    }
    osvgpu_d3d12_bind_copy(queue);
    return S_OK;
}

static void APIENTRY osvgpu_d3d12_destroy_queue(D3D12DDI_HDEVICE device,
    D3D12DDI_HCOMMANDQUEUE handle)
{
    (void)device;
    struct osvgpu_d3d12_queue *queue = osvgpu_d3d12_queue_from(handle);
    if (queue)
        osvgpu_d3d12_close_queue(queue);
}

/* A free slot for the next submission, looking round from the one after the
 * last: one that is released, else the first of a new buffer, else the oldest
 * once it is released. Slots are counted across the buffers. */
static BOOL osvgpu_d3d12_take_slot(struct osvgpu_d3d12_queue *queue, UINT *slot_out)
{
    const UINT32 progress = osvgpu_d3d12_progress(queue);
    const UINT slots = queue->buffer_count * OSVGPU_D3D12_SLOTS;
    UINT found = slots, oldest = slots;
    UINT32 oldest_age = 0, oldest_number = 0;
    for (UINT k = 0; k < slots; ++k) {
        const UINT at = (queue->next + k) % slots;
        struct osvgpu_d3d12_buffer *buffer = &queue->buffers[at / OSVGPU_D3D12_SLOTS];
        const UINT slot = at % OSVGPU_D3D12_SLOTS;
        /* Every released slot is marked free now: a number left behind for
         * half the 32-bit range would look unreleased again. */
        if (buffer->taken[slot] && (INT32)(progress - buffer->used[slot]) >= 0)
            buffer->taken[slot] = FALSE;
        if (!buffer->taken[slot]) {
            if (found == slots)
                found = at;
            continue;
        }
        /* How far behind the last submission; right across a wrap. */
        const UINT32 age = queue->submitted - buffer->used[slot];
        if (oldest == slots || age > oldest_age) {
            oldest = at;
            oldest_age = age;
            oldest_number = buffer->used[slot];
        }
    }
    if (found != slots) {
        *slot_out = found;
        return TRUE;
    }
    if (queue->buffer_count < OSVGPU_D3D12_BUFFERS) {
        struct osvgpu_d3d12_buffer *buffer = &queue->buffers[queue->buffer_count];
        if (osvgpu_d3d12_make_buffer(queue, buffer)) {
            ++queue->buffer_count;
            *slot_out = slots;
            return TRUE;
        }
        (void)osvgpu_d3d12_free_buffer(queue->device, buffer);
    }
    if (!osvgpu_d3d12_released(queue, oldest_number, osvgpu_d3d12_wait_ms))
        return FALSE;
    *slot_out = oldest;
    return TRUE;
}

/* One submission: a list's words, then the release of the submission's number.
 * The caller holds the queue's lock. */
static HRESULT osvgpu_d3d12_submit(struct osvgpu_d3d12_queue *queue, const struct osvgpu_d3d12_list *list,
    const UINT32 *words, UINT count, const struct osvgpu_d3d12_dispatch_record *dispatch, UINT dispatch_count)
{
    const UINT32 number = queue->submitted + 1u;
    UINT at;
    if (!osvgpu_d3d12_take_slot(queue, &at))
        return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    struct osvgpu_d3d12_buffer *buffer = &queue->buffers[at / OSVGPU_D3D12_SLOTS];
    const UINT slot = at % OSVGPU_D3D12_SLOTS;
    const UINT offset = slot * OSVGPU_D3D12_SLOT_BYTES;
    UINT32 *to = (UINT32 *)(buffer->memory + offset);
    if ((count + OSVGPU_HOST_SEMA_DWORDS) * sizeof(*to) >
        OSVGPU_D3D12_SLOT_BYTES - dispatch_count * OSVGPU_D3D12_DISPATCH_BYTES) return E_OUTOFMEMORY;
    memcpy(to, words, (SIZE_T)count * sizeof(*to));
    /* The queue retires this slot at its completion fence. A replay receives
     * independent GPU-writable QMD and CB0 storage, even across queues. */
    _Static_assert(sizeof(struct osvgpu_wddm_compute_control) <= 512, "dispatch control slot");
    for (UINT i = 0; i < dispatch_count; ++i) {
        const struct osvgpu_d3d12_dispatch_record *record = &dispatch[i];
        UINT tail = OSVGPU_D3D12_SLOT_BYTES - (i+1)*OSVGPU_D3D12_DISPATCH_BYTES;
        struct osvgpu_wddm_compute_range control = {buffer->address + offset + tail, 512};
        struct osvgpu_wddm_compute_launch launch;
        struct osvgpu_wddm_compute_range code = record->code;
#if OSVGPU_INTERNAL_D3D12_COMPUTE_STATE
        /* The queue fence protects this copy of the shader and its control data. */
        _Static_assert(sizeof(osvgpu_compute_store_fixture) <= OSVGPU_D3D12_DISPATCH_BYTES - 512u,
            "store shader fits in the dispatch slot");
        code = (struct osvgpu_wddm_compute_range){control.va + 512u, sizeof(osvgpu_compute_store_fixture)};
        osvgpu_wddm_emit_static_store((BYTE *)to + tail + 512u, record->value, record->packet.storage_offset);
#endif
        if (osvgpu_wddm_build_compute_launch(&record->packet, code, record->storage,
                control, 1, &launch) || launch.push_dwords != 6) return E_INVALIDARG;
#if OSVGPU_INTERNAL_D3D12_COMPUTE_STATE
        osvgpu_qmd_set_bits(launch.control.qmd, 189, 3, 7);
#endif
        memcpy((BYTE *)to + tail, &launch.control, sizeof(launch.control));
        memcpy(to + record->word, launch.push, launch.push_dwords * sizeof(*to));
        osvgpu_d3d12_encode_release(to + record->word + 6, control.va + 508, 1);
    }
    osvgpu_d3d12_encode_release(to + count,
        queue->buffers[0].address + OSVGPU_D3D12_PROGRESS_OFFSET, number);
    MemoryBarrier();
    D3DDDICB_SUBMITCOMMAND submit = {
        .Commands = buffer->address + offset,
        .CommandLength = (count + OSVGPU_HOST_SEMA_DWORDS) * sizeof(UINT32),
        .BroadcastContextCount = 1,
    };
    submit.BroadcastContext[0] = queue->context;
    const HRESULT status = queue->device->kernel->pfnSubmitCommandCb(
        queue->device->runtime_device, &submit);
    OSVGPU_D3D12_TRACE("D3D12 queue kernel SubmitCommandCb", status);
    if (FAILED(status))
        return status;
    if (list->snapshots) InterlockedIncrement(&list->snapshots->refs);
    osvgpu_d3d12_drop_constants(buffer->constants[slot]);
    buffer->constants[slot] = list->snapshots;
    buffer->taken[slot] = TRUE;
    buffer->used[slot] = number;
    queue->next = at + 1u;
    queue->submitted = number;
    return status;
}

static void APIENTRY osvgpu_d3d12_execute_command_lists(D3D12DDI_HCOMMANDQUEUE handle,
    UINT count, const D3D12DDI_HCOMMANDLIST *lists)
{
    struct osvgpu_d3d12_queue *queue = osvgpu_d3d12_queue_from(handle);
    HRESULT status = E_INVALIDARG;
    if (queue) {
        struct osvgpu_d3d12_device *device = queue->device;
        status = count && !lists ? E_INVALIDARG : S_OK;
        AcquireSRWLockExclusive(&queue->lock);
        for (UINT i = 0; SUCCEEDED(status) && i < count; ++i) {
            if (InterlockedCompareExchange(&device->removed, 0, 0)) {
                status = D3DDDIERR_DEVICEREMOVED;
                break;
            }
            const struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(lists[i]);
            /* A skipped list would let its following fence report completion. */
            if (!list || !list->executable || list->device != device ||
                list->queue_class != queue->queue_class) { status = E_INVALIDARG; break; }
            for (const struct osvgpu_d3d12_chunk *c = list->chunks; c && SUCCEEDED(status); c = c->next)
                status = osvgpu_d3d12_submit(queue, list, c->words, c->count, c->dispatch, c->dispatch_count);
            if (SUCCEEDED(status))
                status = osvgpu_d3d12_submit(queue, list, list->words, list->count, list->dispatch, list->dispatch_count);
        }
        ReleaseSRWLockExclusive(&queue->lock);
        if (FAILED(status))
            osvgpu_d3d12_remove_device(device, status);
    }
#if OSVGPU_D3D12_TRACE_ENABLED
    char label[64];
    snprintf(label, sizeof(label), "D3D12 queue Execute count=%u", count);
    OSVGPU_D3D12_TRACE(label, status);
#endif
}

/* The runtime executes monitored fence operations on the queue context.
 * Return the adapter mask without changing the fence value or its storage. */
static void osvgpu_d3d12_fence_operation(const char *label, D3D12DDI_HCOMMANDQUEUE handle,
    D3D12DDIARG_FENCE_OPERATION *operation)
{
    (void)label;
    const struct osvgpu_d3d12_queue *queue = osvgpu_d3d12_queue_from(handle);
    if (!operation || !queue || !queue->context ||
        InterlockedCompareExchange(&queue->device->removed, 0, 0)) {
        if (operation)
            operation->PhysicalAdapterMask = 0;
        OSVGPU_D3D12_TRACE(label, E_INVALIDARG);
        return;
    }
    operation->PhysicalAdapterMask = 1;
    OSVGPU_D3D12_TRACE(label, S_OK);
}

static void APIENTRY osvgpu_d3d12_signal_fence(D3D12DDI_HCOMMANDQUEUE queue,
    D3D12DDIARG_FENCE_OPERATION *operation)
{
    osvgpu_d3d12_fence_operation("D3D12 queue Signal", queue, operation);
}

static void APIENTRY osvgpu_d3d12_wait_for_fence(D3D12DDI_HCOMMANDQUEUE queue,
    D3D12DDIARG_FENCE_OPERATION *operation)
{
    osvgpu_d3d12_fence_operation("D3D12 queue Wait", queue, operation);
}

static SIZE_T APIENTRY osvgpu_d3d12_pool_size(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATE_COMMAND_POOL_0040 *args)
{
    (void)device;
    (void)args;
    return sizeof(struct osvgpu_d3d12_pool);
}

static HRESULT APIENTRY osvgpu_d3d12_create_pool(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATE_COMMAND_POOL_0040 *args, D3D12DDI_HCOMMANDPOOL_0040 pool)
{
    (void)device;
    (void)args;
    (void)pool;
    return S_OK;
}

static void APIENTRY osvgpu_d3d12_destroy_pool(D3D12DDI_HDEVICE device,
    D3D12DDI_HCOMMANDPOOL_0040 pool)
{
    (void)device;
    (void)pool;
}

static void APIENTRY osvgpu_d3d12_reset_pool(D3D12DDI_HDEVICE device,
    D3D12DDI_HCOMMANDPOOL_0040 pool)
{
    (void)device;
    (void)pool;
}

static SIZE_T APIENTRY osvgpu_d3d12_recorder_size(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 *args)
{
    (void)device;
    (void)args;
    return sizeof(struct osvgpu_d3d12_recorder);
}

static HRESULT APIENTRY osvgpu_d3d12_create_recorder(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 *args,
    D3D12DDI_HCOMMANDRECORDER_0040 recorder)
{
    (void)device;
    (void)args;
    (void)recorder;
    return S_OK;
}

static void APIENTRY osvgpu_d3d12_destroy_recorder(D3D12DDI_HDEVICE device,
    D3D12DDI_HCOMMANDRECORDER_0040 recorder)
{
    (void)device;
    (void)recorder;
}

static void APIENTRY osvgpu_d3d12_set_recorder_pool(D3D12DDI_HDEVICE device,
    D3D12DDI_HCOMMANDRECORDER_0040 recorder, D3D12DDI_HCOMMANDPOOL_0040 pool)
{
    (void)device;
    (void)recorder;
    (void)pool;
}

static void osvgpu_d3d12_fail_list(struct osvgpu_d3d12_list *list, HRESULT status)
{
    list->executable = FALSE;
    if (FAILED(list->recording_error))
        return;
    list->recording_error = status;
    list->device->core->pfnSetCommandListErrorCb(list->runtime, status);
}

static SIZE_T APIENTRY osvgpu_d3d12_list_size(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATE_COMMAND_LIST_0040 *args)
{
    (void)device;
    (void)args;
    return sizeof(struct osvgpu_d3d12_list);
}

/* DIRECT is the non-bundle DDI list type. QueueFlags distinguish the API
 * direct, compute and copy lists. */
static HRESULT APIENTRY osvgpu_d3d12_create_list(D3D12DDI_HDEVICE device_handle,
    const D3D12DDIARG_CREATE_COMMAND_LIST_0040 *args, D3D12DDI_HCOMMANDLIST handle,
    D3D12DDI_HRTCOMMANDLIST runtime)
{
    struct osvgpu_d3d12_device *device = osvgpu_d3d12_device_from(device_handle);
    struct osvgpu_d3d12_list *list = handle.pDrvPrivate;
    if (!args || !list || !device || args->NodeMask > 1)
        return E_INVALIDARG;
    memset(list, 0, sizeof(*list));
    if (args->Type != D3D12DDI_COMMAND_LIST_TYPE_DIRECT ||
        !osvgpu_d3d12_queue_kind(args->QueueFlags) || !device->core ||
        !device->core->pfnSetCommandListErrorCb ||
        !device->core->pfnSetCommandListDDITableCb)
        return E_NOTIMPL;
    const D3D12DDI_HRTTABLE table = osvgpu_d3d12_list_table(device->adapter);
    if (!table.handle) {
        OSVGPU_D3D12_TRACE("D3D12 list missing dispatch table", E_UNEXPECTED);
        return E_UNEXPECTED;
    }
    list->magic = OSVGPU_D3D12_LIST_MAGIC;
    list->recording = TRUE;
    list->device = device;
    list->runtime = runtime;
    list->queue_class = osvgpu_d3d12_queue_class(args->QueueFlags);
    device->core->pfnSetCommandListDDITableCb(runtime, table);
#if OSVGPU_D3D12_TRACE_ENABLED
    char label[72];
    snprintf(label, sizeof(label), "D3D12 list dispatch table selected handle=%p",
        (void *)table.handle);
    OSVGPU_D3D12_TRACE(label, S_OK);
#endif
    return S_OK;
}

static BOOL osvgpu_d3d12_seal_chunk(struct osvgpu_d3d12_list *list)
{
    if (list->count + list->dispatch_count * OSVGPU_D3D12_DISPATCH_DWORDS > OSVGPU_D3D12_LIST_DWORDS) return FALSE;
    SIZE_T bytes = list->count * sizeof(UINT32);
    struct osvgpu_d3d12_chunk *c = HeapAlloc(GetProcessHeap(), 0, sizeof(*c) + bytes);
    if (!c) return FALSE;
    c->next = NULL;
    c->count = list->count;
    c->dispatch_count = list->dispatch_count;
    memcpy(c->words, list->words, bytes);
    memcpy(c->dispatch, list->dispatch, c->dispatch_count * sizeof(*c->dispatch));
    if (list->last_chunk) list->last_chunk->next = c;
    else list->chunks = c;
    list->last_chunk = c;
    list->count = list->dispatch_count = 0;
    return TRUE;
}

static void osvgpu_d3d12_discard_chunks(struct osvgpu_d3d12_list *list)
{
    while (list->chunks) {
        struct osvgpu_d3d12_chunk *c = list->chunks;
        list->chunks = c->next;
        HeapFree(GetProcessHeap(), 0, c);
    }
    list->last_chunk = NULL;
    osvgpu_d3d12_drop_constants(list->snapshots);
    list->snapshots = NULL;
}

static void APIENTRY osvgpu_d3d12_destroy_list(D3D12DDI_HDEVICE device,
    D3D12DDI_HCOMMANDLIST handle)
{
    (void)device;
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(handle);
    if (list) {
        osvgpu_d3d12_discard_chunks(list);
        list->magic = 0;
    }
}

static void APIENTRY osvgpu_d3d12_reset_list(D3D12DDI_HCOMMANDLIST handle,
    const D3D12DDIARG_RESETCOMMANDLIST_0040 *args)
{
    (void)args;
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(handle);
    if (!list)
        return;
    list->recording = TRUE;
    list->executable = FALSE;
    osvgpu_d3d12_discard_chunks(list);
    memset(list->graphics_constants, 0, sizeof(list->graphics_constants));
    list->recording_error = S_OK;
    list->unsupported_offset = 0;
    list->predication = FALSE;
    list->protected_session = FALSE;
    list->pipeline = (D3D12DDI_HPIPELINESTATE){0};
    list->graphics_root = list->compute_root = (D3D12DDI_HROOTSIGNATURE){0};
    list->dispatch_count = 0;
    memset(list->compute_address, 0, sizeof(list->compute_address));
    list->render_target = list->second_target = list->depth_target = (D3D12DDI_HRESOURCE){0};
    list->index = (D3D12DDI_INDEX_BUFFER_VIEW){0};
    memset(list->heaps, 0, sizeof(list->heaps));
    memset(list->tables, 0, sizeof(list->tables));
    memset(list->cbvs, 0, sizeof(list->cbvs));
    list->scissor_count = list->viewport_count = 0;
    memset(list->vertices, 0, sizeof(list->vertices));
    list->topology = 0;
    list->count = 0;
    OSVGPU_D3D12_TRACE("D3D12 list Reset", S_OK);
}

static void APIENTRY osvgpu_d3d12_close_list(D3D12DDI_HCOMMANDLIST handle)
{
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(handle);
    if (!list) {
        OSVGPU_D3D12_TRACE("D3D12 list Close", E_INVALIDARG);
        return;
    }
    if (list->recording && list->count + list->dispatch_count * OSVGPU_D3D12_DISPATCH_DWORDS > OSVGPU_D3D12_LIST_DWORDS)
        osvgpu_d3d12_fail_list(list, E_OUTOFMEMORY);
    const HRESULT status = list->recording ? list->recording_error : E_INVALIDARG;
    if (!list->recording)
        osvgpu_d3d12_fail_list(list, status);
    list->recording = FALSE;
    list->executable = SUCCEEDED(status);
#if OSVGPU_D3D12_TRACE_ENABLED
    char label[80] = "D3D12 list Close";
    if (list->unsupported_offset)
        snprintf(label, sizeof(label), "D3D12 list Close first unsupported offset=0x%zx",
            list->unsupported_offset);
    OSVGPU_D3D12_TRACE(label, status);
#endif
}

static void osvgpu_d3d12_unsupported_command(D3D12DDI_HCOMMANDLIST handle, SIZE_T offset)
{
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(handle);
    if (list && SUCCEEDED(list->recording_error)) {
        list->unsupported_offset = offset;
        osvgpu_d3d12_fail_list(list, E_NOTIMPL);
    }
}

/* Every mode is recorded as the strongest one: the release waits for the work
 * before it. Nothing is recorded unless every parameter is usable. */
static void APIENTRY osvgpu_d3d12_write_buffer_immediate(D3D12DDI_HCOMMANDLIST handle,
    UINT count, const D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 *params,
    const D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 *modes)
{
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(handle);
    if (!list || FAILED(list->recording_error))
        return;
    if (!list->recording || (count && !params)) {
        osvgpu_d3d12_fail_list(list, E_INVALIDARG);
        return;
    }
    if (count && list->protected_session) {
        osvgpu_d3d12_unsupported_command(handle,
            offsetof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0062, pfnWriteBufferImmediate));
        return;
    }
    if (count > (OSVGPU_D3D12_LIST_DWORDS - list->count) / OSVGPU_HOST_SEMA_DWORDS) {
        osvgpu_d3d12_fail_list(list, E_NOTIMPL);
        return;
    }
    for (UINT i = 0; i < count; ++i)
        if (!params[i].Dst || params[i].Dst % sizeof(UINT32) ||
            params[i].Dst >= OSVGPU_GPFIFO_GPU_VA_LIMIT ||
            (modes && (UINT)modes[i] > D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT)) {
            osvgpu_d3d12_fail_list(list, E_INVALIDARG);
            return;
        }
    for (UINT i = 0; i < count; ++i) {
        osvgpu_d3d12_encode_release(list->words + list->count, params[i].Dst,
            params[i].Value);
        list->count += OSVGPU_HOST_SEMA_DWORDS;
    }
}

#define OSVGPU_D3D12_GRAPHICS_PSO UINT64_C(0x4f5356504750534f)
#define OSVGPU_D3D12_COMPUTE_PSO  UINT64_C(0x4f5356504350534f)
#define OSVGPU_D3D12_ROOT_TAG     UINT64_C(0x4f535650524f4f54)

#if OSVGPU_D3D12_TRACE_ENABLED
static UINT64 osvgpu_d3d12_private_tag(const void *storage)
{
    UINT64 tag = 0;
    if (storage)
        memcpy(&tag, storage, sizeof(tag));
    return tag;
}

static const char *osvgpu_d3d12_pipeline_kind(UINT64 tag)
{
    switch (tag) {
    case OSVGPU_D3D12_GRAPHICS_PSO: return "graphics";
    case OSVGPU_D3D12_COMPUTE_PSO: return "compute";
    default: return "unknown";
    }
}
#endif

/* These calls do not emit commands. The two bits below keep supported
 * memory operations from running under unsupported execution state. */
static void APIENTRY osvgpu_d3d12_list_SetPredication(D3D12DDI_HCOMMANDLIST handle,
    D3D12DDI_HRESOURCE resource, UINT64 offset,
    D3D12DDI_PREDICATION_OP op)
{
    (void)offset;
    (void)op;
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(handle);
    if (list)
        list->predication = resource.pDrvPrivate != NULL;
    OSVGPU_D3D12_TRACE("D3D12 list SetPredication", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_SetProtectedResourceSession(D3D12DDI_HCOMMANDLIST handle,
    D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session)
{
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(handle);
    if (list)
        list->protected_session = session.pDrvPrivate != NULL;
    OSVGPU_D3D12_TRACE("D3D12 list SetProtectedResourceSession", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_SetPipelineState(D3D12DDI_HCOMMANDLIST list,
    D3D12DDI_HPIPELINESTATE pipeline)
{
    struct osvgpu_d3d12_list *state = osvgpu_d3d12_list_from(list);
    if (state && state->recording)
        state->pipeline = pipeline;
#if OSVGPU_D3D12_TRACE_ENABLED
    char label[70];
    snprintf(label, sizeof(label), "D3D12 list SetPipelineState handle=%p", pipeline.pDrvPrivate);
    OSVGPU_D3D12_TRACE(label, S_OK);
#endif
}

/* The remaining setters have no consumer in the implemented command set. */
static void APIENTRY osvgpu_d3d12_list_IaSetTopology(D3D12DDI_HCOMMANDLIST list,
    D3D12DDI_PRIMITIVE_TOPOLOGY topology)
{
    struct osvgpu_d3d12_list *state = osvgpu_d3d12_list_from(list);
    if (state && state->recording)
        state->topology = topology;
    OSVGPU_D3D12_TRACE("D3D12 list IaSetTopology", S_OK);
}

static void APIENTRY osvgpu_d3d12_set_vertices(D3D12DDI_HCOMMANDLIST handle, UINT start,
    UINT count, const D3D12DDI_VERTEX_BUFFER_VIEW *views)
{
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(handle);
    if (!list || !list->recording) return;
    if (start > 32 || count > 32 - start) {
        osvgpu_d3d12_fail_list(list, E_INVALIDARG);
        return;
    }
    if (views)
        memcpy(list->vertices + start, views, count * sizeof(*views));
    else
        memset(list->vertices + start, 0, count * sizeof(*views));
}

static void APIENTRY osvgpu_d3d12_list_RsSetViewports(D3D12DDI_HCOMMANDLIST list,
    UINT Count, const D3D12DDI_VIEWPORT *value)
{
    struct osvgpu_d3d12_list *state = osvgpu_d3d12_list_from(list);
    if (!state || !state->recording) return;
    if (Count > 16 || (Count && !value)) {
        osvgpu_d3d12_fail_list(state, E_INVALIDARG);
        return;
    }
    if (Count) memcpy(state->viewports, value, Count * sizeof(*value));
    state->viewport_count = Count;
    OSVGPU_D3D12_TRACE("D3D12 list RsSetViewports", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_RsSetScissorRects(D3D12DDI_HCOMMANDLIST list,
    UINT Count, const D3D12DDI_RECT *value)
{
    struct osvgpu_d3d12_list *state = osvgpu_d3d12_list_from(list);
    if (!state || !state->recording) return;
    if (Count > 16 || (Count && !value)) {
        osvgpu_d3d12_fail_list(state, E_INVALIDARG);
        return;
    }
    if (Count) memcpy(state->scissors, value, Count * sizeof(*value));
    state->scissor_count = Count;
    OSVGPU_D3D12_TRACE("D3D12 list RsSetScissorRects", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_OmSetBlendFactor(D3D12DDI_HCOMMANDLIST list,
    const FLOAT *factor)
{
    (void)list;
    (void)factor;
    OSVGPU_D3D12_TRACE("D3D12 list OmSetBlendFactor", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_OmSetStencilRef(D3D12DDI_HCOMMANDLIST list,
    UINT ref)
{
    (void)list;
    (void)ref;
    OSVGPU_D3D12_TRACE("D3D12 list OmSetStencilRef", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_SetDescriptorHeaps(D3D12DDI_HCOMMANDLIST list,
    UINT NumDescriptorHeaps, D3D12DDI_HDESCRIPTORHEAP *value)
{
    struct osvgpu_d3d12_list *state = osvgpu_d3d12_list_from(list);
    if (!state || !state->recording) return;
    if (NumDescriptorHeaps > 2 || (NumDescriptorHeaps && !value)) {
        osvgpu_d3d12_fail_list(state, E_INVALIDARG);
        return;
    }
    D3D12DDI_HDESCRIPTORHEAP heaps[2] = {0};
    if (NumDescriptorHeaps) memcpy(heaps, value, NumDescriptorHeaps * sizeof(*value));
    if (memcmp(heaps, state->heaps, sizeof(heaps))) {
        memset(state->tables, 0, sizeof(state->tables));
        memcpy(state->heaps, heaps, sizeof(heaps));
    }
    OSVGPU_D3D12_TRACE("D3D12 list SetDescriptorHeaps", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_SetComputeRootSignature(D3D12DDI_HCOMMANDLIST list,
    D3D12DDI_HROOTSIGNATURE value)
{
    struct osvgpu_d3d12_list *state = osvgpu_d3d12_list_from(list);
    if (state && state->recording && state->compute_root.pDrvPrivate != value.pDrvPrivate) {
        state->compute_root = value;
        memset(state->compute_address, 0, sizeof(state->compute_address));
    }
    OSVGPU_D3D12_TRACE("D3D12 list SetComputeRootSignature", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_SetGraphicsRootSignature(D3D12DDI_HCOMMANDLIST list,
    D3D12DDI_HROOTSIGNATURE value)
{
    struct osvgpu_d3d12_list *state = osvgpu_d3d12_list_from(list);
    if (state && state->recording && state->graphics_root.pDrvPrivate != value.pDrvPrivate) {
        memset(state->tables, 0, sizeof(state->tables));
        memset(state->graphics_constants, 0, sizeof(state->graphics_constants));
        memset(state->cbvs, 0, sizeof(state->cbvs));
        state->graphics_root = value;
    }
    OSVGPU_D3D12_TRACE("D3D12 list SetGraphicsRootSignature", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_SetComputeRootDescriptorTable(D3D12DDI_HCOMMANDLIST list,
    UINT RootParameterIndex, D3D12DDI_GPU_DESCRIPTOR_HANDLE BaseDescriptor)
{
    (void)list;
    (void)RootParameterIndex;
    (void)BaseDescriptor;
    OSVGPU_D3D12_TRACE("D3D12 list SetComputeRootDescriptorTable", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_SetGraphicsRootDescriptorTable(D3D12DDI_HCOMMANDLIST list,
    UINT RootParameterIndex, D3D12DDI_GPU_DESCRIPTOR_HANDLE BaseDescriptor)
{
    struct osvgpu_d3d12_list *state = osvgpu_d3d12_list_from(list);
    if (!state || !state->recording) return;
    if (RootParameterIndex < 64) state->tables[RootParameterIndex] = BaseDescriptor;
    OSVGPU_D3D12_TRACE("D3D12 list SetGraphicsRootDescriptorTable", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_SetComputeRoot32BitConstant(D3D12DDI_HCOMMANDLIST list,
    UINT RootParameterIndex, UINT SrcData,
    UINT DestOffsetIn32BitValues)
{
    (void)list;
    (void)RootParameterIndex;
    (void)SrcData;
    (void)DestOffsetIn32BitValues;
    OSVGPU_D3D12_TRACE("D3D12 list SetComputeRoot32BitConstant", S_OK);
}

static void osvgpu_d3d12_write_constants(D3D12DDI_HCOMMANDLIST handle, UINT index,
    UINT count, const void *values, UINT offset)
{
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(handle);
    if (!list || !list->recording || !count) return;
    if (!values || index >= 64 || offset >= 64 || count > 64 - offset) {
        osvgpu_d3d12_fail_list(list, E_INVALIDARG);
        return;
    }
    memcpy(list->graphics_constants[index] + offset, values, count * sizeof(UINT));
}

static void APIENTRY osvgpu_d3d12_list_SetGraphicsRoot32BitConstant(D3D12DDI_HCOMMANDLIST list,
    UINT RootParameterIndex, UINT SrcData,
    UINT DestOffsetIn32BitValues)
{
    osvgpu_d3d12_write_constants(list, RootParameterIndex, 1, &SrcData, DestOffsetIn32BitValues);
}

static void APIENTRY osvgpu_d3d12_list_SetComputeRoot32BitConstants(D3D12DDI_HCOMMANDLIST list,
    UINT RootParameterIndex, UINT Num32BitValuesToSet,
    const void *pSrcData, UINT DestOffsetIn32BitValues)
{
    (void)list;
    (void)RootParameterIndex;
    (void)Num32BitValuesToSet;
    (void)pSrcData;
    (void)DestOffsetIn32BitValues;
    OSVGPU_D3D12_TRACE("D3D12 list SetComputeRoot32BitConstants", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_SetGraphicsRoot32BitConstants(D3D12DDI_HCOMMANDLIST list,
    UINT RootParameterIndex, UINT Num32BitValuesToSet,
    const void *pSrcData, UINT DestOffsetIn32BitValues)
{
    osvgpu_d3d12_write_constants(list, RootParameterIndex, Num32BitValuesToSet, pSrcData, DestOffsetIn32BitValues);
}

#if OSVGPU_INTERNAL_D3D12_COMPUTE_STATE
static void osvgpu_d3d12_set_compute_address(D3D12DDI_HCOMMANDLIST handle, UINT index,
    D3D12DDI_GPU_VIRTUAL_ADDRESS address, D3D12DDI_ROOT_PARAMETER_TYPE type, UINT alignment)
{
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(handle);
    if (!list || !list->recording || FAILED(list->recording_error)) return;
    const struct osvgpu_d3d12_root *root = list->compute_root.pDrvPrivate;
    if (root && root->tag == OSVGPU_D3D12_ROOT_TAG && index < ARRAYSIZE(list->compute_address) &&
        index < root->desc.NumParameters && root->desc.pRootParameters[index].ParameterType == type)
        list->compute_address[index] = (address & (alignment - 1)) ? 0 : address;
}
#endif

static void APIENTRY osvgpu_d3d12_list_SetComputeRootConstantBufferView(D3D12DDI_HCOMMANDLIST list,
    UINT RootParameterIndex, D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation)
{
#if OSVGPU_INTERNAL_D3D12_COMPUTE_STATE
    osvgpu_d3d12_set_compute_address(list, RootParameterIndex, BufferLocation, D3D12DDI_ROOT_PARAMETER_TYPE_CBV, 256);
#else
    (void)list;
    (void)RootParameterIndex;
    (void)BufferLocation;
#endif
    OSVGPU_D3D12_TRACE("D3D12 list SetComputeRootConstantBufferView", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_SetGraphicsRootConstantBufferView(D3D12DDI_HCOMMANDLIST list,
    UINT RootParameterIndex, D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation)
{
    struct osvgpu_d3d12_list *state = osvgpu_d3d12_list_from(list);
    if (!state || !state->recording) return;
    if (RootParameterIndex < 64) state->cbvs[RootParameterIndex] = BufferLocation;
    OSVGPU_D3D12_TRACE("D3D12 list SetGraphicsRootConstantBufferView", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_SetComputeRootShaderResourceView(D3D12DDI_HCOMMANDLIST list,
    UINT RootParameterIndex, D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation)
{
#if OSVGPU_INTERNAL_D3D12_COMPUTE_STATE
    osvgpu_d3d12_set_compute_address(list, RootParameterIndex, BufferLocation, D3D12DDI_ROOT_PARAMETER_TYPE_SRV, 4);
#else
    (void)list;
    (void)RootParameterIndex;
    (void)BufferLocation;
#endif
    OSVGPU_D3D12_TRACE("D3D12 list SetComputeRootShaderResourceView", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_SetGraphicsRootShaderResourceView(D3D12DDI_HCOMMANDLIST list,
    UINT RootParameterIndex, D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation)
{
    (void)list;
    (void)RootParameterIndex;
    (void)BufferLocation;
    OSVGPU_D3D12_TRACE("D3D12 list SetGraphicsRootShaderResourceView", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_SetComputeRootUnorderedAccessView(D3D12DDI_HCOMMANDLIST list,
    UINT RootParameterIndex, D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation)
{
#if OSVGPU_INTERNAL_D3D12_COMPUTE_STATE
    osvgpu_d3d12_set_compute_address(list, RootParameterIndex, BufferLocation, D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 4);
#else
    struct osvgpu_d3d12_list *state = osvgpu_d3d12_list_from(list);
    if (state && state->recording && RootParameterIndex < 64)
        state->compute_address[RootParameterIndex] = BufferLocation;
#endif
    OSVGPU_D3D12_TRACE("D3D12 list SetComputeRootUnorderedAccessView", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_SetGraphicsRootUnorderedAccessView(D3D12DDI_HCOMMANDLIST list,
    UINT RootParameterIndex, D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation)
{
    (void)list;
    (void)RootParameterIndex;
    (void)BufferLocation;
    OSVGPU_D3D12_TRACE("D3D12 list SetGraphicsRootUnorderedAccessView", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_IASetIndexBuffer(D3D12DDI_HCOMMANDLIST list,
    const D3D12DDI_INDEX_BUFFER_VIEW *pDesc)
{
    struct osvgpu_d3d12_list *state = osvgpu_d3d12_list_from(list);
    if (!state || !state->recording) return;
    state->index = pDesc ? *pDesc : (D3D12DDI_INDEX_BUFFER_VIEW){0};
    OSVGPU_D3D12_TRACE("D3D12 list IASetIndexBuffer", S_OK);
}



static void APIENTRY osvgpu_d3d12_list_SOSetTargets(D3D12DDI_HCOMMANDLIST list,
    UINT StartSlot, UINT NumViews,
    const D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW *pViews)
{
    (void)list;
    (void)StartSlot;
    (void)NumViews;
    (void)pViews;
    OSVGPU_D3D12_TRACE("D3D12 list SOSetTargets", S_OK);
}



static void APIENTRY osvgpu_d3d12_list_SetMarker(D3D12DDI_HCOMMANDLIST list,
    UINT64 marker)
{
    (void)list;
    (void)marker;
    OSVGPU_D3D12_TRACE("D3D12 list SetMarker", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_ClearRootArguments(D3D12DDI_HCOMMANDLIST list)
{
    struct osvgpu_d3d12_list *state = osvgpu_d3d12_list_from(list);
    if (!state || !state->recording) return;
    memset(state->tables, 0, sizeof(state->tables));
    memset(state->graphics_constants, 0, sizeof(state->graphics_constants));
    memset(state->cbvs, 0, sizeof(state->cbvs));
    memset(state->compute_address, 0, sizeof(state->compute_address));
    OSVGPU_D3D12_TRACE("D3D12 list ClearRootArguments", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_OMSetDepthBounds(D3D12DDI_HCOMMANDLIST list,
    FLOAT Min, FLOAT Max)
{
    (void)list;
    (void)Min;
    (void)Max;
    OSVGPU_D3D12_TRACE("D3D12 list OMSetDepthBounds", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_SetSamplePositions(D3D12DDI_HCOMMANDLIST list,
    UINT NumSamplesPerPixel, UINT NumPixels,
    __in_ecount(NumSamplesPerPixel*NumPixels) D3D12DDI_SAMPLE_POSITION *pSamplePositions)
{
    (void)list;
    (void)NumSamplesPerPixel;
    (void)NumPixels;
    (void)pSamplePositions;
    OSVGPU_D3D12_TRACE("D3D12 list SetSamplePositions", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_SetViewInstanceMask(D3D12DDI_HCOMMANDLIST list,
    UINT Mask)
{
    (void)list;
    (void)Mask;
    OSVGPU_D3D12_TRACE("D3D12 list SetViewInstanceMask", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_SetPipelineState1(D3D12DDI_HCOMMANDLIST list,
    D3D12DDI_HSTATEOBJECT_0054 state)
{
    (void)list;
    (void)state;
    OSVGPU_D3D12_TRACE("D3D12 list SetPipelineState1", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_RSSetShadingRate(D3D12DDI_HCOMMANDLIST list,
    D3D12DDI_SHADING_RATE_0062 ShadingRate, const D3D12DDI_SHADING_RATE_COMBINER_0062 *Combiners)
{
    (void)list;
    (void)ShadingRate;
    (void)Combiners;
    OSVGPU_D3D12_TRACE("D3D12 list RSSetShadingRate", S_OK);
}

static void APIENTRY osvgpu_d3d12_list_RSSetShadingRateImage(D3D12DDI_HCOMMANDLIST list,
    D3D12DDI_HRESOURCE hShadingRateImage)
{
    (void)list;
    (void)hShadingRateImage;
    OSVGPU_D3D12_TRACE("D3D12 list RSSetShadingRateImage", S_OK);
}

static void osvgpu_d3d12_fill_queue_slots(D3D12DDI_DEVICE_FUNCS_CORE_0062 *core)
{
    core->pfnCalcPrivateCommandQueueSize = osvgpu_d3d12_queue_size;
    core->pfnCreateCommandQueue = osvgpu_d3d12_create_queue;
    core->pfnDestroyCommandQueue = osvgpu_d3d12_destroy_queue;
    core->pfnCalcPrivateCommandPoolSize = osvgpu_d3d12_pool_size;
    core->pfnCreateCommandPool = osvgpu_d3d12_create_pool;
    core->pfnDestroyCommandPool = osvgpu_d3d12_destroy_pool;
    core->pfnResetCommandPool = osvgpu_d3d12_reset_pool;
    core->pfnCalcPrivateCommandRecorderSize = osvgpu_d3d12_recorder_size;
    core->pfnCreateCommandRecorder = osvgpu_d3d12_create_recorder;
    core->pfnDestroyCommandRecorder = osvgpu_d3d12_destroy_recorder;
    core->pfnCommandRecorderSetCommandPoolAsTarget = osvgpu_d3d12_set_recorder_pool;
    core->pfnCalcPrivateCommandListSize = osvgpu_d3d12_list_size;
    core->pfnCreateCommandList = osvgpu_d3d12_create_list;
    core->pfnDestroyCommandList = osvgpu_d3d12_destroy_list;
}

#include "osvgpu_umd_d3d12_copy.inc"

#if OSVGPU_INTERNAL_D3D12_LINEAR_RESOURCES
static HRESULT osvgpu_d3d12_aliasing_range(const struct osvgpu_d3d12_device *device,
    const D3D12DDI_RESOURCE_RANGED_BARRIER_0022 *alias);
#endif

static BOOL osvgpu_d3d12_barrier_state_valid(UINT state)
{
    const UINT write_states = D3D12DDI_RESOURCE_STATE_RENDER_TARGET |
        D3D12DDI_RESOURCE_STATE_UNORDERED_ACCESS | D3D12DDI_RESOURCE_STATE_DEPTH_WRITE |
        D3D12DDI_RESOURCE_STATE_STREAM_OUT | D3D12DDI_RESOURCE_STATE_COPY_DEST |
        D3D12DDI_RESOURCE_STATE_RESOLVE_DEST | D3D12DDI_RESOURCE_STATE_0020_VIDEO_DECODE_WRITE |
        D3D12DDI_RESOURCE_STATE_0020_VIDEO_PROCESS_WRITE | D3D12DDI_RESOURCE_STATE_0060_VIDEO_ENCODE_WRITE;
    const UINT read_states = D3D12DDI_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER |
        D3D12DDI_RESOURCE_STATE_INDEX_BUFFER | D3D12DDI_RESOURCE_STATE_DEPTH_READ |
        D3D12DDI_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12DDI_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
        D3D12DDI_RESOURCE_STATE_INDIRECT_ARGUMENT | D3D12DDI_RESOURCE_STATE_COPY_SOURCE |
        D3D12DDI_RESOURCE_STATE_RESOLVE_SOURCE | D3D12DDI_RESOURCE_STATE_0020_VIDEO_DECODE_READ |
        D3D12DDI_RESOURCE_STATE_0020_VIDEO_PROCESS_READ | D3D12DDI_RESOURCE_STATE_0060_VIDEO_ENCODE_READ |
        D3D12DDI_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE |
        D3D12DDI_RESOURCE_STATE_0062_SHADING_RATE_SOURCE;
    return !(state & ~(read_states | write_states)) &&
        (!(state & write_states) || !(state & (state - 1)));
}

/* Pitch-linear copies need no layout conversion. Drain the process 2D
 * engine before the next copy reads a previous destination. */
static void APIENTRY osvgpu_d3d12_resource_barrier(D3D12DDI_HCOMMANDLIST handle,
    UINT count, const D3D12DDIARG_RESOURCE_BARRIER_0022 *barriers)
{
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(handle);
    if (!list || FAILED(list->recording_error))
        return;
    if (!list->recording || (count && !barriers)) {
        osvgpu_d3d12_fail_list(list, E_INVALIDARG);
        return;
    }
    if (!count)
        return;
    BOOL sampled = FALSE, drain_copy = FALSE;
    for (UINT i = 0; i < count; ++i) {
#if OSVGPU_INTERNAL_D3D12_COMPUTE_STATE
        if (barriers[i].Type == D3D12DDI_RESOURCE_BARRIER_TYPE_UAV && !barriers[i].Flags &&
            (list->queue_class & (D3D12DDI_COMMAND_QUEUE_FLAG_3D | D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE))) {
            struct osvgpu_d3d12_span span;
            if (!barriers[i].UAV.hResource.pDrvPrivate ||
                osvgpu_d3d12_buffer_span(list->device, barriers[i].UAV.hResource, &span))
                continue; /* every compute packet already ends with WFI */
        }
#endif
        drain_copy = TRUE;
        const D3D12DDI_RESOURCE_TRANSITION_BARRIER_0003 *t = &barriers[i].Transition;
        const UINT flags = barriers[i].Flags;
        if ((UINT)barriers[i].Type > D3D12DDI_RESOURCE_BARRIER_TYPE_0022_RANGED ||
            (flags & ~(D3D12DDI_RESOURCE_BARRIER_FLAG_BEGIN_ONLY |
                       D3D12DDI_RESOURCE_BARRIER_FLAG_END_ONLY |
                       D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ATOMIC_COPY |
                       D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ALIASING)) ||
            ((flags & D3D12DDI_RESOURCE_BARRIER_FLAG_BEGIN_ONLY) &&
             (flags & D3D12DDI_RESOURCE_BARRIER_FLAG_END_ONLY)) ||
            (barriers[i].Type == D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION &&
             (!t->hResource.pDrvPrivate || t->StateBefore == t->StateAfter ||
              !osvgpu_d3d12_barrier_state_valid(t->StateBefore) ||
              !osvgpu_d3d12_barrier_state_valid(t->StateAfter)))) {
            osvgpu_d3d12_fail_list(list, E_INVALIDARG);
            return;
        }
#if OSVGPU_INTERNAL_D3D12_LINEAR_RESOURCES
        if (barriers[i].Type == D3D12DDI_RESOURCE_BARRIER_TYPE_0022_RANGED &&
            (flags & D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ALIASING) &&
            !(flags & D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ATOMIC_COPY)) {
            const HRESULT status = osvgpu_d3d12_aliasing_range(list->device, &barriers[i].Ranged);
            if (FAILED(status)) {
                osvgpu_d3d12_fail_list(list, status);
                return;
            }
            continue;
        }
#else
        if (barriers[i].Type == D3D12DDI_RESOURCE_BARRIER_TYPE_0022_RANGED &&
            flags == D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ALIASING) {
            /* The copy engine is the only engine that accesses these linear
             * buffers. Drain it before another view of the same pages is used. */
            const D3D12DDI_RESOURCE_RANGED_BARRIER_0022 *alias = &barriers[i].Ranged;
            struct osvgpu_d3d12_span span;
            if (alias->hResource.pDrvPrivate &&
                osvgpu_d3d12_buffer_span(list->device, alias->hResource, &span)) {
                if ((alias->Subresource && alias->Subresource != UINT_MAX) ||
                    (!alias->Subresource && (alias->Range.Begin >= alias->Range.End ||
                     alias->Range.End > span.bytes))) {
                    osvgpu_d3d12_fail_list(list, E_INVALIDARG);
                    return;
                }
                continue;
            }
        }
#endif
        if (barriers[i].Type != D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION ||
            barriers[i].Flags || !t->hResource.pDrvPrivate ||
            ((t->StateBefore | t->StateAfter) & ~(D3D12DDI_RESOURCE_STATE_COPY_DEST |
             D3D12DDI_RESOURCE_STATE_COPY_SOURCE | D3D12DDI_RESOURCE_STATE_RENDER_TARGET |
             D3D12DDI_RESOURCE_STATE_DEPTH_WRITE | D3D12DDI_RESOURCE_STATE_DEPTH_READ |
             D3D12DDI_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12DDI_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE |
             D3D12DDI_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER |
             D3D12DDI_RESOURCE_STATE_INDEX_BUFFER | D3D12DDI_RESOURCE_STATE_UNORDERED_ACCESS |
             D3D12DDI_RESOURCE_STATE_INDIRECT_ARGUMENT))) {
            osvgpu_d3d12_unsupported_command(handle,
                offsetof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0062, pfnResourceBarrier));
            return;
        }
        if (t->StateAfter & D3D12DDI_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) sampled = TRUE;
    }
    if (!drain_copy) return; /* Each recorded compute launch already waits for idle. */
    if (InterlockedCompareExchange(&list->device->copy, 0, 0) != OSVGPU_D3D12_COPY_BOUND ||
        OSVGPU_D3D12_LIST_DWORDS - list->count < (sampled ? 10u : 4u)) {
        osvgpu_d3d12_fail_list(list, E_NOTIMPL);
        return;
    }
    list->words[list->count++] = 0x20016000u; /* SET_OBJECT, subchannel 3 */
    list->words[list->count++] = OSVGPU_TWOD_CLASS;
    list->words[list->count++] = 0x20016044u; /* WAIT_FOR_IDLE */
    list->words[list->count++] = 0;
    if (sampled) {
        list->words[list->count++] = 0x20010000u;
        list->words[list->count++] = 0xc997;
        list->words[list->count++] = 0x20010044u;
        list->words[list->count++] = 0;
        list->words[list->count++] = 0x200104a2u; /* Invalidate texture data */
        list->words[list->count++] = 0;
    }
}


static void osvgpu_d3d12_fill_list_table(D3D12DDI_COMMAND_LIST_FUNCS_3D_0062 *funcs)
{
    funcs->pfnCloseCommandList = osvgpu_d3d12_close_list;
    funcs->pfnResetCommandList = osvgpu_d3d12_reset_list;
    funcs->pfnWriteBufferImmediate = osvgpu_d3d12_write_buffer_immediate;
    funcs->pfnResourceBarrier = osvgpu_d3d12_resource_barrier;
    funcs->pfnCopyBufferRegion = osvgpu_d3d12_copy_buffer_region;
    funcs->pfnSetPredication = osvgpu_d3d12_list_SetPredication;
    funcs->pfnIASetVertexBuffers = osvgpu_d3d12_set_vertices;
    funcs->pfnIaSetTopology = osvgpu_d3d12_list_IaSetTopology;
    funcs->pfnRsSetViewports = osvgpu_d3d12_list_RsSetViewports;
    funcs->pfnRsSetScissorRects = osvgpu_d3d12_list_RsSetScissorRects;
    funcs->pfnOmSetBlendFactor = osvgpu_d3d12_list_OmSetBlendFactor;
    funcs->pfnOmSetStencilRef = osvgpu_d3d12_list_OmSetStencilRef;
    funcs->pfnSetPipelineState = osvgpu_d3d12_list_SetPipelineState;
    funcs->pfnSetDescriptorHeaps = osvgpu_d3d12_list_SetDescriptorHeaps;
    funcs->pfnSetComputeRootSignature = osvgpu_d3d12_list_SetComputeRootSignature;
    funcs->pfnSetGraphicsRootSignature = osvgpu_d3d12_list_SetGraphicsRootSignature;
    funcs->pfnSetComputeRootDescriptorTable = osvgpu_d3d12_list_SetComputeRootDescriptorTable;
    funcs->pfnSetGraphicsRootDescriptorTable = osvgpu_d3d12_list_SetGraphicsRootDescriptorTable;
    funcs->pfnSetComputeRoot32BitConstant = osvgpu_d3d12_list_SetComputeRoot32BitConstant;
    funcs->pfnSetGraphicsRoot32BitConstant = osvgpu_d3d12_list_SetGraphicsRoot32BitConstant;
    funcs->pfnSetComputeRoot32BitConstants = osvgpu_d3d12_list_SetComputeRoot32BitConstants;
    funcs->pfnSetGraphicsRoot32BitConstants = osvgpu_d3d12_list_SetGraphicsRoot32BitConstants;
    funcs->pfnSetComputeRootConstantBufferView = osvgpu_d3d12_list_SetComputeRootConstantBufferView;
    funcs->pfnSetGraphicsRootConstantBufferView = osvgpu_d3d12_list_SetGraphicsRootConstantBufferView;
    funcs->pfnSetComputeRootShaderResourceView = osvgpu_d3d12_list_SetComputeRootShaderResourceView;
    funcs->pfnSetGraphicsRootShaderResourceView = osvgpu_d3d12_list_SetGraphicsRootShaderResourceView;
    funcs->pfnSetComputeRootUnorderedAccessView = osvgpu_d3d12_list_SetComputeRootUnorderedAccessView;
    funcs->pfnSetGraphicsRootUnorderedAccessView = osvgpu_d3d12_list_SetGraphicsRootUnorderedAccessView;
    funcs->pfnIASetIndexBuffer = osvgpu_d3d12_list_IASetIndexBuffer;
    funcs->pfnSOSetTargets = osvgpu_d3d12_list_SOSetTargets;
    funcs->pfnSetMarker = osvgpu_d3d12_list_SetMarker;
    funcs->pfnClearRootArguments = osvgpu_d3d12_list_ClearRootArguments;
    funcs->pfnOMSetDepthBounds = osvgpu_d3d12_list_OMSetDepthBounds;
    funcs->pfnSetSamplePositions = osvgpu_d3d12_list_SetSamplePositions;
    funcs->pfnSetProtectedResourceSession = osvgpu_d3d12_list_SetProtectedResourceSession;
    funcs->pfnSetViewInstanceMask = osvgpu_d3d12_list_SetViewInstanceMask;
    funcs->pfnSetPipelineState1 = osvgpu_d3d12_list_SetPipelineState1;
    funcs->pfnRSSetShadingRate = osvgpu_d3d12_list_RSSetShadingRate;
    funcs->pfnRSSetShadingRateImage = osvgpu_d3d12_list_RSSetShadingRateImage;
}

static void osvgpu_d3d12_fill_queue_table(void *table, SIZE_T size)
{
    if (size < sizeof(D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001))
        return;
    D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 *funcs = table;
    funcs->pfnExecuteCommandLists = osvgpu_d3d12_execute_command_lists;
    funcs->pfnSignalFence = osvgpu_d3d12_signal_fence;
    funcs->pfnWaitForFence = osvgpu_d3d12_wait_for_fence;
}
