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

struct osvgpu_d3d12_buffer {
    BYTE *memory;
    D3DKMT_HANDLE allocation;
    D3DGPU_VIRTUAL_ADDRESS address; /* 0: not mapped */
    UINT32 used[OSVGPU_D3D12_SLOTS]; /* each slot's last submission */
    BOOL taken[OSVGPU_D3D12_SLOTS];  /* the slot has had one */
};

struct osvgpu_d3d12_queue {
    UINT magic;
    struct osvgpu_d3d12_device *device;
    D3D12DDI_HRTCOMMANDQUEUE runtime;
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

struct osvgpu_d3d12_list {
    UINT magic;
    struct osvgpu_d3d12_device *device;
    D3D12DDI_HRTCOMMANDLIST runtime;
    BOOL recording;  /* between Reset and Close */
    BOOL executable; /* closed after a recording */
    HRESULT recording_error; /* first error, until the next Reset */
    SIZE_T unsupported_offset; /* zero unless an unsupported slot caused it */
    D3D12DDI_HPIPELINESTATE pipeline;
    UINT count;
    UINT32 words[OSVGPU_D3D12_LIST_DWORDS];
};

/* Pools and recorders keep nothing: a list records into its own storage. */
struct osvgpu_d3d12_pool { void *unused; };
struct osvgpu_d3d12_recorder { void *unused; };

static void osvgpu_d3d12_remove_device(struct osvgpu_d3d12_device *device)
{
    if (!InterlockedExchange(&device->removed, 1) && device->core &&
        device->core->pfnSetErrorCb)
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
        osvgpu_d3d12_remove_device(device);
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
static BOOL osvgpu_d3d12_submit(struct osvgpu_d3d12_queue *queue, const UINT32 *words,
    UINT count)
{
    const UINT32 number = queue->submitted + 1u;
    UINT at;
    if (!osvgpu_d3d12_take_slot(queue, &at))
        return FALSE;
    struct osvgpu_d3d12_buffer *buffer = &queue->buffers[at / OSVGPU_D3D12_SLOTS];
    const UINT slot = at % OSVGPU_D3D12_SLOTS;
    const UINT offset = slot * OSVGPU_D3D12_SLOT_BYTES;
    UINT32 *to = (UINT32 *)(buffer->memory + offset);
    memcpy(to, words, (SIZE_T)count * sizeof(*words));
    osvgpu_d3d12_encode_release(to + count,
        queue->buffers[0].address + OSVGPU_D3D12_PROGRESS_OFFSET, number);
    MemoryBarrier();
    D3DDDICB_SUBMITCOMMAND submit = {
        .Commands = buffer->address + offset,
        .CommandLength = (count + OSVGPU_HOST_SEMA_DWORDS) * sizeof(UINT32),
        .BroadcastContextCount = 1,
    };
    submit.BroadcastContext[0] = queue->context;
    if (FAILED(queue->device->kernel->pfnSubmitCommandCb(
            queue->device->runtime_device, &submit)))
        return FALSE;
    buffer->taken[slot] = TRUE;
    buffer->used[slot] = number;
    queue->next = at + 1u;
    queue->submitted = number;
    return TRUE;
}

static void APIENTRY osvgpu_d3d12_execute_command_lists(D3D12DDI_HCOMMANDQUEUE handle,
    UINT count, const D3D12DDI_HCOMMANDLIST *lists)
{
    struct osvgpu_d3d12_queue *queue = osvgpu_d3d12_queue_from(handle);
    if (!queue)
        return;
    struct osvgpu_d3d12_device *device = queue->device;
    BOOL failed = count && !lists;
    AcquireSRWLockExclusive(&queue->lock);
    for (UINT i = 0; !failed && i < count &&
         !InterlockedCompareExchange(&device->removed, 0, 0); ++i) {
        const struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(lists[i]);
        /* Skipping a list would let the fence behind it report work as done. */
        failed = !list || !list->executable ||
            !osvgpu_d3d12_submit(queue, list->words, list->count);
    }
    ReleaseSRWLockExclusive(&queue->lock);
    if (failed)
        osvgpu_d3d12_remove_device(device);
}

/* The runtime is taken to signal and wait on the queue's context itself. The
 * mask names the adapters to do it on: the only one. */
static void APIENTRY osvgpu_d3d12_fence_operation(D3D12DDI_HCOMMANDQUEUE queue,
    D3D12DDIARG_FENCE_OPERATION *operation)
{
    (void)queue;
    if (operation)
        operation->PhysicalAdapterMask = 1;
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
    if (!args || !list)
        return E_OUTOFMEMORY;
    memset(list, 0, sizeof(*list));
    if (!device || args->Type != D3D12DDI_COMMAND_LIST_TYPE_DIRECT ||
        !osvgpu_d3d12_queue_kind(args->QueueFlags) || args->NodeMask > 1 ||
        !device->core || !device->core->pfnSetCommandListErrorCb)
        return E_OUTOFMEMORY;
    const D3D12DDI_HRTTABLE table = osvgpu_d3d12_list_table(device->adapter);
    if (!table.handle || !device->core->pfnSetCommandListDDITableCb) {
        OSVGPU_D3D12_TRACE("D3D12 list missing dispatch table or selector", E_OUTOFMEMORY);
        return E_OUTOFMEMORY;
    }
    list->magic = OSVGPU_D3D12_LIST_MAGIC;
    list->recording = TRUE;
    list->device = device;
    list->runtime = runtime;
    device->core->pfnSetCommandListDDITableCb(runtime, table);
#if OSVGPU_D3D12_TRACE_ENABLED
    char label[72];
    snprintf(label, sizeof(label), "D3D12 list dispatch table selected handle=%p",
        (void *)table.handle);
    OSVGPU_D3D12_TRACE(label, S_OK);
#endif
    return S_OK;
}

static void APIENTRY osvgpu_d3d12_destroy_list(D3D12DDI_HDEVICE device,
    D3D12DDI_HCOMMANDLIST handle)
{
    (void)device;
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(handle);
    if (list)
        list->magic = 0;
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
    list->recording_error = S_OK;
    list->unsupported_offset = 0;
    list->pipeline = (D3D12DDI_HPIPELINESTATE){0};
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
    if (count > (OSVGPU_D3D12_LIST_DWORDS - list->count) / OSVGPU_HOST_SEMA_DWORDS) {
        osvgpu_d3d12_fail_list(list, E_OUTOFMEMORY);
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

static void osvgpu_d3d12_unsupported_command(D3D12DDI_HCOMMANDLIST handle, SIZE_T offset)
{
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(handle);
    if (list && SUCCEEDED(list->recording_error)) {
        list->unsupported_offset = offset;
        osvgpu_d3d12_fail_list(list, E_OUTOFMEMORY);
    }
}

/* The empty forms never bind state or append push buffer words. */
static void osvgpu_d3d12_empty_state(D3D12DDI_HCOMMANDLIST list, const char *label,
    SIZE_T offset, BOOL empty)
{
    OSVGPU_D3D12_TRACE(label, empty ? S_OK : E_OUTOFMEMORY);
    (void)label;
    if (!empty)
        osvgpu_d3d12_unsupported_command(list, offset);
}

#define OSVGPU_D3D12_EMPTY_STATE(member, empty) \
    osvgpu_d3d12_empty_state(list, "D3D12 list " #member, \
        offsetof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0062, pfn##member), (empty))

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

/* A PSO only takes effect when a draw, dispatch or indirect execution
 * consumes it. Those slots still fail recording. */
static void APIENTRY osvgpu_d3d12_set_pipeline_state(D3D12DDI_HCOMMANDLIST handle,
    D3D12DDI_HPIPELINESTATE pipeline)
{
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(handle);
    if (!list)
        return;
    list->pipeline = pipeline;
#if OSVGPU_D3D12_TRACE_ENABLED
    const UINT64 tag = osvgpu_d3d12_private_tag(pipeline.pDrvPrivate);
    const BOOL tagged = tag == OSVGPU_D3D12_GRAPHICS_PSO || tag == OSVGPU_D3D12_COMPUTE_PSO;
    char label[144];
    snprintf(label, sizeof(label), "D3D12 list SetPipelineState handle=%p kind=%s tag=%s",
        pipeline.pDrvPrivate, osvgpu_d3d12_pipeline_kind(tag),
        tagged ? "valid" : pipeline.pDrvPrivate ? "warning: missing" : "none");
    OSVGPU_D3D12_TRACE(label, S_OK);
#endif
}

static void APIENTRY osvgpu_d3d12_set_descriptor_heaps(D3D12DDI_HCOMMANDLIST list,
    UINT count, D3D12DDI_HDESCRIPTORHEAP *heaps)
{
    (void)heaps;
    OSVGPU_D3D12_EMPTY_STATE(SetDescriptorHeaps, !count);
}

static void APIENTRY osvgpu_d3d12_set_predication(D3D12DDI_HCOMMANDLIST list,
    D3D12DDI_HRESOURCE resource, UINT64 offset, D3D12DDI_PREDICATION_OP op)
{
    (void)offset;
    (void)op;
    OSVGPU_D3D12_EMPTY_STATE(SetPredication, !resource.pDrvPrivate);
}

static void APIENTRY osvgpu_d3d12_set_compute_root_signature(D3D12DDI_HCOMMANDLIST list,
    D3D12DDI_HROOTSIGNATURE signature)
{
    OSVGPU_D3D12_EMPTY_STATE(SetComputeRootSignature, !signature.pDrvPrivate);
}

static void APIENTRY osvgpu_d3d12_set_graphics_root_signature(D3D12DDI_HCOMMANDLIST list,
    D3D12DDI_HROOTSIGNATURE signature)
{
    OSVGPU_D3D12_EMPTY_STATE(SetGraphicsRootSignature, !signature.pDrvPrivate);
}

static void APIENTRY osvgpu_d3d12_clear_root_arguments(D3D12DDI_HCOMMANDLIST list)
{
    (void)list;
    OSVGPU_D3D12_TRACE("D3D12 list ClearRootArguments", S_OK);
}

static void APIENTRY osvgpu_d3d12_set_viewports(D3D12DDI_HCOMMANDLIST list,
    UINT count, const D3D12DDI_VIEWPORT *viewports)
{
    (void)viewports;
    OSVGPU_D3D12_EMPTY_STATE(RsSetViewports, !count);
}

static void APIENTRY osvgpu_d3d12_set_scissors(D3D12DDI_HCOMMANDLIST list,
    UINT count, const D3D12DDI_RECT *rects)
{
    (void)rects;
    OSVGPU_D3D12_EMPTY_STATE(RsSetScissorRects, !count);
}

static void APIENTRY osvgpu_d3d12_set_topology(D3D12DDI_HCOMMANDLIST list,
    D3D12DDI_PRIMITIVE_TOPOLOGY topology)
{
    OSVGPU_D3D12_EMPTY_STATE(IaSetTopology, topology == 0);
}

static void APIENTRY osvgpu_d3d12_set_stencil_ref(D3D12DDI_HCOMMANDLIST list, UINT ref)
{
    OSVGPU_D3D12_EMPTY_STATE(OmSetStencilRef, !ref);
}

static void APIENTRY osvgpu_d3d12_set_blend_factor(D3D12DDI_HCOMMANDLIST list,
    const FLOAT factor[4])
{
    OSVGPU_D3D12_EMPTY_STATE(OmSetBlendFactor,
        factor && !factor[0] && !factor[1] && !factor[2] && !factor[3]);
}
#undef OSVGPU_D3D12_EMPTY_STATE

/* 0062 exposes a marker slot, with no separate BeginEvent or EndEvent DDI. */
static void APIENTRY osvgpu_d3d12_set_marker(D3D12DDI_HCOMMANDLIST list, UINT64 marker)
{
    (void)list;
    (void)marker;
    OSVGPU_D3D12_TRACE("D3D12 list SetMarker", S_OK);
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

static void osvgpu_d3d12_fill_list_table(D3D12DDI_COMMAND_LIST_FUNCS_3D_0062 *funcs)
{
    funcs->pfnCloseCommandList = osvgpu_d3d12_close_list;
    funcs->pfnResetCommandList = osvgpu_d3d12_reset_list;
    funcs->pfnWriteBufferImmediate = osvgpu_d3d12_write_buffer_immediate;
    funcs->pfnCopyBufferRegion = osvgpu_d3d12_copy_buffer_region;
    funcs->pfnSetPipelineState = osvgpu_d3d12_set_pipeline_state;
    funcs->pfnSetDescriptorHeaps = osvgpu_d3d12_set_descriptor_heaps;
    funcs->pfnSetPredication = osvgpu_d3d12_set_predication;
    funcs->pfnSetComputeRootSignature = osvgpu_d3d12_set_compute_root_signature;
    funcs->pfnSetGraphicsRootSignature = osvgpu_d3d12_set_graphics_root_signature;
    funcs->pfnClearRootArguments = osvgpu_d3d12_clear_root_arguments;
    funcs->pfnRsSetViewports = osvgpu_d3d12_set_viewports;
    funcs->pfnRsSetScissorRects = osvgpu_d3d12_set_scissors;
    funcs->pfnIaSetTopology = osvgpu_d3d12_set_topology;
    funcs->pfnOmSetStencilRef = osvgpu_d3d12_set_stencil_ref;
    funcs->pfnOmSetBlendFactor = osvgpu_d3d12_set_blend_factor;
    funcs->pfnSetMarker = osvgpu_d3d12_set_marker;
}

static void osvgpu_d3d12_fill_queue_table(void *table, SIZE_T size)
{
    if (size < sizeof(D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001))
        return;
    D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 *funcs = table;
    funcs->pfnExecuteCommandLists = osvgpu_d3d12_execute_command_lists;
    funcs->pfnSignalFence = osvgpu_d3d12_fence_operation;
    funcs->pfnWaitForFence = osvgpu_d3d12_fence_operation;
}
