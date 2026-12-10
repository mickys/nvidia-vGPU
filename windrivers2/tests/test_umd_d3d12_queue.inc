/* D3D12 queues, command lists and submission against a mock runtime and a
 * stand-in GPU (included by test_umd_d3d12_device.c).
 *
 * The stand-in GPU reaches memory only through the GPU addresses the mock's
 * MapGpuVirtualAddress handed out. It reads a submission when it executes it,
 * not when it is made, so a command buffer written over too early shows. It
 * runs host semaphore releases that wait for idle and faults on anything
 * else. */

#include "standin_methods.inc"

#define MOCK_BUFFERS 40
#define MOCK_SUBMISSIONS 2048
/* Buffers the copy tests name (card #264): pieces of one mapped range, given
 * out as resources. */
#define MOCK_DATA_ADDRESS 0x7100000000ull
#define MOCK_DATA_BYTES (512u * 1024u)
#define MOCK_RT_ADAPTER ((HANDLE)1)

enum mock_copy { MOCK_COPY_BIND, MOCK_COPY_REFUSE, MOCK_COPY_REFUSE_STATUS,
    MOCK_COPY_NO_CALLBACK,
    MOCK_COPY_RUNTIME_NULL_DEVICE, /* the runtime refuses hDevice NULL */
    MOCK_COPY_RUNTIME_ADAPTER,     /* the runtime refuses the adapter handle */
};
#define MOCK_TARGET_ADDRESS 0x7000000000ull
#define MOCK_TARGET_DWORDS 2048

enum mock_fail {
    MOCK_OK, MOCK_FAIL_CONTEXT, MOCK_FAIL_PAGING_QUEUE, MOCK_FAIL_ALLOCATE, MOCK_FAIL_MAP,
    MOCK_FAIL_ADDRESS_ZERO, MOCK_FAIL_ADDRESS_HIGH, MOCK_FAIL_MAP_FENCE,
    MOCK_FAIL_RESIDENT, MOCK_FAIL_RESIDENT_FENCE, MOCK_FAIL_STEPS
};

enum mock_gpu { MOCK_GPU_AT_ONCE, MOCK_GPU_HELD, MOCK_GPU_THREAD };

struct mock_buffer { /* one command buffer allocation and its mapping */
    BYTE *memory;
    UINT bytes;
    D3DGPU_VIRTUAL_ADDRESS address;
    int allocated, mapped;
};

static struct {
    enum mock_fail fail;
    enum mock_gpu gpu;
    int paging_pending, fail_submit_at; /* 1 is the first submission */
    struct mock_buffer buffers[MOCK_BUFFERS];
    int contexts, paging_queues, allocations, mappings;
    int kernel_paging_calls; /* paging queues made through the kernel callbacks */
    int context_calls, submit_calls, deallocate_calls, unmap_calls;
    volatile UINT64 paging_fence;
    UINT64 paging_wanted;
    struct { D3DGPU_VIRTUAL_ADDRESS address; UINT bytes; HANDLE context; }
        submissions[MOCK_SUBMISSIONS];
    volatile LONG submitted, executed, stop;
    volatile LONG fault, overwrite, bad_call, released_busy;
    int errors, list_errors;
    HRESULT error, list_error;
    HANDLE error_device, error_list;
    BYTE *leaked;
    UINT32 target[MOCK_TARGET_DWORDS];
    enum mock_copy copy; /* what the miniport answers */
    int escape_calls, twod_bound;
    HANDLE escape_context;
    HANDLE escape_devices[4]; /* hDevice of each escape */
    struct { const char *label; UINT value; } traces[16];
    int trace_count;
    unsigned copies, copied_bytes, dispatches;
} mock;
static DECLSPEC_ALIGN(4096) BYTE mock_data[MOCK_DATA_BYTES];

#define MOCK_RT_DEVICE ((HANDLE)0x1111)
#define MOCK_RT_QUEUE ((HANDLE)0x2222)
#define MOCK_RT_LIST ((HANDLE)0x3333)

static BYTE *mock_translate(D3DGPU_VIRTUAL_ADDRESS address, UINT bytes)
{
    if (address >= MOCK_DATA_ADDRESS && address - MOCK_DATA_ADDRESS <= MOCK_DATA_BYTES &&
        bytes <= MOCK_DATA_BYTES - (address - MOCK_DATA_ADDRESS))
        return mock_data + (address - MOCK_DATA_ADDRESS);
    if (address >= MOCK_TARGET_ADDRESS &&
        address + bytes <= MOCK_TARGET_ADDRESS + sizeof(mock.target))
        return (BYTE *)mock.target + (address - MOCK_TARGET_ADDRESS);
    for (int i = 0; i < MOCK_BUFFERS; ++i) {
        const struct mock_buffer *buffer = &mock.buffers[i];
        if (buffer->mapped && address >= buffer->address &&
            address + bytes <= buffer->address + buffer->bytes)
            return buffer->memory + (address - buffer->address);
    }
    return NULL;
}

static unsigned char *mock_translate_byte(void *context, uint64_t address)
{
    (void)context;
    return mock_translate(address, 1);
}

/* Counted before the last release lets the driver reuse the slot. */
static void mock_count_executed(void *context)
{
    (void)context;
    InterlockedIncrement(&mock.executed);
    MemoryBarrier();
}

#if OSVGPU_INTERNAL_D3D12_COMPUTE_STATE
static BOOL mock_execute_store(const UINT32 *push)
{
    if (push[0] != 0x20012000u || push[1] != OSVGPU_ADA_COMPUTE_A ||
        push[2] != 0x200120adu || push[4] != 0x200120b0u || push[5] != 3u)
        return FALSE;
    const UINT64 control_va = (UINT64)push[3] << 8;
    const struct osvgpu_wddm_compute_control *control =
        (const void *)mock_translate(control_va, sizeof(*control));
    if (!control || control->qmd[12] != 1 || (control->qmd[13] & 0xffff) != 1 ||
        (control->qmd[14] & 0xffff) != 1 || control->qmd[26] != 1 || control->completion)
        return FALSE;
    const UINT64 program_va = control->qmd[48] | ((UINT64)(control->qmd[49] & 0x1ffffu) << 32);
    const BYTE *code = mock_translate(program_va, sizeof(osvgpu_compute_store_fixture));
    if (!code) return FALSE;
    const UINT offset = code[OSVGPU_COMPUTE_STORE_DISPLACEMENT_BYTE];
    UINT value;
    if (!osvgpu_wddm_decode_static_store(code, sizeof(osvgpu_compute_store_fixture),
            OSVGPU_COMPUTE_STORE_GPRS, offset, &value))
        return FALSE;
    UINT64 va;
    memcpy(&va, control->cb0, sizeof(va));
    BYTE *data = mock_translate(va + offset, sizeof(value));
    if (!data) return FALSE;
    memcpy(data, &value, sizeof(value));
    ++mock.dispatches;
    return TRUE;
}
#endif

/* Releases that wait for idle and, where the channel has the copy object,
 * NV902D copies (standin_methods.inc); anything else is a fault. */
static void mock_execute_next(void)
{
    const LONG index = mock.executed;
    const UINT bytes = mock.submissions[index].bytes;
    const UINT32 *words =
        (const UINT32 *)mock_translate(mock.submissions[index].address, bytes);
    if (!words || bytes % 4u) {
        InterlockedExchange(&mock.fault, 1);
        InterlockedIncrement(&mock.executed);
        return;
    }
    struct standin_run run = {
        .twod_bound = mock.twod_bound, .before_last_release = mock_count_executed,
    };
    unsigned remaining = bytes / 4u;
#if OSVGPU_INTERNAL_D3D12_COMPUTE_STATE
    while (remaining >= 6 + OSVGPU_HOST_SEMA_DWORDS && words[0] == 0x20012000u) {
        if (!mock_execute_store(words)) { run.fault = 1; break; }
        struct standin_run release = {0};
        standin_execute(words + 6, OSVGPU_HOST_SEMA_DWORDS, mock_translate_byte, NULL, &release);
        if (release.fault) { run.fault = release.fault; break; }
        words += 6 + OSVGPU_HOST_SEMA_DWORDS;
        remaining -= 6 + OSVGPU_HOST_SEMA_DWORDS;
    }
#endif
    standin_execute(words, remaining, mock_translate_byte, NULL, &run);
    mock.copies += run.copies;
    mock.copied_bytes += run.copied_bytes;
    if (run.fault)
        InterlockedExchange(&mock.fault, 1);
    /* Counted once in any case: before the last release, or here. */
    if (mock.executed == index)
        InterlockedIncrement(&mock.executed);
}

static DWORD WINAPI mock_gpu_thread(void *unused)
{
    (void)unused;
    while (!mock.stop) {
        Sleep(2);
        if (mock.executed < mock.submitted)
            mock_execute_next();
    }
    return 0;
}

static DWORD WINAPI mock_paging_thread(void *unused)
{
    (void)unused;
    Sleep(30);
    mock.paging_fence = mock.paging_wanted;
    return 0;
}

/* The paging fence value of an operation that is not done yet. */
static UINT64 mock_pend(int never)
{
    mock.paging_wanted = mock.paging_fence + 1;
    if (!never)
        CloseHandle(CreateThread(NULL, 0, mock_paging_thread, NULL, 0, NULL));
    return mock.paging_wanted;
}

static HRESULT APIENTRY mock_create_context(D3D12DDI_HRTCOMMANDQUEUE queue,
    D3DDDICB_CREATECONTEXTVIRTUAL *args)
{
    ++mock.context_calls;
    if (queue.handle != MOCK_RT_QUEUE || args->NodeOrdinal || args->PrivateDriverDataSize)
        InterlockedExchange(&mock.bad_call, __LINE__);
    if (mock.fail == MOCK_FAIL_CONTEXT)
        return E_OUTOFMEMORY;
    args->hContext = (HANDLE)(ULONG_PTR)(0x5000 + mock.context_calls);
    ++mock.contexts;
    return S_OK;
}

static HRESULT APIENTRY mock_destroy_context(D3D12DDI_HRTCOMMANDQUEUE queue,
    const D3DDDICB_DESTROYCONTEXT *args)
{
    if (queue.handle != MOCK_RT_QUEUE || !args->hContext)
        InterlockedExchange(&mock.bad_call, __LINE__);
    --mock.contexts;
    return S_OK;
}

static HRESULT APIENTRY mock_create_paging_queue(D3D12DDI_HRTCOMMANDQUEUE queue,
    D3DDDICB_CREATEPAGINGQUEUE *args)
{
    if (queue.handle != MOCK_RT_QUEUE)
        InterlockedExchange(&mock.bad_call, __LINE__);
    if (mock.fail == MOCK_FAIL_PAGING_QUEUE)
        return E_OUTOFMEMORY;
    args->hPagingQueue = 0x6000;
    args->hSyncObject = 0x6001;
    args->FenceValueCPUVirtualAddress = (void *)&mock.paging_fence;
    ++mock.paging_queues;
    return S_OK;
}

static HRESULT APIENTRY mock_destroy_paging_queue(D3D12DDI_HRTCOMMANDQUEUE queue,
    const D3DDDI_DESTROYPAGINGQUEUE *args)
{
    if (queue.handle != MOCK_RT_QUEUE || args->hPagingQueue != 0x6000)
        InterlockedExchange(&mock.bad_call, __LINE__);
    --mock.paging_queues;
    return S_OK;
}

/* The device's paging queue pair in the kernel callbacks, which D3D12Core
 * gives where it leaves the core-layer pair NULL (card #29). */
static HRESULT APIENTRY mock_kernel_create_paging_queue(HANDLE device,
    D3DDDICB_CREATEPAGINGQUEUE *args)
{
    ++mock.kernel_paging_calls;
    if (device != MOCK_RT_DEVICE || args->Priority != D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL)
        InterlockedExchange(&mock.bad_call, __LINE__);
    if (mock.fail == MOCK_FAIL_PAGING_QUEUE)
        return E_OUTOFMEMORY;
    args->hPagingQueue = 0x6000;
    args->hSyncObject = 0x6001;
    args->FenceValueCPUVirtualAddress = (void *)&mock.paging_fence;
    ++mock.paging_queues;
    return S_OK;
}

static HRESULT APIENTRY mock_kernel_destroy_paging_queue(HANDLE device,
    const D3DDDI_DESTROYPAGINGQUEUE *args)
{
    if (device != MOCK_RT_DEVICE || args->hPagingQueue != 0x6000)
        InterlockedExchange(&mock.bad_call, __LINE__);
    --mock.paging_queues;
    return S_OK;
}

/* Allocation handles are 0x7000 + the slot in mock.buffers. The description has
 * to pass the miniport's CreateAllocation: a page aligned linear buffer over
 * the caller's own pages. */
static HRESULT APIENTRY mock_allocate(D3D12DDI_HRTDEVICE device,
    D3D12DDICB_ALLOCATE_0022 *args)
{
    const D3D12DDI_ALLOCATION_INFO_0022 *info = args->pAllocationInfo;
    const osvgpu_umd_resource_desc *desc = info->pPrivateDriverData;
    if (device.handle != MOCK_RT_DEVICE || args->NumAllocations != 1 || args->hResource ||
        info->PrivateDriverDataSize != sizeof(*desc) ||
        desc->magic != OSVGPU_UMD_RESOURCE_MAGIC ||
        desc->version != OSVGPU_UMD_RESOURCE_VERSION || desc->size != sizeof(*desc) ||
        desc->flags != OSVGPU_UMD_RESOURCE_BUFFER || desc->format || desc->height != 1 ||
        !desc->width || desc->pitch != desc->width ||
        desc->allocation_bytes != desc->width || desc->allocation_bytes % 4096u ||
        desc->gpu_virtual_address || desc->shared_format ||
        !desc->user_address || desc->user_address % 4096u ||
        info->pSystemMem != (void *)(ULONG_PTR)desc->user_address)
        InterlockedExchange(&mock.bad_call, __LINE__);
    mock.leaked = (BYTE *)(ULONG_PTR)desc->user_address;
    if (mock.fail == MOCK_FAIL_ALLOCATE)
        return E_OUTOFMEMORY;
    int slot = 0;
    while (slot < MOCK_BUFFERS && mock.buffers[slot].allocated)
        ++slot;
    if (slot == MOCK_BUFFERS)
        return E_OUTOFMEMORY;
    mock.buffers[slot] = (struct mock_buffer){
        .memory = (BYTE *)(ULONG_PTR)desc->user_address,
        .bytes = desc->allocation_bytes, .allocated = 1,
    };
    args->pAllocationInfo->hAllocation = 0x7000 + slot;
    ++mock.allocations;
    return S_OK;
}

static HRESULT APIENTRY mock_deallocate(D3D12DDI_HRTDEVICE device,
    const D3D12DDICB_DEALLOCATE_0022 *args)
{
    ++mock.deallocate_calls;
    const UINT slot = args->NumAllocations == 1 ? args->HandleList[0] - 0x7000u : ~0u;
    if (device.handle != MOCK_RT_DEVICE || args->hResource || slot >= MOCK_BUFFERS ||
        !mock.buffers[slot].allocated || mock.buffers[slot].mapped) {
        InterlockedExchange(&mock.bad_call, __LINE__);
        return E_INVALIDARG;
    }
    mock.buffers[slot].allocated = 0;
    --mock.allocations;
    return S_OK;
}

static HRESULT APIENTRY mock_map(HANDLE device, D3DDDI_MAPGPUVIRTUALADDRESS *args)
{
    const UINT slot = args->hAllocation - 0x7000u;
    if (device != MOCK_RT_DEVICE || args->hPagingQueue != 0x6000 || slot >= MOCK_BUFFERS ||
        !mock.buffers[slot].allocated || args->SizeInPages != mock.buffers[slot].bytes / 4096u ||
        args->BaseAddress || args->OffsetInPages || !args->Protection.Write) {
        InterlockedExchange(&mock.bad_call, __LINE__);
        return E_INVALIDARG;
    }
    if (mock.fail == MOCK_FAIL_MAP)
        return E_OUTOFMEMORY;
    /* VidMm hands out low addresses, as on the guest. */
    mock.buffers[slot].address = 0x10000u + 0x100000u * slot;
    if (mock.fail == MOCK_FAIL_ADDRESS_ZERO)
        mock.buffers[slot].address = 0;
    if (mock.fail == MOCK_FAIL_ADDRESS_HIGH)
        mock.buffers[slot].address = 0x10000000000ull;
    mock.buffers[slot].mapped = 1;
    ++mock.mappings;
    args->VirtualAddress = mock.buffers[slot].address;
    if (mock.fail == MOCK_FAIL_ADDRESS_ZERO) {
        /* No address, so there is nothing for the driver to free. */
        mock.buffers[slot].mapped = 0;
        --mock.mappings;
    }
    if (mock.fail == MOCK_FAIL_MAP_FENCE || mock.paging_pending) {
        args->PagingFenceValue = mock_pend(mock.fail == MOCK_FAIL_MAP_FENCE);
        return E_PENDING;
    }
    return S_OK;
}

static HRESULT APIENTRY mock_unmap(HANDLE device, const D3DDDICB_FREEGPUVIRTUALADDRESS *args)
{
    ++mock.unmap_calls;
    /* Work still to run reaches its own slot, and the first buffer, which its
     * release writes to. */
    for (LONG k = mock.executed; k < mock.submitted && !mock.errors; ++k)
        if (args->BaseAddress == mock.buffers[0].address ||
            (mock.submissions[k].address >= args->BaseAddress &&
             mock.submissions[k].address < args->BaseAddress + args->Size))
            InterlockedExchange(&mock.released_busy, 1);
    for (int i = 0; i < MOCK_BUFFERS; ++i)
        if (device == MOCK_RT_DEVICE && mock.buffers[i].mapped &&
            mock.buffers[i].address == args->BaseAddress &&
            mock.buffers[i].bytes == args->Size) {
            mock.buffers[i].mapped = 0;
            --mock.mappings;
            return S_OK;
        }
    InterlockedExchange(&mock.bad_call, __LINE__);
    return E_INVALIDARG;
}

static HRESULT APIENTRY mock_make_resident(HANDLE device, D3DDDI_MAKERESIDENT *args)
{
    if (device != MOCK_RT_DEVICE || args->hPagingQueue != 0x6000 || args->NumAllocations != 1 ||
        args->AllocationList[0] - 0x7000u >= MOCK_BUFFERS)
        InterlockedExchange(&mock.bad_call, __LINE__);
    if (mock.fail == MOCK_FAIL_RESIDENT)
        return E_OUTOFMEMORY;
    if (mock.fail == MOCK_FAIL_RESIDENT_FENCE || mock.paging_pending) {
        args->PagingFenceValue = mock_pend(mock.fail == MOCK_FAIL_RESIDENT_FENCE);
        return E_PENDING;
    }
    return S_OK;
}

/* What the miniport's SubmitCommandVirtual accepts: an aligned range, mapped,
 * of at most 0xfffff dwords. */
static HRESULT APIENTRY mock_submit(HANDLE device, const D3DDDICB_SUBMITCOMMAND *args)
{
    ++mock.submit_calls;
    if (device != MOCK_RT_DEVICE || args->BroadcastContextCount != 1 ||
        !args->BroadcastContext[0] || args->Flags.Value || args->PrivateDriverDataSize ||
        args->NumPrimaries || args->NumHistoryBuffers || !args->CommandLength ||
        args->CommandLength % 4u || args->CommandLength / 4u > 0xfffffu ||
        args->Commands % 4u || !mock_translate(args->Commands, args->CommandLength))
        InterlockedExchange(&mock.bad_call, __LINE__);
    if (mock.fail_submit_at == mock.submit_calls || mock.submitted == MOCK_SUBMISSIONS)
        return E_INVALIDARG;
    for (LONG i = mock.executed; i < mock.submitted; ++i)
        if (mock.submissions[i].address < args->Commands + args->CommandLength &&
            args->Commands < mock.submissions[i].address + mock.submissions[i].bytes)
            InterlockedExchange(&mock.overwrite, 1);
    mock.submissions[mock.submitted].address = args->Commands;
    mock.submissions[mock.submitted].bytes = args->CommandLength;
    mock.submissions[mock.submitted].context = args->BroadcastContext[0];
    InterlockedIncrement(&mock.submitted);
    if (mock.gpu == MOCK_GPU_AT_ONCE)
        mock_execute_next();
    return S_OK;
}

static void APIENTRY mock_set_error(D3D10DDI_HRTDEVICE device, HRESULT status)
{
    ++mock.errors;
    mock.error = status;
    mock.error_device = device.handle;
}

static void APIENTRY mock_set_list_error(D3D12DDI_HRTCOMMANDLIST list, HRESULT status)
{
    ++mock.list_errors;
    mock.list_error = status;
    mock.error_list = list.handle;
}

/* OSVGPU_ESCAPE_BIND_PROCESS_COPY as the miniport answers it: on the
 * runtime's adapter, naming one of the queues' contexts. */
static HRESULT APIENTRY mock_escape(HANDLE adapter, const D3DDDICB_ESCAPE *args)
{
    if (mock.escape_calls < 4)
        mock.escape_devices[mock.escape_calls] = args->hDevice;
    ++mock.escape_calls;
    osvgpu_escape_packet *packet = args->pPrivateDriverData;
    /* A runtime that refuses a handle answers before the miniport sees the
     * packet. */
    if (mock.copy == MOCK_COPY_RUNTIME_ADAPTER ||
        (mock.copy == MOCK_COPY_RUNTIME_NULL_DEVICE && !args->hDevice))
        return E_INVALIDARG;
    if (adapter != MOCK_RT_ADAPTER ||
        (args->hDevice && args->hDevice != MOCK_RT_DEVICE) || args->Flags.Value ||
        args->PrivateDriverDataSize != sizeof(*packet) || !packet ||
        packet->magic != OSVGPU_ESCAPE_MAGIC || packet->version != OSVGPU_ESCAPE_VERSION ||
        packet->operation != OSVGPU_ESCAPE_BIND_PROCESS_COPY || packet->status ||
        packet->payload[0] || packet->payload[1] || packet->payload[2] ||
        packet->payload[3] || (ULONG_PTR)args->hContext <= 0x5000u ||
        (ULONG_PTR)args->hContext > 0x5000u + (ULONG_PTR)mock.context_calls) {
        InterlockedExchange(&mock.bad_call, __LINE__);
        return E_INVALIDARG;
    }
    mock.escape_context = args->hContext;
    if (mock.copy == MOCK_COPY_BIND && args->hDevice)
        InterlockedExchange(&mock.bad_call, __LINE__); /* no second call needed */
    if (mock.copy == MOCK_COPY_REFUSE) {
        packet->status = 0xc0000001u; /* STATUS_UNSUCCESSFUL: the host said no */
        return E_FAIL;
    }
    if (mock.copy == MOCK_COPY_REFUSE_STATUS) {
        packet->status = 0xc00000bbu; /* refused in the packet only */
        return S_OK;
    }
    packet->payload[0] = OSVGPU_TWOD_CLASS;
    mock.twod_bound = 1;
    return S_OK;
}

static void test_copy_trace(const char *label, UINT value)
{
    if (mock.trace_count < (int)(sizeof(mock.traces) / sizeof(*mock.traces))) {
        mock.traces[mock.trace_count].label = label;
        mock.traces[mock.trace_count].value = value;
    }
    ++mock.trace_count;
}

/* The value of the trace line `label`, or ~0u if there is none. */
static UINT traced(const char *label)
{
    for (int i = 0; i < mock.trace_count && i < (int)(sizeof(mock.traces) / sizeof(*mock.traces)); ++i)
        if (!strcmp(mock.traces[i].label, label))
            return mock.traces[i].value;
    return ~0u;
}

static const D3DDDI_DEVICECALLBACKS mock_kernel = {
    .pfnMapGpuVirtualAddressCb = mock_map,
    .pfnFreeGpuVirtualAddressCb = mock_unmap,
    .pfnMakeResidentCb = mock_make_resident,
    .pfnSubmitCommandCb = mock_submit,
    .pfnEscapeCb = mock_escape,
};
static const D3DDDI_DEVICECALLBACKS mock_kernel_no_escape = {
    .pfnMapGpuVirtualAddressCb = mock_map,
    .pfnFreeGpuVirtualAddressCb = mock_unmap,
    .pfnMakeResidentCb = mock_make_resident,
    .pfnSubmitCommandCb = mock_submit,
};

/* The kernel callbacks with the device's paging queue pair. */
static const D3DDDI_DEVICECALLBACKS mock_kernel_paging = {
    .pfnMapGpuVirtualAddressCb = mock_map,
    .pfnFreeGpuVirtualAddressCb = mock_unmap,
    .pfnMakeResidentCb = mock_make_resident,
    .pfnSubmitCommandCb = mock_submit,
    .pfnCreatePagingQueueCb = mock_kernel_create_paging_queue,
    .pfnDestroyPagingQueueCb = mock_kernel_destroy_paging_queue,
    .pfnEscapeCb = mock_escape,
};

static const D3D12DDI_COMMAND_LIST_FUNCS_3D_0062 *mock_selected_list;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0062 list_funcs_alternate;
static D3D12DDI_COMMAND_LIST_FUNCS_3D_0062 list_funcs;

static void APIENTRY mock_select_list(D3D12DDI_HRTCOMMANDLIST list, D3D12DDI_HRTTABLE table)
{
    if (list.handle != MOCK_RT_LIST) {
        mock.bad_call = 1;
        return;
    }
    if (table.handle == (HANDLE)0x398)
        mock_selected_list = &list_funcs;
    else if (table.handle == (HANDLE)0x5f0)
        mock_selected_list = &list_funcs_alternate;
    else
        mock.bad_call = 1;
}

static const D3D12DDI_CORELAYER_DEVICECALLBACKS_0062 mock_core = {
    .pfnSetErrorCb = mock_set_error,
    .pfnSetCommandListErrorCb = mock_set_list_error,
    .pfnSetCommandListDDITableCb = mock_select_list,
    .pfnCreateContextVirtualCb = mock_create_context,
    .pfnDestroyContextCb = mock_destroy_context,
    .pfnCreatePagingQueueCb = mock_create_paging_queue,
    .pfnDestroyPagingQueueCb = mock_destroy_paging_queue,
    .pfnAllocateCb = mock_allocate,
    .pfnDeallocateCb = mock_deallocate,
};

/* The core-layer callbacks as D3D12Core 10.0.26100 gave them on the guest
 * (G02, trial 2026.12.3.2903): every one the queue checks except the paging
 * queue pair, which is NULL. */
static const D3D12DDI_CORELAYER_DEVICECALLBACKS_0062 mock_core_guest = {
    .pfnSetErrorCb = mock_set_error,
    .pfnSetCommandListErrorCb = mock_set_list_error,
    .pfnSetCommandListDDITableCb = mock_select_list,
    .pfnCreateContextVirtualCb = mock_create_context,
    .pfnDestroyContextCb = mock_destroy_context,
    .pfnAllocateCb = mock_allocate,
    .pfnDeallocateCb = mock_deallocate,
};

enum mock_callbacks {
    MOCK_NO_CALLBACKS,    /* none at all */
    MOCK_CALLBACKS,       /* the core-layer paging queue pair */
    MOCK_GUEST_CALLBACKS, /* the guest's core layer, the kernel paging pair */
    MOCK_GUEST_NO_PAGING, /* the guest's core layer, no kernel paging pair */
    MOCK_BOTH_PAGING,     /* both pairs: the core layer's is used */
};

static D3D12DDI_DEVICE_FUNCS_CORE_0062 device_funcs;
static D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 queue_funcs;
static D3D12DDI_HDEVICE test_device;
static D3D12DDI_HCOMMANDRECORDER_0040 test_recorder;

static D3D12DDI_HROOTSIGNATURE dummy_root;
static D3D12DDI_HPIPELINESTATE dummy_graphics, dummy_compute;
static D3D12DDI_HSHADER dummy_vs, dummy_cs;
static D3D12DDI_HBLENDSTATE dummy_blend;
static D3D12DDI_HDEPTHSTENCILSTATE dummy_depth;
static D3D12DDI_HRASTERIZERSTATE dummy_raster;

static void close_test_device(const D3D12DDI_ADAPTERFUNCS *funcs)
{
    if (!test_device.pDrvPrivate)
        return;

#define DROP(member, handle) do { \
    device_funcs.pfnDestroy##member(test_device, handle); \
    free(handle.pDrvPrivate); \
} while (0)
    DROP(PipelineState, dummy_compute);
    DROP(PipelineState, dummy_graphics);
    DROP(RasterizerState, dummy_raster);
    DROP(DepthStencilState, dummy_depth);
    DROP(BlendState, dummy_blend);
    DROP(Shader, dummy_cs);
    DROP(Shader, dummy_vs);
    DROP(RootSignature, dummy_root);
#undef DROP
    funcs->pfnDestroyDevice(test_device);
    free(test_device.pDrvPrivate);
    test_device = (D3D12DDI_HDEVICE){0};
}

static int create_dummy_pipelines(void)
{
    D3D12DDI_DESCRIPTOR_RANGE_0013 range = {.NumDescriptors = 3};
    D3D12DDI_ROOT_PARAMETER_0013 param = {
        .ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
        .DescriptorTable = {.NumDescriptorRanges = 1, .pDescriptorRanges = &range},
    };
    const D3D12DDI_ROOT_SIGNATURE_0013 signature = {.NumParameters = 1, .pRootParameters = &param};
    const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013 root_args = {
        .Version = D3D12DDI_ROOT_SIGNATURE_VERSION_1_1, .pRootSignature_1_1 = &signature,
    };
    dummy_root.pDrvPrivate = calloc(1, device_funcs.pfnCalcPrivateRootSignatureSize(
        test_device, &root_args));
    CHECK(dummy_root.pDrvPrivate &&
        device_funcs.pfnCreateRootSignature(test_device, &root_args, dummy_root) == S_OK);
    range.NumDescriptors = 0;
    const struct osvgpu_d3d12_root *root = dummy_root.pDrvPrivate;
    CHECK(root->desc.pRootParameters != &param &&
        root->desc.pRootParameters[0].DescriptorTable.pDescriptorRanges[0].NumDescriptors == 3);

    UINT tokens[] = {0x10050, 3, 0x0100003e};
    const D3D12DDIARG_CREATE_SHADER_0026 shader_args = {
        .hRootSignature = dummy_root, .pShaderCode = tokens,
    };
    const SIZE_T shader_size = device_funcs.pfnCalcPrivateShaderSize(test_device, &shader_args);
    dummy_vs.pDrvPrivate = calloc(1, shader_size);
    const UINT cs_tokens[] = {0x50050, 7, 0x0400009b, 1, 1, 1, 0x0100003e};
    D3D12DDIARG_CREATE_SHADER_0026 cs_args = shader_args;
    cs_args.pShaderCode = cs_tokens;
    dummy_cs.pDrvPrivate = calloc(1, device_funcs.pfnCalcPrivateShaderSize(test_device, &cs_args));
    CHECK(dummy_vs.pDrvPrivate && dummy_cs.pDrvPrivate);
    device_funcs.pfnCreateVertexShader(test_device, &shader_args, dummy_vs);
    device_funcs.pfnCreateComputeShader(test_device, &cs_args, dummy_cs);

#define CREATE(member, handle, type) do { \
    const type args = {0}; \
    handle.pDrvPrivate = calloc(1, device_funcs.pfnCalcPrivate##member##Size(test_device, &args)); \
    CHECK(handle.pDrvPrivate); \
    device_funcs.pfnCreate##member(test_device, &args, handle); \
} while (0)
    CREATE(BlendState, dummy_blend, D3D12DDI_BLEND_DESC_0010);
    CREATE(DepthStencilState, dummy_depth, D3D12DDI_DEPTH_STENCIL_DESC_0025);
    CREATE(RasterizerState, dummy_raster, D3D12DDI_RASTERIZER_DESC_0010);
#undef CREATE

    struct osvgpu_d3d12_element_layout layout;
    D3D12DDIARG_INPUT_ELEMENT_DESC element = {.Format = DXGI_FORMAT_R32G32B32_FLOAT};
    D3D12DDIARG_CREATEELEMENTLAYOUT_0010 input = {.NumElements = 1, .pVertexElements = &element};
    CHECK(device_funcs.pfnCalcPrivateElementLayoutSize(test_device, &input) == sizeof(layout));
    device_funcs.pfnCreateElementLayout(test_device, &input, (D3D12DDI_HELEMENTLAYOUT){&layout});
    element.Format = DXGI_FORMAT_UNKNOWN;
    const D3D12DDIARG_CREATE_PIPELINE_STATE_0033 graphics = {
        .hVertexShader = dummy_vs, .hRootSignature = dummy_root, .hBlendState = dummy_blend,
        .hDepthStencilState = dummy_depth, .hRasterizerState = dummy_raster,
        .hElementLayout = {&layout},
    };
    const D3D12DDIARG_CREATE_PIPELINE_STATE_0033 compute = {
        .hComputeShader = dummy_cs, .hRootSignature = dummy_root,
    };
    dummy_graphics.pDrvPrivate = calloc(1, device_funcs.pfnCalcPrivatePipelineStateSize(
        test_device, &graphics));
    dummy_compute.pDrvPrivate = calloc(1, device_funcs.pfnCalcPrivatePipelineStateSize(
        test_device, &compute));
    CHECK(dummy_graphics.pDrvPrivate && dummy_compute.pDrvPrivate);
    CHECK(device_funcs.pfnCreatePipelineState(test_device, &graphics, dummy_graphics,
        (D3D12DDI_HRTPIPELINESTATE){(void *)0x4430}) == S_OK);
    CHECK(device_funcs.pfnCreatePipelineState(test_device, &compute, dummy_compute,
        (D3D12DDI_HRTPIPELINESTATE){(void *)0x4431}) == S_OK);
    const struct osvgpu_d3d12_pipeline *saved = dummy_graphics.pDrvPrivate;
    memset(dummy_vs.pDrvPrivate, 0, shader_size);
    memset(&layout, 0, sizeof(layout));
    CHECK(saved->layout.count == 1 && saved->layout.elements[0].Format == DXGI_FORMAT_R32G32B32_FLOAT);
    CHECK(saved->vertex_bytes == sizeof(tokens) && !memcmp(saved->shaders, tokens, sizeof(tokens)));
    saved = dummy_compute.pDrvPrivate;
    CHECK(saved->compute_bytes == sizeof(cs_tokens) && !memcmp(saved->shaders, cs_tokens, sizeof(cs_tokens)));
    return 0;
}

#define DIRECT_FLAGS ((D3D12DDI_COMMAND_QUEUE_FLAGS)(D3D12DDI_COMMAND_QUEUE_FLAG_3D | \
    D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE | D3D12DDI_COMMAND_QUEUE_FLAG_COPY))

static void mock_reset(enum mock_gpu gpu)
{
    memset(&mock, 0, sizeof(mock));
    mock.gpu = gpu;
    osvgpu_d3d12_wait_ms = 10000;
}

/* A new device, as the runtime makes one: its own tables, a pool and a
 * recorder that targets it. */
static int open_test_device(const D3D12DDI_ADAPTERFUNCS *funcs, D3D12DDI_HADAPTER adapter,
    enum mock_callbacks with_callbacks)
{
    static const D3DDDI_DEVICECALLBACKS *const kernels[] = {
        NULL, &mock_kernel, &mock_kernel_paging, &mock_kernel, &mock_kernel_paging};
    static const D3D12DDI_CORELAYER_DEVICECALLBACKS_0062 *const cores[] = {
        NULL, &mock_core, &mock_core_guest, &mock_core_guest, &mock_core};
    close_test_device(funcs);
    const D3D12DDIARG_CALCPRIVATEDEVICESIZE size_args = {0};
    void *storage = calloc(1, funcs->pfnCalcPrivateDeviceSize(adapter, &size_args));
    CHECK(storage);
    const D3D12DDIARG_CREATEDEVICE_0003 create = {
        .hRTDevice = {MOCK_RT_DEVICE},
        .Interface = (UINT)(D3D12DDI_SUPPORTED_0062 >> 32),
        .Version = 0x00020000,
        .pKTCallbacks = with_callbacks && mock.copy == MOCK_COPY_NO_CALLBACK ?
            &mock_kernel_no_escape : kernels[with_callbacks],
        .hDrvDevice = {storage},
        .p12UMCallbacks_0062 = cores[with_callbacks],
    };
    CHECK(funcs->pfnCreateDevice(adapter, &create) == S_OK);
    test_device = create.hDrvDevice;
    const D3D12DDI_HRTTABLE rt = {0};
    CHECK(funcs->pfnFillDDITable(adapter, D3D12DDI_TABLE_TYPE_DEVICE_CORE, &device_funcs,
        sizeof(device_funcs), 0, rt) == S_OK && every_slot_set(&device_funcs, sizeof(device_funcs)));
    CHECK(!create_dummy_pipelines());
    CHECK(funcs->pfnFillDDITable(adapter, D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, &list_funcs,
        sizeof(list_funcs), 0, (D3D12DDI_HRTTABLE){(HANDLE)0x398}) == S_OK &&
        every_slot_set(&list_funcs, sizeof(list_funcs)));
    CHECK(funcs->pfnFillDDITable(adapter, D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, &list_funcs_alternate,
        sizeof(list_funcs_alternate), 1, (D3D12DDI_HRTTABLE){(HANDLE)0x5f0}) == S_OK &&
        every_slot_set(&list_funcs_alternate, sizeof(list_funcs_alternate)));
    CHECK(funcs->pfnFillDDITable(adapter, D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D, &queue_funcs,
        sizeof(queue_funcs), 0, rt) == S_OK && every_slot_set(&queue_funcs, sizeof(queue_funcs)));

    const D3D12DDIARG_CREATE_COMMAND_POOL_0040 pool_args = {0};
    const D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 recorder_args = {
        .QueueFlags = DIRECT_FLAGS,
    };
    const D3D12DDI_HCOMMANDPOOL_0040 pool = {calloc(1,
        device_funcs.pfnCalcPrivateCommandPoolSize(test_device, &pool_args))};
    test_recorder.pDrvPrivate = calloc(1,
        device_funcs.pfnCalcPrivateCommandRecorderSize(test_device, &recorder_args));
    CHECK(pool.pDrvPrivate && test_recorder.pDrvPrivate);
    CHECK(device_funcs.pfnCreateCommandPool(test_device, &pool_args, pool) == S_OK);
    CHECK(device_funcs.pfnCreateCommandRecorder(test_device, &recorder_args,
        test_recorder) == S_OK);
    device_funcs.pfnCommandRecorderSetCommandPoolAsTarget(test_device, test_recorder, pool);
    device_funcs.pfnResetCommandPool(test_device, pool);
    device_funcs.pfnDestroyCommandRecorder(test_device, test_recorder);
    device_funcs.pfnDestroyCommandPool(test_device, pool);
    free(pool.pDrvPrivate);
    return 0;
}

static HRESULT make_queue_with(const D3D12DDIARG_CREATECOMMANDQUEUE_0050 *args,
    D3D12DDI_HCOMMANDQUEUE *queue)
{
    const SIZE_T size = device_funcs.pfnCalcPrivateCommandQueueSize(test_device, args);
    queue->pDrvPrivate = malloc(size);
    memset(queue->pDrvPrivate, 0xa5, size);
    return device_funcs.pfnCreateCommandQueue(test_device, args, *queue,
        (D3D12DDI_HRTCOMMANDQUEUE){MOCK_RT_QUEUE});
}

static HRESULT make_queue(D3D12DDI_HCOMMANDQUEUE *queue)
{
    const D3D12DDIARG_CREATECOMMANDQUEUE_0050 args = {.QueueFlags = DIRECT_FLAGS};
    return make_queue_with(&args, queue);
}

static void drop_queue(D3D12DDI_HCOMMANDQUEUE queue)
{
    device_funcs.pfnDestroyCommandQueue(test_device, queue);
    free(queue.pDrvPrivate);
}

static void replay_default_state(D3D12DDI_HCOMMANDLIST list, UINT flags)
{
    const D3D12DDI_COMMAND_LIST_FUNCS_3D_0062 *ddi = mock_selected_list;
    const BOOL direct = (flags & D3D12DDI_COMMAND_QUEUE_FLAG_3D) != 0;
    if (!(flags & D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE))
        return;

    ddi->pfnSetPipelineState(list, direct ? dummy_graphics : dummy_compute);
    if (direct)
        ddi->pfnIaSetTopology(list, 0);
    ddi->pfnSetDescriptorHeaps(list, 0, NULL);
    if (direct) {
        _Static_assert(offsetof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0062, pfnIASetVertexBuffers)
            == 0x170, "trial 2908 vertex buffer slot");
        ddi->pfnIASetVertexBuffers(list, 0, 32, NULL);
        ddi->pfnIASetIndexBuffer(list, NULL);
    }
    ddi->pfnSetPredication(list, (D3D12DDI_HRESOURCE){0}, 0, 0);
    if (direct) {
        ddi->pfnRsSetViewports(list, 0, NULL);
        ddi->pfnRsSetScissorRects(list, 0, NULL);
        ddi->pfnOmSetBlendFactor(list, (const FLOAT[4]){1, 1, 1, 1});
        ddi->pfnOmSetStencilRef(list, 0);
    }
    ddi->pfnSetComputeRootSignature(list, (D3D12DDI_HROOTSIGNATURE){0});
    ddi->pfnSetComputeRootSignature(list, dummy_root);
    if (direct) {
        ddi->pfnSetGraphicsRootSignature(list, (D3D12DDI_HROOTSIGNATURE){0});
        ddi->pfnSetGraphicsRootSignature(list, dummy_root);
        ddi->pfnSOSetTargets(list, 0, 4, NULL);
        ddi->pfnOMSetRenderTargets(list, 0, NULL, FALSE, NULL);
    }
    ddi->pfnClearRootArguments(list);
    if (direct) {
        ddi->pfnOMSetDepthBounds(list, 0, 1);
        ddi->pfnSetSamplePositions(list, 0, 0, NULL);
    }
    ddi->pfnSetProtectedResourceSession(list, (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){0});
    if (direct) {
        ddi->pfnSetViewInstanceMask(list, 0);
        ddi->pfnRSSetShadingRate(list, 0, NULL);
        ddi->pfnRSSetShadingRateImage(list, (D3D12DDI_HRESOURCE){0});
    }
}

static HRESULT make_list_with(const D3D12DDIARG_CREATE_COMMAND_LIST_0040 *args,
    D3D12DDI_HCOMMANDLIST *list)
{
    const SIZE_T size = device_funcs.pfnCalcPrivateCommandListSize(test_device, args);
    list->pDrvPrivate = malloc(size);
    memset(list->pDrvPrivate, 0xa5, size);
    const HRESULT status = device_funcs.pfnCreateCommandList(test_device, args, *list,
        (D3D12DDI_HRTCOMMANDLIST){MOCK_RT_LIST});
    if (SUCCEEDED(status))
        replay_default_state(*list, args->QueueFlags);
    return status;
}

static HRESULT make_list(D3D12DDI_HCOMMANDLIST *list)
{
    const D3D12DDIARG_CREATE_COMMAND_LIST_0040 args = {
        .Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT, .QueueFlags = DIRECT_FLAGS,
    };
    return make_list_with(&args, list);
}

static void reset_list_with(D3D12DDI_HCOMMANDLIST list, UINT flags)
{
    const D3D12DDIARG_RESETCOMMANDLIST_0040 args = {.hDrvCommandRecorder = test_recorder};
    mock_selected_list->pfnResetCommandList(list, &args);
    replay_default_state(list, flags);
}

static void reset_list(D3D12DDI_HCOMMANDLIST list)
{
    reset_list_with(list, DIRECT_FLAGS);
}

static void write_word(D3D12DDI_HCOMMANDLIST list, UINT index, UINT32 value)
{
    const D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 param = {
        MOCK_TARGET_ADDRESS + index * 4ull, value,
    };
    list_funcs.pfnWriteBufferImmediate(list, 1, &param, NULL);
}

static void execute_one(D3D12DDI_HCOMMANDQUEUE queue, D3D12DDI_HCOMMANDLIST list)
{
    queue_funcs.pfnExecuteCommandLists(queue, 1, &list);
}

static int nothing_left(void)
{
    return !mock.contexts && !mock.paging_queues && !mock.allocations && !mock.mappings;
}

static int memory_is_free(const void *memory)
{
    MEMORY_BASIC_INFORMATION info;
    return VirtualQuery(memory, &info, sizeof(info)) && info.State == MEM_FREE;
}

static int check_queue_creation(const D3D12DDI_ADAPTERFUNCS *funcs,
    D3D12DDI_HADAPTER adapter)
{
    D3D12DDI_HCOMMANDQUEUE queue, copy;
    mock_reset(MOCK_GPU_AT_ONCE);
    CHECK(!open_test_device(funcs, adapter, 0));
    trace_refusal[0] = 0;
    CHECK(make_queue(&queue) == E_NOTIMPL && !mock.context_calls);
    CHECK(!strcmp(trace_refusal, "D3D12 queue refused: no kernel callbacks"));

    CHECK(!open_test_device(funcs, adapter, 1));
    CHECK(make_queue(&queue) == S_OK);
    CHECK(mock.contexts == 1 && mock.paging_queues == 1 && mock.allocations == 1 &&
          mock.mappings == 1 && !mock.submit_calls && !mock.bad_call);
    D3D12DDIARG_CREATECOMMANDQUEUE_0050 args = {.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_COPY};
    CHECK(make_queue_with(&args, &copy) == S_OK && mock.contexts == 2);
    const BYTE *memory = mock.buffers[0].memory;
    drop_queue(copy);
    drop_queue(queue);
    CHECK(nothing_left() && memory_is_free(memory) && !mock.errors && !mock.bad_call);

    args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
    CHECK(make_queue_with(&args, &queue) == S_OK);
    drop_queue(queue);

    /* Compute queues, as the runtime names them (card #29), are made. */
    const UINT compute[] = {D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
        D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE | D3D12DDI_COMMAND_QUEUE_FLAG_COPY};
    for (unsigned i = 0; i < sizeof(compute) / sizeof(*compute); ++i) {
        args = (D3D12DDIARG_CREATECOMMANDQUEUE_0050){
            .QueueFlags = (D3D12DDI_COMMAND_QUEUE_FLAGS)compute[i]};
        CHECK(make_queue_with(&args, &queue) == S_OK);
        drop_queue(queue);
    }
    CHECK(nothing_left() && !mock.errors && !mock.bad_call);

    /* Paging and video queues, other nodes, priority and hardware scheduling
     * are refused before anything is asked of the kernel, each with its own
     * trace line. */
    const int asked = mock.context_calls;
    const UINT refused[] = {0, D3D12DDI_COMMAND_QUEUE_FLAG_PAGING,
        D3D12DDI_COMMAND_QUEUE_FLAG_3D | D3D12DDI_COMMAND_QUEUE_FLAG_PAGING,
        D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE};
    for (unsigned i = 0; i < sizeof(refused) / sizeof(*refused); ++i) {
        args = (D3D12DDIARG_CREATECOMMANDQUEUE_0050){
            .QueueFlags = (D3D12DDI_COMMAND_QUEUE_FLAGS)refused[i]};
        CHECK(make_queue_with(&args, &queue) == DXGI_ERROR_UNSUPPORTED);
        CHECK(!strcmp(trace_refusal, "D3D12 queue refused: queue flags"));
        drop_queue(queue);
    }
    args = (D3D12DDIARG_CREATECOMMANDQUEUE_0050){.QueueFlags = DIRECT_FLAGS, .NodeMask = 2};
    CHECK(make_queue_with(&args, &queue) == E_INVALIDARG);
    CHECK(!strcmp(trace_refusal, "D3D12 queue refused: node mask"));
    drop_queue(queue);
    args = (D3D12DDIARG_CREATECOMMANDQUEUE_0050){.QueueFlags = DIRECT_FLAGS,
        .QueueCreationFlags = D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_GLOBAL_REALTIME_PRIORITY};
    CHECK(make_queue_with(&args, &queue) == DXGI_ERROR_UNSUPPORTED);
    CHECK(!strcmp(trace_refusal, "D3D12 queue refused: creation flags"));
    drop_queue(queue);
    args = (D3D12DDIARG_CREATECOMMANDQUEUE_0050){.QueueFlags = DIRECT_FLAGS,
        .SchedulingGroup = {&args}};
    CHECK(make_queue_with(&args, &queue) == DXGI_ERROR_UNSUPPORTED);
    CHECK(!strcmp(trace_refusal, "D3D12 queue refused: scheduling group"));
    drop_queue(queue);
    CHECK(mock.context_calls == asked && nothing_left() && !mock.errors);

    /* A failure at any step leaves nothing behind and does not remove the
     * device. A paging operation that never ends is given up. The result is
     * the failing callback's, or says what went wrong (card #29). */
    const HRESULT timeout = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    const HRESULT expected[MOCK_FAIL_STEPS] = {
        [MOCK_FAIL_CONTEXT] = E_OUTOFMEMORY, [MOCK_FAIL_PAGING_QUEUE] = E_OUTOFMEMORY,
        [MOCK_FAIL_ALLOCATE] = E_OUTOFMEMORY, [MOCK_FAIL_MAP] = E_OUTOFMEMORY,
        [MOCK_FAIL_ADDRESS_ZERO] = E_UNEXPECTED, [MOCK_FAIL_ADDRESS_HIGH] = E_UNEXPECTED,
        [MOCK_FAIL_MAP_FENCE] = timeout, [MOCK_FAIL_RESIDENT] = E_OUTOFMEMORY,
        [MOCK_FAIL_RESIDENT_FENCE] = timeout,
    };
    for (int step = MOCK_FAIL_CONTEXT; step < MOCK_FAIL_STEPS; ++step) {
        mock_reset(MOCK_GPU_AT_ONCE);
        mock.fail = (enum mock_fail)step;
        osvgpu_d3d12_wait_ms = 100;
        const ULONGLONG start = GetTickCount64();
        trace_refusal[0] = 0;
        CHECK(make_queue(&queue) == expected[step]);
        CHECK(!strcmp(trace_refusal, "D3D12 queue refused: not made"));
        CHECK(GetTickCount64() - start < 5000);
        CHECK(nothing_left() && !mock.errors && !mock.bad_call);
        CHECK(step <= MOCK_FAIL_PAGING_QUEUE || memory_is_free(mock.leaked));
        drop_queue(queue); /* destroying a refused queue does nothing */
        CHECK(nothing_left() && !mock.bad_call);
    }

    /* Mapping and residency that are pending are waited for. */
    mock_reset(MOCK_GPU_AT_ONCE);
    mock.paging_pending = 1;
    CHECK(make_queue(&queue) == S_OK);
    CHECK(mock.paging_wanted == 2 && mock.paging_fence == 2);
    drop_queue(queue);
    CHECK(nothing_left() && !mock.bad_call);
    return 0;
}

static int check_submission(const D3D12DDI_ADAPTERFUNCS *funcs, D3D12DDI_HADAPTER adapter)
{
    D3D12DDI_HCOMMANDQUEUE queue, second;
    D3D12DDI_HCOMMANDLIST lists[3];
    mock_reset(MOCK_GPU_AT_ONCE);
    CHECK(!open_test_device(funcs, adapter, 1));
    CHECK(make_queue(&queue) == S_OK && make_queue(&second) == S_OK);
    for (int i = 0; i < 3; ++i)
        CHECK(make_list(&lists[i]) == S_OK);

    /* Three lists in one call, the middle one empty; the last overwrites a
     * word of the first, so the order shows. */
    reset_list(lists[0]);
    const D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 two[2] = {
        {MOCK_TARGET_ADDRESS, 1}, {MOCK_TARGET_ADDRESS + 4, 2},
    };
    const D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 modes[2] = {
        D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_IN,
        D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT,
    };
    list_funcs.pfnWriteBufferImmediate(lists[0], 2, two, modes);
    list_funcs.pfnSetMarker(lists[0], 1);
    list_funcs.pfnCloseCommandList(lists[0]);
    reset_list(lists[1]);
    list_funcs.pfnCloseCommandList(lists[1]);
    reset_list(lists[2]);
    write_word(lists[2], 0, 3);
    list_funcs.pfnCloseCommandList(lists[2]);
    CHECK(!mock.submit_calls && !mock.target[0]); /* recording submits nothing */
    queue_funcs.pfnExecuteCommandLists(queue, 3, lists);
    CHECK(mock.submitted == 3 && !mock.fault && !mock.bad_call && !mock.errors &&
          !mock.list_errors);
    CHECK(mock.target[0] == 3 && mock.target[1] == 2);
    CHECK(mock.submissions[0].bytes == 60 && mock.submissions[1].bytes == 20 &&
          mock.submissions[2].bytes == 40);
    CHECK(mock.submissions[0].address != mock.submissions[1].address &&
          mock.submissions[1].address != mock.submissions[2].address);
    /* The last submission's number is in the buffer's last page. */
    const UINT32 *progress = (const UINT32 *)(mock.buffers[0].memory +
        mock.buffers[0].bytes - 4096);
    CHECK(*progress == 3);

    /* A list is recorded again from the start, and may be executed twice. */
    reset_list(lists[0]);
    write_word(lists[0], 2, 7);
    list_funcs.pfnCloseCommandList(lists[0]);
    execute_one(queue, lists[0]);
    CHECK(mock.submissions[3].bytes == 40 && mock.target[0] == 3 && mock.target[2] == 7);
    mock.target[2] = 0;
    execute_one(second, lists[0]);
    CHECK(mock.target[2] == 7 && mock.submitted == 5 && *progress == 4);
    CHECK(mock.submissions[4].context != mock.submissions[3].context &&
          mock.submissions[3].context == mock.submissions[0].context);
    queue_funcs.pfnExecuteCommandLists(queue, 0, NULL);
    CHECK(mock.submitted == 5 && !mock.errors);

    D3D12DDIARG_FENCE_OPERATION fence = {.Value = 5};
    queue_funcs.pfnSignalFence(queue, &fence);
    CHECK(fence.PhysicalAdapterMask == 1 && fence.Value == 5);
    fence.PhysicalAdapterMask = 0;
    queue_funcs.pfnWaitForFence(queue, &fence);
    CHECK(fence.PhysicalAdapterMask == 1 && fence.Value == 5);

    for (int i = 0; i < 3; ++i) {
        device_funcs.pfnDestroyCommandList(test_device, lists[i]);
        free(lists[i].pDrvPrivate);
    }
    drop_queue(second);
    drop_queue(queue);
    CHECK(nothing_left() && !mock.fault && !mock.bad_call && !mock.released_busy);
    return 0;
}

/* A GPU that has not started, as behind a queue's Wait for a fence that is
 * signalled later: submissions do not wait for it. The queue takes further
 * buffers, and reuses them once the GPU has run. */
static int check_submissions_ahead(const D3D12DDI_ADAPTERFUNCS *funcs,
    D3D12DDI_HADAPTER adapter)
{
    D3D12DDI_HCOMMANDQUEUE queue;
    D3D12DDI_HCOMMANDLIST list;
    mock_reset(MOCK_GPU_HELD);
    CHECK(!open_test_device(funcs, adapter, 1));
    CHECK(make_queue(&queue) == S_OK && make_list(&list) == S_OK);
    osvgpu_d3d12_wait_ms = 5000;
    const ULONGLONG start = GetTickCount64();
    for (UINT i = 0; i < 20; ++i) {
        reset_list(list);
        write_word(list, i, 200 + i);
        list_funcs.pfnCloseCommandList(list);
        execute_one(queue, list);
    }
    CHECK(GetTickCount64() - start < 2000);
    CHECK(mock.submitted == 20 && !mock.errors && !mock.overwrite &&
          mock.allocations == 3 && mock.mappings == 3 && !mock.target[0]);
    while (mock.executed < mock.submitted)
        mock_execute_next();
    for (UINT i = 0; i < 20; ++i)
        CHECK(mock.target[i] == 200 + i);
    mock.gpu = MOCK_GPU_AT_ONCE;
    for (UINT i = 0; i < 100; ++i)
        execute_one(queue, list);
    CHECK(mock.submitted == 120 && mock.allocations == 3 && !mock.fault &&
          !mock.errors && !mock.overwrite);
    BYTE *memory[3];
    for (int i = 0; i < 3; ++i)
        memory[i] = mock.buffers[i].memory;
    drop_queue(queue);
    CHECK(nothing_left() && !mock.bad_call && !mock.released_busy);
    for (int i = 0; i < 3; ++i)
        CHECK(memory_is_free(memory[i]));
    device_funcs.pfnDestroyCommandList(test_device, list);
    free(list.pDrvPrivate);
    return 0;
}

/* A GPU that runs behind a queue that can get no further buffer: a slot is not
 * written again before its release, and destroying the queue waits for the
 * GPU. */
static int check_slow_gpu(const D3D12DDI_ADAPTERFUNCS *funcs, D3D12DDI_HADAPTER adapter)
{
    D3D12DDI_HCOMMANDQUEUE queue;
    D3D12DDI_HCOMMANDLIST list;
    mock_reset(MOCK_GPU_THREAD);
    CHECK(!open_test_device(funcs, adapter, 1));
    CHECK(make_queue(&queue) == S_OK && make_list(&list) == S_OK);
    mock.fail = MOCK_FAIL_RESIDENT; /* every further buffer */
    HANDLE gpu = CreateThread(NULL, 0, mock_gpu_thread, NULL, 0, NULL);
    CHECK(gpu);
    for (UINT i = 0; i < 40; ++i) {
        reset_list(list);
        write_word(list, i, 100 + i);
        list_funcs.pfnCloseCommandList(list);
        execute_one(queue, list);
    }
    CHECK(mock.submit_calls == 40);
    /* The buffers that failed to be made were given back. */
    CHECK(mock.allocations == 1 && mock.mappings == 1 && mock.deallocate_calls > 0);
    drop_queue(queue); /* with submissions still to run */
    const LONG executed_at_return = mock.executed;
    InterlockedExchange(&mock.stop, 1);
    CHECK(WaitForSingleObject(gpu, 5000) == WAIT_OBJECT_0);
    CloseHandle(gpu);
    CHECK(!mock.overwrite);        /* no slot the GPU had not finished */
    CHECK(executed_at_return == 40 && !mock.released_busy);
    CHECK(!mock.fault && !mock.bad_call && !mock.errors && nothing_left());
    for (UINT i = 0; i < 40; ++i)
        CHECK(mock.target[i] == 100 + i);
    device_funcs.pfnDestroyCommandList(test_device, list);
    free(list.pDrvPrivate);
    return 0;
}

/* A GPU that stops, and a refused submission: the device is reported removed
 * once, nothing more is submitted, no call hangs, and memory the GPU may still
 * read is not given back. */
static int check_device_removed(const D3D12DDI_ADAPTERFUNCS *funcs,
    D3D12DDI_HADAPTER adapter)
{
    D3D12DDI_HCOMMANDQUEUE queue;
    D3D12DDI_HCOMMANDLIST list, lists[3];
    mock_reset(MOCK_GPU_HELD);
    CHECK(!open_test_device(funcs, adapter, 1));
    CHECK(make_queue(&queue) == S_OK && make_list(&list) == S_OK);
    reset_list(list);
    list_funcs.pfnCloseCommandList(list);
    osvgpu_d3d12_wait_ms = 150;
    for (int i = 0; i < 256; ++i)
        execute_one(queue, list);
    CHECK(mock.submit_calls == 256 && !mock.errors && !mock.overwrite &&
          mock.allocations == 32);
    ULONGLONG start = GetTickCount64();
    execute_one(queue, list); /* no slot is free and no buffer may be added */
    ULONGLONG waited = GetTickCount64() - start;
    CHECK(mock.submit_calls == 256 && mock.errors == 1 && waited >= 100 && waited < 5000 &&
          mock.allocations == 32);
    CHECK(mock.error == D3DDDIERR_DEVICEREMOVED && mock.error_device == MOCK_RT_DEVICE);
    execute_one(queue, list);
    CHECK(mock.submit_calls == 256 && mock.errors == 1);
    BYTE *held[32];
    for (int i = 0; i < 32; ++i)
        held[i] = mock.buffers[i].memory;
    drop_queue(queue);
    CHECK(!mock.contexts && !mock.paging_queues && mock.allocations == 32 &&
          mock.mappings == 32 && !mock.unmap_calls && !mock.deallocate_calls &&
          !mock.bad_call);
    for (int i = 0; i < 32; ++i) {
        CHECK(!memory_is_free(held[i]));
        VirtualFree(held[i], 0, MEM_RELEASE);
    }
    const BYTE *memory;

    /* Destroying a queue whose GPU stopped waits, then reports it. */
    mock_reset(MOCK_GPU_HELD);
    CHECK(!open_test_device(funcs, adapter, 1));
    CHECK(make_queue(&queue) == S_OK);
    osvgpu_d3d12_wait_ms = 150;
    execute_one(queue, list); /* a list of the old device records nothing of it */
    CHECK(mock.submit_calls == 1 && !mock.errors);
    memory = mock.buffers[0].memory;
    start = GetTickCount64();
    drop_queue(queue);
    waited = GetTickCount64() - start;
    CHECK(waited >= 100 && waited < 5000 && mock.errors == 1 &&
          mock.error == D3DDDIERR_DEVICEREMOVED && !mock.deallocate_calls &&
          !mock.unmap_calls && !mock.contexts && !memory_is_free(memory));
    VirtualFree((void *)memory, 0, MEM_RELEASE);

    /* The second of three submissions is refused: the third is not made. */
    mock_reset(MOCK_GPU_AT_ONCE);
    mock.fail_submit_at = 2;
    CHECK(!open_test_device(funcs, adapter, 1));
    CHECK(make_queue(&queue) == S_OK);
    for (int i = 0; i < 3; ++i) {
        CHECK(make_list(&lists[i]) == S_OK);
        reset_list(lists[i]);
        write_word(lists[i], i, 50 + i);
        list_funcs.pfnCloseCommandList(lists[i]);
    }
    queue_funcs.pfnExecuteCommandLists(queue, 3, lists);
    CHECK(mock.submit_calls == 2 && mock.errors == 1 &&
          mock.error == D3DDDIERR_DEVICEREMOVED);
    CHECK(mock.target[0] == 50 && !mock.target[1] && !mock.target[2]);
    start = GetTickCount64();
    drop_queue(queue); /* what was accepted had completed */
    CHECK(GetTickCount64() - start < 5000 && nothing_left() && !mock.bad_call &&
          mock.errors == 1);
    for (int i = 0; i < 3; ++i)
        free(lists[i].pDrvPrivate);
    free(list.pDrvPrivate);
    return 0;
}

/* Runs `list`, which must not reach the GPU, on a fresh device's queue. */
static int check_list_is_not_run(const D3D12DDI_ADAPTERFUNCS *funcs,
    D3D12DDI_HADAPTER adapter, D3D12DDI_HCOMMANDLIST *list)
{
    D3D12DDI_HCOMMANDQUEUE queue;
    CHECK(make_queue(&queue) == S_OK);
    const int errors = mock.errors, submits = mock.submit_calls;
    execute_one(queue, *list);
    CHECK(mock.submit_calls == submits && mock.errors == errors + 1 &&
          mock.error == D3DDDIERR_DEVICEREMOVED);
    drop_queue(queue);
    CHECK(nothing_left() && !mock.bad_call);
    /* This submission removed the device. Its list and recorder cannot be
     * used with the replacement device's callbacks. */
    device_funcs.pfnDestroyCommandList(test_device, *list);
    free(list->pDrvPrivate);
    CHECK(!open_test_device(funcs, adapter, 1));
    CHECK(make_list(list) == S_OK);
    return 0;
}

static int check_lists(const D3D12DDI_ADAPTERFUNCS *funcs, D3D12DDI_HADAPTER adapter)
{
    D3D12DDI_HCOMMANDLIST list;
    mock_reset(MOCK_GPU_AT_ONCE);
    CHECK(!open_test_device(funcs, adapter, 1));

    D3D12DDIARG_CREATE_COMMAND_LIST_0040 args = {
        .Type = D3D12DDI_COMMAND_LIST_TYPE_BUNDLE, .QueueFlags = DIRECT_FLAGS};
    CHECK(make_list_with(&args, &list) == E_NOTIMPL);
    free(list.pDrvPrivate);
    args = (D3D12DDIARG_CREATE_COMMAND_LIST_0040){.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_PAGING};
    CHECK(make_list_with(&args, &list) == E_NOTIMPL);
    free(list.pDrvPrivate);
    args = (D3D12DDIARG_CREATE_COMMAND_LIST_0040){.QueueFlags = DIRECT_FLAGS, .NodeMask = 2};
    CHECK(make_list_with(&args, &list) == E_INVALIDARG);
    free(list.pDrvPrivate);
    CHECK(make_list(&list) == S_OK);

    /* An initial recording has not been closed yet. */
    CHECK(!check_list_is_not_run(funcs, adapter, &list));
    /* Still recording. */
    reset_list(list);
    CHECK(!check_list_is_not_run(funcs, adapter, &list));

    /* Commands that are left out fail the list, once, and it is not run. */
    reset_list(list);
    write_word(list, 0, 1);
    mock.list_errors = 0;
    list_funcs.pfnDrawInstanced(list, 3, 1, 0, 0);
    CHECK(mock.list_errors == 1 && mock.list_error == E_NOTIMPL &&
          mock.error_list == MOCK_RT_LIST);
    list_funcs.pfnDispatch(list, 1, 1, 1);
    list_funcs.pfnResourceBarrier(list, 0, NULL);
    list_funcs.pfnCloseCommandList(list);
    CHECK(mock.list_errors == 1);
    CHECK(!check_list_is_not_run(funcs, adapter, &list));
    CHECK(!mock.target[0]);

    /* Reset clears the failure. */
    reset_list(list);
    list_funcs.pfnCloseCommandList(list);
    D3D12DDI_HCOMMANDQUEUE queue;
    device_funcs.pfnDestroyCommandList(test_device, list);
    free(list.pDrvPrivate);
    mock_reset(MOCK_GPU_AT_ONCE);
    CHECK(!open_test_device(funcs, adapter, 1));
    CHECK(make_queue(&queue) == S_OK);
    CHECK(make_list(&list) == S_OK);
    reset_list(list);
    list_funcs.pfnDrawInstanced(list, 3, 1, 0, 0);
    list_funcs.pfnCloseCommandList(list);
    reset_list(list);
    write_word(list, 4, 9);
    list_funcs.pfnCloseCommandList(list);
    execute_one(queue, list);
    CHECK(mock.list_errors == 1 && !mock.errors && mock.target[4] == 9);

    /* Parameters no host method can carry. */
    const D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 bad[] = {
        {MOCK_TARGET_ADDRESS + 2, 1}, {0, 1}, {0x10000000000ull, 1},
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        mock.list_errors = 0;
        reset_list(list);
        list_funcs.pfnWriteBufferImmediate(list, 1, &bad[i], NULL);
        CHECK(mock.list_errors == 1 && mock.list_error == E_INVALIDARG);
    }
    const D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 good = {MOCK_TARGET_ADDRESS, 1};
    const D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 mode =
        (D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032)3;
    mock.list_errors = 0;
    reset_list(list);
    list_funcs.pfnWriteBufferImmediate(list, 1, &good, &mode);
    CHECK(mock.list_errors == 1 && mock.list_error == E_INVALIDARG);
    mock.list_errors = 0;
    reset_list(list);
    list_funcs.pfnWriteBufferImmediate(list, 1, NULL, NULL);
    CHECK(mock.list_errors == 1 && mock.list_error == E_INVALIDARG);

    /* On a closed list, and a second Close. */
    reset_list(list);
    list_funcs.pfnCloseCommandList(list);
    mock.list_errors = 0;
    write_word(list, 0, 1);
    CHECK(mock.list_errors == 1 && mock.list_error == E_INVALIDARG);
    reset_list(list);
    list_funcs.pfnCloseCommandList(list);
    mock.list_errors = 0;
    list_funcs.pfnCloseCommandList(list);
    CHECK(mock.list_errors == 1 && mock.list_error == E_INVALIDARG);

    /* 818 writes of five words and the release fill a 16 KiB slot. */
    static D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 many[818];
    for (unsigned i = 0; i < 818; ++i)
        many[i] = (D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032){
            MOCK_TARGET_ADDRESS + i * 4ull, 1000 + i};
    mock.list_errors = 0;
    reset_list(list);
    list_funcs.pfnWriteBufferImmediate(list, 818, many, NULL);
    list_funcs.pfnCloseCommandList(list);
    const LONG at = mock.submitted;
    execute_one(queue, list);
    CHECK(!mock.list_errors && !mock.errors && mock.submissions[at].bytes == 16380 &&
          mock.target[0] == 1000 && mock.target[817] == 1817 && !mock.fault);
    reset_list(list);
    list_funcs.pfnWriteBufferImmediate(list, 818, many, NULL);
    CHECK(!mock.list_errors);
    list_funcs.pfnWriteBufferImmediate(list, 1, many, NULL);
    CHECK(mock.list_errors == 1 && mock.list_error == E_NOTIMPL);
    mock.list_errors = 0;
    reset_list(list);
    list_funcs.pfnWriteBufferImmediate(list, 0xffffffffu, many, NULL);
    CHECK(mock.list_errors == 1 && mock.list_error == E_NOTIMPL);

    /* A destroyed list and a handle that never held one are not executed. */
    reset_list(list);
    list_funcs.pfnCloseCommandList(list);
    device_funcs.pfnDestroyCommandList(test_device, list);
    drop_queue(queue);
    CHECK(nothing_left() && !mock.bad_call);
    CHECK(!check_list_is_not_run(funcs, adapter, &list));
    free(list.pDrvPrivate);
    return 0;
}

/* CopyBufferRegion (card #264). The buffers are pieces of mock_data at
 * MOCK_DATA_ADDRESS, represented as card #29 resources. */
struct mock_resource { UINT64 address, bytes, mapped; };
static struct osvgpu_d3d12_resource mock_resources[6];
static struct osvgpu_d3d12_heap_backing mock_resource_backings[6];

static D3D12DDIARG_BUFFER_PLACEMENT place(int resource, UINT64 offset)
{
    D3D12DDIARG_BUFFER_PLACEMENT placement;
    memset(&placement, 0, sizeof(placement));
    placement.BaseAddress.UMD.hResource.pDrvPrivate =
        resource < 0 ? NULL : &mock_resources[resource];
    placement.BaseAddress.UMD.Offset = offset;
    return placement;
}

static void copy_region(D3D12DDI_HCOMMANDLIST list, int dst, UINT64 dst_offset, int src,
    UINT64 src_offset, UINT64 bytes)
{
    list_funcs.pfnCopyBufferRegion(list, place(dst, dst_offset), place(src, src_offset), bytes);
}

static BYTE *resource_bytes(int resource)
{
    return mock_data + (mock_resource_backings[resource].address - MOCK_DATA_ADDRESS);
}

static BYTE pattern(UINT64 i)
{
    return (BYTE)(i * 13u + 1u);
}

/* A request that fails its list with `status` and nothing else. */
static int copy_refused(D3D12DDI_HCOMMANDLIST list, int dst, UINT64 dst_offset, int src,
    UINT64 src_offset, UINT64 bytes, HRESULT status)
{
    reset_list(list);
    mock.list_errors = 0;
    copy_region(list, dst, dst_offset, src, src_offset, bytes);
    CHECK(mock.list_errors == 1 && mock.list_error == status && !mock.errors);
    list_funcs.pfnCloseCommandList(list);
    return 0;
}

static void mock_bind_resources(const struct mock_resource *layout)
{
    for (size_t i = 0; i < ARRAYSIZE(mock_resources); ++i) {
        mock_resource_backings[i] = (struct osvgpu_d3d12_heap_backing){
            .device = osvgpu_d3d12_device_from(test_device),
            .address = layout[i].address, .bytes = layout[i].mapped,
        };
        mock_resources[i] = (struct osvgpu_d3d12_resource){
            .backing = &mock_resource_backings[i], .bytes = layout[i].bytes,
            .type = D3D12DDI_RT_BUFFER,
        };
    }
}

static int check_copies(const D3D12DDI_ADAPTERFUNCS *funcs, D3D12DDI_HADAPTER adapter)
{
    D3D12DDI_HCOMMANDQUEUE queue, second;
    D3D12DDI_HCOMMANDLIST list, other;
    const struct mock_resource layout[6] = {
        {MOCK_DATA_ADDRESS, 200000, 0x40000},           /* 0: source */
        {MOCK_DATA_ADDRESS + 0x40000, 200000, 0x30d80}, /* 1: mapped to 128 bytes past */
        {MOCK_DATA_ADDRESS + 0x71000, 1000, 0x1000},    /* 2 */
        {MOCK_DATA_ADDRESS + 0x72050, 64, 0x100},       /* 3: not 128-byte aligned */
        {MOCK_DATA_ADDRESS + 0x73000, 100, 100},        /* 4: mapped short of 128 */
        {0, 0, 0},                                      /* 5: not a buffer */
    };
    for (UINT i = 0; i < 0x40000; ++i)
        mock_data[i] = pattern(i);
    memset(mock_data + 0x40000, 0xee, MOCK_DATA_BYTES - 0x40000);

    /* Before the device has a queue it has not asked: a copy fails its list,
     * and the device stays. */
    mock_reset(MOCK_GPU_AT_ONCE);
    CHECK(!open_test_device(funcs, adapter, 1));
    mock_bind_resources(layout);
    CHECK(make_list(&list) == S_OK && make_list(&other) == S_OK);
    CHECK(!copy_refused(list, 1, 0, 0, 0, 64, E_NOTIMPL) && !mock.escape_calls);

    /* Asked once, by the first queue, naming its context. */
    CHECK(make_queue(&queue) == S_OK && mock.escape_calls == 1 &&
          mock.escape_context == (HANDLE)0x5001 && mock.twod_bound &&
          !mock.escape_devices[0]);
    CHECK(traced("D3D12 copy escape (hDevice NULL) call") == S_OK &&
          traced("D3D12 copy escape (hDevice NULL) packet status") == 0 &&
          traced("D3D12 copy escape (hDevice NULL) class") == OSVGPU_TWOD_CLASS &&
          traced("D3D12 copy escape (hDevice runtime) call") == ~0u &&
          traced("D3D12 copy object bound") == 1);
    CHECK(make_queue(&second) == S_OK && mock.escape_calls == 1 && !mock.bad_call);

    /* 1000 bytes from an odd source offset to an odd destination offset, then
     * a write. One submission: the copy's words, the write, the release. */
    reset_list(list);
    mock.list_errors = 0;
    copy_region(list, 1, 77, 0, 3, 1000);
    write_word(list, 0, 0x264);
    list_funcs.pfnCloseCommandList(list);
    CHECK(!mock.list_errors);
    LONG at = mock.submitted;
    execute_one(queue, list);
    CHECK(!mock.fault && !mock.errors && mock.copies == 1 && mock.copied_bytes == 1000 &&
          mock.target[0] == 0x264);
    CHECK(mock.submissions[at].bytes ==
          (OSVGPU_TWOD_COPY_DWORDS + 2u * OSVGPU_HOST_SEMA_DWORDS) * 4u);
    const UINT32 *words = (const UINT32 *)mock_translate(mock.submissions[at].address, 4);
    CHECK(words && words[0] == 0x20016000u && words[1] == OSVGPU_TWOD_CLASS);
    for (UINT i = 0; i < 0x30d80; ++i)
        CHECK(resource_bytes(1)[i] == (i >= 77 && i < 1077 ? pattern(i - 77 + 3) : 0xee));

    /* 200000 bytes, four pieces; nothing past the buffer is written. */
    reset_list(list);
    copy_region(list, 1, 0, 0, 0, 200000);
    list_funcs.pfnCloseCommandList(list);
    execute_one(queue, list);
    CHECK(!mock.fault && !mock.errors && !mock.list_errors && mock.copies == 5 &&
          mock.copied_bytes == 201000);
    CHECK(!memcmp(resource_bytes(1), resource_bytes(0), 200000));
    for (UINT i = 200000; i < MOCK_DATA_BYTES - 0x40000 && i < 0x31000; ++i)
        CHECK(resource_bytes(1)[i] == 0xee);

    /* Two lists in one call, the second reading what the first wrote; then
     * disjoint ranges of one buffer. */
    reset_list(list);
    copy_region(list, 2, 0, 0, 1000, 1000);
    list_funcs.pfnCloseCommandList(list);
    reset_list(other);
    copy_region(other, 1, 150000, 2, 0, 1000);
    copy_region(other, 1, 199000, 1, 150000, 1000);
    list_funcs.pfnCloseCommandList(other);
    const D3D12DDI_HCOMMANDLIST pair[2] = {list, other};
    queue_funcs.pfnExecuteCommandLists(queue, 2, pair);
    CHECK(!mock.fault && !mock.errors && !mock.list_errors && mock.copies == 8);
    CHECK(!memcmp(resource_bytes(1) + 150000, resource_bytes(0) + 1000, 1000) &&
          !memcmp(resource_bytes(1) + 199000, resource_bytes(0) + 1000, 1000));

    /* Requests that fail their list, and only their list. */
    CHECK(!copy_refused(list, 1, 0, 5, 0, 16, E_INVALIDARG));   /* not a buffer */
    CHECK(!copy_refused(list, -1, 0, 0, 0, 16, E_INVALIDARG));  /* no resource */
    CHECK(!copy_refused(list, 1, 199990, 0, 0, 11, E_INVALIDARG));
    CHECK(!copy_refused(list, 1, 0, 0, 199999, 2, E_INVALIDARG));
    CHECK(!copy_refused(list, 1, 200001, 0, 0, 0, E_INVALIDARG));
    CHECK(!copy_refused(list, 1, 0, 0, ~0ull, 2, E_INVALIDARG));
    CHECK(!copy_refused(list, 1, 500, 1, 0, 1000, E_INVALIDARG)); /* overlap */
    /* Overlapping over the whole range, though each of its two pieces is not:
     * only the device's own check sees it (review N1). */
    CHECK(!copy_refused(list, 1, 70000, 1, 0, 130000, E_INVALIDARG));
    CHECK(!copy_refused(list, 3, 0, 0, 0, 16, E_INVALIDARG));
    CHECK(!copy_refused(list, 0, 0, 3, 0, 16, E_INVALIDARG));
    CHECK(!copy_refused(list, 4, 0, 0, 0, 16, E_INVALIDARG));
    /* On a closed list. */
    reset_list(list);
    list_funcs.pfnCloseCommandList(list);
    mock.list_errors = 0;
    copy_region(list, 1, 0, 0, 0, 16);
    CHECK(mock.list_errors == 1 && mock.list_error == E_INVALIDARG);
    /* Nothing to copy records nothing: the submission is the release alone. */
    reset_list(list);
    mock.list_errors = 0;
    copy_region(list, 1, 0, 0, 0, 0);
    list_funcs.pfnCloseCommandList(list);
    at = mock.submitted;
    execute_one(queue, list);
    CHECK(!mock.list_errors && mock.submissions[at].bytes == OSVGPU_HOST_SEMA_DWORDS * 4u);
    /* Twenty 200000-byte copies (four pieces each) fit a list; the 21st does
     * not, and fails it without recording part of itself. */
    reset_list(list);
    mock.list_errors = 0;
    for (int i = 0; i < 20; ++i)
        copy_region(list, 1, 0, 0, 0, 200000);
    CHECK(!mock.list_errors);
    const UINT recorded = ((struct osvgpu_d3d12_list *)list.pDrvPrivate)->count;
    CHECK(recorded == 20u * 4u * OSVGPU_TWOD_COPY_DWORDS);
    copy_region(list, 1, 0, 0, 0, 200000);
    CHECK(mock.list_errors == 1 && mock.list_error == E_NOTIMPL &&
          ((struct osvgpu_d3d12_list *)list.pDrvPrivate)->count == recorded);
    list_funcs.pfnCloseCommandList(list);
    /* The device was never reported removed, and goes on working. */
    reset_list(list);
    write_word(list, 1, 0x2641);
    list_funcs.pfnCloseCommandList(list);
    execute_one(second, list);
    CHECK(mock.target[1] == 0x2641 && !mock.errors && !mock.fault && !mock.bad_call);
    device_funcs.pfnDestroyCommandList(test_device, list);
    device_funcs.pfnDestroyCommandList(test_device, other);
    free(list.pDrvPrivate);
    free(other.pDrvPrivate);
    drop_queue(second);
    drop_queue(queue);
    CHECK(nothing_left() && !mock.bad_call);

    /* The miniport refuses (the host refused the class), answers only in the
     * packet, or the runtime has no escape callback: queues are made as before,
     * the device is not asked again, a copy fails its list, and everything
     * else still runs. */
    const enum mock_copy refusals[] = {MOCK_COPY_REFUSE, MOCK_COPY_REFUSE_STATUS,
        MOCK_COPY_NO_CALLBACK, MOCK_COPY_RUNTIME_ADAPTER};
    for (unsigned k = 0; k < sizeof(refusals) / sizeof(*refusals); ++k) {
        mock_reset(MOCK_GPU_AT_ONCE);
        mock.copy = refusals[k];
        CHECK(!open_test_device(funcs, adapter, 1));
        mock_bind_resources(layout);
        CHECK(make_list(&list) == S_OK);
        CHECK(make_queue(&queue) == S_OK && make_queue(&second) == S_OK);
        CHECK(mock.escape_calls == (refusals[k] == MOCK_COPY_NO_CALLBACK ? 0 :
                  refusals[k] == MOCK_COPY_RUNTIME_ADAPTER ? 2 : 1) &&
              !mock.twod_bound && !mock.bad_call);
        CHECK(traced("D3D12 copy object bound") == 0);
        CHECK(!copy_refused(list, 1, 0, 0, 0, 64, E_NOTIMPL));
        /* A copy of nothing is still checked, and then records nothing, with
         * no object (review N5). */
        CHECK(!copy_refused(list, 1, 200001, 0, 0, 0, E_INVALIDARG));
        reset_list(list);
        mock.list_errors = 0;
        copy_region(list, 1, 0, 0, 0, 0);
        list_funcs.pfnCloseCommandList(list);
        LONG zero_at = mock.submitted;
        execute_one(queue, list);
        CHECK(!mock.list_errors && !mock.errors &&
              mock.submissions[zero_at].bytes == OSVGPU_HOST_SEMA_DWORDS * 4u);
        reset_list(list);
        write_word(list, 2, 0x2642);
        list_funcs.pfnCloseCommandList(list);
        execute_one(queue, list);
        CHECK(mock.target[2] == 0x2642 && !mock.errors && !mock.fault && !mock.copies);
        device_funcs.pfnDestroyCommandList(test_device, list);
        drop_queue(second);
        drop_queue(queue);
        CHECK(nothing_left() && !mock.bad_call);
        free(list.pDrvPrivate);
        /* What the trace says for each (review N2). */
        if (refusals[k] == MOCK_COPY_RUNTIME_ADAPTER)
            CHECK(traced("D3D12 copy escape (hDevice NULL) call") == (UINT)E_INVALIDARG &&
                  traced("D3D12 copy escape (hDevice runtime) call") == (UINT)E_INVALIDARG &&
                  traced("D3D12 copy escape (hDevice runtime) packet status") == 0 &&
                  !mock.escape_devices[0] && mock.escape_devices[1] == MOCK_RT_DEVICE);
        if (refusals[k] == MOCK_COPY_REFUSE)
            CHECK(traced("D3D12 copy escape (hDevice NULL) call") == (UINT)E_FAIL &&
                  traced("D3D12 copy escape (hDevice NULL) packet status") == 0xc0000001u &&
                  traced("D3D12 copy escape (hDevice runtime) call") == ~0u);
        if (refusals[k] == MOCK_COPY_REFUSE_STATUS)
            CHECK(traced("D3D12 copy escape (hDevice NULL) call") == S_OK &&
                  traced("D3D12 copy escape (hDevice NULL) packet status") == 0xc00000bbu &&
                  traced("D3D12 copy escape (hDevice runtime) call") == ~0u);
        if (refusals[k] == MOCK_COPY_NO_CALLBACK)
            CHECK(traced("D3D12 copy escape not made (no callback, adapter or context)") == 6 &&
                  traced("D3D12 copy escape (hDevice NULL) call") == ~0u);
    }

    /* A runtime that refuses hDevice NULL but takes its own device handle:
     * the second call binds the object, and the trace shows both. */
    mock_reset(MOCK_GPU_AT_ONCE);
    mock.copy = MOCK_COPY_RUNTIME_NULL_DEVICE;
    CHECK(!open_test_device(funcs, adapter, 1));
    mock_bind_resources(layout);
    CHECK(make_list(&list) == S_OK && make_queue(&queue) == S_OK);
    CHECK(mock.escape_calls == 2 && !mock.escape_devices[0] &&
          mock.escape_devices[1] == MOCK_RT_DEVICE && mock.twod_bound && !mock.bad_call);
    CHECK(traced("D3D12 copy escape (hDevice NULL) call") == (UINT)E_INVALIDARG &&
          traced("D3D12 copy escape (hDevice NULL) packet status") == 0 &&
          traced("D3D12 copy escape (hDevice runtime) call") == S_OK &&
          traced("D3D12 copy escape (hDevice runtime) class") == OSVGPU_TWOD_CLASS &&
          traced("D3D12 copy object bound") == 1);
    reset_list(list);
    mock.list_errors = 0;
    copy_region(list, 1, 0, 0, 0, 64);
    list_funcs.pfnCloseCommandList(list);
    execute_one(queue, list);
    CHECK(!mock.list_errors && !mock.errors && !mock.fault && mock.copies == 1);
    device_funcs.pfnDestroyCommandList(test_device, list);
    drop_queue(queue);
    CHECK(nothing_left() && !mock.bad_call);
    free(list.pDrvPrivate);
    return 0;
}

/* Card #29: the callbacks D3D12Core gave on the guest, where the core-layer
 * paging queue pair is NULL, and the queue flags it passed: 7 for a direct
 * queue, 6 for a compute queue and 4 for a copy queue. Each queue takes the
 * device's paging queue through the kernel callbacks, runs a list and an empty
 * list, and leaves nothing behind. */
static int check_guest_callbacks(const D3D12DDI_ADAPTERFUNCS *funcs,
    D3D12DDI_HADAPTER adapter)
{
    static const UINT kinds[3] = {
        D3D12DDI_COMMAND_QUEUE_FLAG_3D | D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE |
            D3D12DDI_COMMAND_QUEUE_FLAG_COPY,
        D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE | D3D12DDI_COMMAND_QUEUE_FLAG_COPY,
        D3D12DDI_COMMAND_QUEUE_FLAG_COPY,
    };
    D3D12DDI_HCOMMANDQUEUE queues[3];
    D3D12DDI_HCOMMANDLIST lists[3];
    mock_reset(MOCK_GPU_AT_ONCE);
    CHECK(!open_test_device(funcs, adapter, MOCK_GUEST_CALLBACKS));
    trace_refusal[0] = 0;
    for (int i = 0; i < 3; ++i) {
        const D3D12DDIARG_CREATECOMMANDQUEUE_0050 args = {
            .QueueFlags = (D3D12DDI_COMMAND_QUEUE_FLAGS)kinds[i], .NodeMask = 1};
        CHECK(make_queue_with(&args, &queues[i]) == S_OK);
        const D3D12DDIARG_CREATE_COMMAND_LIST_0040 list_args = {
            .Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
            .QueueFlags = (D3D12DDI_COMMAND_QUEUE_FLAGS)kinds[i], .NodeMask = 1};
        trace_pipeline[0] = 0;
        CHECK(make_list_with(&list_args, &lists[i]) == S_OK);
        CHECK(mock_selected_list == &list_funcs_alternate);
        for (int recording = 0; recording < 2; ++recording) {
            if (recording) {
                trace_pipeline[0] = 0;
                reset_list_with(lists[i], kinds[i]);
            }
            CHECK(i == 2 ? !trace_pipeline[0] : strstr(trace_pipeline, "handle=") != NULL);
            mock_selected_list->pfnCloseCommandList(lists[i]);
            CHECK(!mock.list_errors && trace_close_status == S_OK &&
                  !strcmp(trace_close, "D3D12 list Close"));
            execute_one(queues[i], lists[i]);
        }
    }
    CHECK(!trace_refusal[0] && mock.kernel_paging_calls == 3 && mock.paging_queues == 3 &&
          mock.contexts == 3 && mock.allocations == 3 && mock.mappings == 3 && !mock.bad_call);
    for (int i = 0; i < 3; ++i) {
        reset_list_with(lists[i], kinds[i]);
        write_word(lists[i], (UINT)i, 0x290 + (UINT32)i);
        list_funcs.pfnCloseCommandList(lists[i]);
        execute_one(queues[i], lists[i]);
        CHECK(mock.target[i] == 0x290 + (UINT32)i);
    }
    UINT64 fence_private = 0;
    D3D12DDIARG_FENCE_OPERATION fence = {.Fence = {&fence_private}, .Value = 0x100000003ull};
    queue_funcs.pfnSignalFence(queues[0], &fence);
    CHECK(fence.PhysicalAdapterMask == 1 && fence.Value == 0x100000003ull);
    fence.PhysicalAdapterMask = 0;
    queue_funcs.pfnWaitForFence(queues[2], &fence);
    CHECK(fence.PhysicalAdapterMask == 1 && fence.Fence.pDrvPrivate == &fence_private);
    queue_funcs.pfnWaitForFence((D3D12DDI_HCOMMANDQUEUE){0}, &fence);
    CHECK(!fence.PhysicalAdapterMask && !fence_private);
    CHECK(mock.submitted == 9 && !mock.fault && !mock.bad_call && !mock.errors &&
          !mock.list_errors);
    for (int i = 0; i < 3; ++i) {
        CHECK(mock.submissions[2 * i].context == mock.submissions[2 * i + 1].context &&
              mock.submissions[2 * i].context == mock.submissions[6 + i].context);
        device_funcs.pfnDestroyCommandList(test_device, lists[i]);
        free(lists[i].pDrvPrivate);
        drop_queue(queues[i]);
    }
    CHECK(nothing_left() && !mock.bad_call && !mock.errors);

    mock_reset(MOCK_GPU_AT_ONCE);
    CHECK(!open_test_device(funcs, adapter, MOCK_GUEST_CALLBACKS));
    const D3D12DDIARG_CREATECOMMANDQUEUE_0050 copy_queue = {.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_COPY};
    CHECK(make_queue_with(&copy_queue, &queues[2]) == S_OK);
    const D3D12DDIARG_CREATE_COMMAND_LIST_0040 copy_list = {
        .Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT, .QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_COPY,
    };
    const struct mock_resource copy_resources[6] = {
        {MOCK_DATA_ADDRESS, 128, 128}, {MOCK_DATA_ADDRESS + 128, 128, 128},
    };
    mock_bind_resources(copy_resources);
    memset(mock_data, 0x5a, 128);
    memset(mock_data + 128, 0xee, 128);
    CHECK(make_list_with(&copy_list, &lists[2]) == S_OK);
    copy_region(lists[2], 1, 0, 0, 0, 64);
    list_funcs.pfnCloseCommandList(lists[2]);
    execute_one(queues[2], lists[2]);
    CHECK(mock.submitted == 1 && mock.copies == 1 && !mock.fault &&
          !memcmp(mock_data, mock_data + 128, 64) && mock_data[192] == 0xee);
    device_funcs.pfnDestroyCommandList(test_device, lists[2]);
    free(lists[2].pDrvPrivate);
    CHECK(make_list(&lists[0]) == S_OK);
    list_funcs.pfnCloseCommandList(lists[0]);
    execute_one(queues[2], lists[0]);
    CHECK(mock.submitted == 1 && mock.errors == 1 && mock.error == D3DDDIERR_DEVICEREMOVED);
    device_funcs.pfnDestroyCommandList(test_device, lists[0]);
    free(lists[0].pDrvPrivate);
    drop_queue(queues[2]);
    CHECK(nothing_left() && !mock.bad_call);
    CHECK(!open_test_device(funcs, adapter, MOCK_GUEST_CALLBACKS));

    /* A failed kernel paging queue is reported as the callback's failure and
     * leaves nothing behind. */
    mock_reset(MOCK_GPU_AT_ONCE);
    mock.fail = MOCK_FAIL_PAGING_QUEUE;
    trace_refusal[0] = 0;
    CHECK(make_queue(&queues[0]) == E_OUTOFMEMORY && mock.kernel_paging_calls == 1);
    CHECK(!strcmp(trace_refusal, "D3D12 queue refused: not made"));
    CHECK(nothing_left() && !mock.bad_call && !mock.errors);
    drop_queue(queues[0]);

    /* With neither pair the queue is refused before the kernel is asked, as a
     * callback that is not there. */
    mock_reset(MOCK_GPU_AT_ONCE);
    CHECK(!open_test_device(funcs, adapter, MOCK_GUEST_NO_PAGING));
    trace_refusal[0] = 0;
    CHECK(make_queue(&queues[0]) == E_NOTIMPL && !mock.context_calls);
    CHECK(!strcmp(trace_refusal, "D3D12 queue refused: no paging queue callbacks"));
    drop_queue(queues[0]);

    /* Where the runtime gives both pairs the core layer's is used. */
    mock_reset(MOCK_GPU_AT_ONCE);
    CHECK(!open_test_device(funcs, adapter, MOCK_BOTH_PAGING));
    CHECK(make_queue(&queues[0]) == S_OK && !mock.kernel_paging_calls &&
          mock.paging_queues == 1);
    drop_queue(queues[0]);
    CHECK(nothing_left() && !mock.bad_call && !mock.errors && trace_lines > 0);
    return 0;
}

static BOOL rejected_list_call(D3D12DDI_HCOMMANDLIST list, SIZE_T offset)
{
    char expected[80];
    snprintf(expected, sizeof(expected), "D3D12 list Close first unsupported offset=0x%zx", offset);
    mock_selected_list->pfnCloseCommandList(list);
    return mock.list_errors == 1 && mock.list_error == E_NOTIMPL &&
        mock.error_list == MOCK_RT_LIST && trace_close_status == E_NOTIMPL &&
        !strcmp(trace_close, expected);
}

static int check_list_action_refusals(D3D12DDI_HCOMMANDLIST list)
{
    UINT64 storage = 0;
    D3D12DDI_HDESCRIPTORHEAP heap = {&storage};
    const D3D12DDI_HRESOURCE resource = {&storage};
    const D3D12DDI_VIEWPORT viewport = {0, 0, 16, 16, 0, 1};
    const D3D12DDI_RECT scissor = {0, 0, 16, 16};
    const FLOAT blend[4] = {1, 0, 0, 1};

    mock.list_errors = 0;
    reset_list(list);
    mock_selected_list->pfnSetDescriptorHeaps(list, 1, &heap);
    mock_selected_list->pfnSetPredication(list, resource, 0, D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
    mock_selected_list->pfnSetComputeRootSignature(list, dummy_root);
    mock_selected_list->pfnSetGraphicsRootSignature(list, dummy_root);
    mock_selected_list->pfnIaSetTopology(list, D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    mock_selected_list->pfnRsSetViewports(list, 1, &viewport);
    mock_selected_list->pfnRsSetScissorRects(list, 1, &scissor);
    mock_selected_list->pfnOmSetStencilRef(list, 1);
    mock_selected_list->pfnOmSetBlendFactor(list, blend);
    mock_selected_list->pfnCloseCommandList(list);
    CHECK(!mock.list_errors && trace_close_status == S_OK);

    reset_list(list);
    mock_selected_list->pfnSetPredication(list, resource, 0,
        D3D12DDI_PREDICATION_OP_EQUAL_ZERO);
    CHECK(!mock.list_errors);
    mock_selected_list->pfnCopyBufferRegion(list, (D3D12DDIARG_BUFFER_PLACEMENT){0},
        (D3D12DDIARG_BUFFER_PLACEMENT){0}, 4);
    CHECK(rejected_list_call(list, offsetof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0062,
        pfnCopyBufferRegion)));

    mock.list_errors = 0;
    reset_list(list);
    mock_selected_list->pfnSetProtectedResourceSession(list,
        (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){&storage});
    CHECK(!mock.list_errors);
    write_word(list, 0, 0x2909);
    CHECK(rejected_list_call(list, offsetof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0062,
        pfnWriteBufferImmediate)));

#define REJECT(member, ...) do { \
    mock.list_errors = 0; \
    reset_list(list); \
    CHECK(!mock.list_errors); \
    mock_selected_list->pfn##member(list, __VA_ARGS__); \
    CHECK(rejected_list_call(list, offsetof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0062, pfn##member))); \
} while (0)
    REJECT(Dispatch, 1, 1, 1);
    REJECT(ExecuteBundle, list);
    REJECT(ClearRenderTargetView, (D3D12DDI_CPU_DESCRIPTOR_HANDLE){0}, blend, 0, NULL);
    REJECT(ClearDepthStencilView, (D3D12DDI_CPU_DESCRIPTOR_HANDLE){0}, 1, 1, 0, 0, NULL);
    REJECT(ClearUnorderedAccessViewUint, (D3D12DDI_GPU_DESCRIPTOR_HANDLE){0},
        (D3D12DDI_CPU_DESCRIPTOR_HANDLE){0}, resource, (const UINT[4]){0}, 0, NULL);
    REJECT(ResourceCopy, resource, resource);
#if !OSVGPU_INTERNAL_D3D12_LINEAR_RESOURCES
    REJECT(CopyTextureRegion, NULL, (D3D12DDIARG_PLACED_RESOURCE){0}, 0, 0, 0,
        NULL, (D3D12DDIARG_PLACED_RESOURCE){0}, NULL);
#endif
    REJECT(AtomicCopyBufferRegion, (D3D12DDIARG_BUFFER_PLACEMENT){0},
        (D3D12DDIARG_BUFFER_PLACEMENT){0}, 4);
    REJECT(ResourceResolveSubresource, resource, 0, resource, 0, DXGI_FORMAT_UNKNOWN);
    REJECT(DiscardResource, resource, NULL);
#if OSVGPU_INTERNAL_D3D12_COMPUTE_STATE
    mock.list_errors = 0;
    reset_list(list);
    mock_selected_list->pfnResourceBarrier(list, 1, &(const D3D12DDIARG_RESOURCE_BARRIER_0022){
        .Type = D3D12DDI_RESOURCE_BARRIER_TYPE_UAV});
    mock_selected_list->pfnCloseCommandList(list);
    CHECK(!mock.list_errors && trace_close_status == S_OK);
#else
    REJECT(ResourceBarrier, 1, &(const D3D12DDIARG_RESOURCE_BARRIER_0022){
        .Type = D3D12DDI_RESOURCE_BARRIER_TYPE_UAV});
#endif
    mock.list_errors = 0;
    reset_list(list);
    mock_selected_list->pfnResourceBarrier(list, 1, &(const D3D12DDIARG_RESOURCE_BARRIER_0022){0});
    mock_selected_list->pfnCloseCommandList(list);
    CHECK(mock.list_errors == 1 && mock.list_error == E_INVALIDARG &&
          trace_close_status == E_INVALIDARG);
    mock.list_errors = 0;
    reset_list(list);
    D3D12DDIARG_RESOURCE_BARRIER_0022 transition = {
        .Type = D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {resource, 0, D3D12DDI_RESOURCE_STATE_COPY_DEST, D3D12DDI_RESOURCE_STATE_COPY_SOURCE},
    };
    struct osvgpu_d3d12_list *recorded = list.pDrvPrivate;
    const LONG copy = recorded->device->copy;
    recorded->device->copy = 0;
    mock_selected_list->pfnResourceBarrier(list, 1, &transition);
    mock_selected_list->pfnCloseCommandList(list);
    CHECK(mock.list_errors == 1 && trace_close_status == E_NOTIMPL);
    mock.list_errors = 0;
    reset_list(list);
    recorded->device->copy = OSVGPU_D3D12_COPY_BOUND;
    transition.Transition.StateBefore = D3D12DDI_RESOURCE_STATE_COMMON;
    transition.Transition.StateAfter = D3D12DDI_RESOURCE_STATE_RENDER_TARGET;
    mock_selected_list->pfnResourceBarrier(list, 1, &transition);
    transition.Transition.StateBefore = D3D12DDI_RESOURCE_STATE_RENDER_TARGET;
    transition.Transition.StateAfter = D3D12DDI_RESOURCE_STATE_COPY_SOURCE;
    mock_selected_list->pfnResourceBarrier(list, 1, &transition);
    recorded->device->copy = copy;
    mock_selected_list->pfnCloseCommandList(list);
    CHECK(!mock.list_errors && trace_close_status == S_OK && recorded->count == 8);
    REJECT(Blt, NULL);
    mock.list_errors = 0;
    reset_list(list);
    mock_selected_list->pfnPresent(list, (D3D12DDI_HCOMMANDQUEUE){0}, NULL, NULL, NULL, NULL);
    CHECK(mock.list_errors == 1 && mock.list_error == E_INVALIDARG);
    mock.list_errors = 0;
    reset_list(list);
    mock_selected_list->pfnBeginQuery(list, (D3D12DDI_HQUERYHEAP){0}, D3D12DDI_QUERY_TYPE_OCCLUSION, 0);
    CHECK(mock.list_errors == 1 && mock.list_error == E_INVALIDARG);
    REJECT(DispatchRays, NULL);
    REJECT(InitializeMetaCommand, (D3D12DDI_HMETACOMMAND_0052){0}, NULL, 0);
#undef REJECT

    mock.list_errors = 0;
    reset_list(list);
    return 0;
}

static int check_empty_list_dispatch(const D3D12DDI_ADAPTERFUNCS *funcs,
    D3D12DDI_HADAPTER adapter)
{
    mock_reset(MOCK_GPU_AT_ONCE);
    mock_selected_list = NULL;
    CHECK(!open_test_device(funcs, adapter, MOCK_GUEST_CALLBACKS));
    D3D12DDI_HCOMMANDQUEUE queue;
    CHECK(make_queue(&queue) == S_OK);

    const D3D12DDIARG_CREATE_COMMAND_POOL_0040 pool_args = {0};
    D3D12DDI_HCOMMANDPOOL_0040 pool = {calloc(1,
        device_funcs.pfnCalcPrivateCommandPoolSize(test_device, &pool_args))};
    CHECK(pool.pDrvPrivate && device_funcs.pfnCreateCommandPool(test_device, &pool_args, pool) == S_OK);

    D3D12DDI_HCOMMANDLIST list;
    CHECK(make_list(&list) == S_OK);
    /* The selector must pick the most recently filled table. */
    CHECK(mock_selected_list == &list_funcs_alternate && !mock.bad_call);
    {
        /* The runtime dummy PSO (CreateCommandList docs: "If it is nullptr, then the
         * runtime sets a dummy initial pipeline state"), made through our own
         * CreatePipelineState at device creation as trial 2906 shows (two
         * DestroyPipelineState at 0x118 on teardown). Its handle is never NULL. */
        const D3D12DDIARG_CREATE_PIPELINE_STATE_0033 pso_args = {0};
        const SIZE_T pso_size = device_funcs.pfnCalcPrivatePipelineStateSize(test_device, &pso_args);
        D3D12DDI_HPIPELINESTATE pso = {calloc(1, pso_size ? pso_size : 1)};
        CHECK(pso.pDrvPrivate && device_funcs.pfnCreatePipelineState(test_device, &pso_args, pso,
            (D3D12DDI_HRTPIPELINESTATE){(void *)0x4444}) == S_OK);
        mock_selected_list->pfnSetPipelineState(list, pso);
        mock_selected_list->pfnCloseCommandList(list);
        CHECK(!mock.list_errors && trace_close_status == S_OK);
        reset_list(list);
        device_funcs.pfnDestroyPipelineState(test_device, pso);
        free(pso.pDrvPrivate);
    }
    mock_selected_list->pfnSetMarker(list, 1);
    mock_selected_list->pfnSetDescriptorHeaps(list, 0, NULL);
    mock_selected_list->pfnSetPredication(list, (D3D12DDI_HRESOURCE){0}, 0, 0);
    mock_selected_list->pfnSetComputeRootSignature(list, (D3D12DDI_HROOTSIGNATURE){0});
    mock_selected_list->pfnSetGraphicsRootSignature(list, (D3D12DDI_HROOTSIGNATURE){0});
    mock_selected_list->pfnClearRootArguments(list);
    mock_selected_list->pfnIaSetTopology(list, 0);
    mock_selected_list->pfnRsSetViewports(list, 0, NULL);
    mock_selected_list->pfnRsSetScissorRects(list, 0, NULL);
    mock_selected_list->pfnOmSetBlendFactor(list, (const FLOAT[4]){0});
    mock_selected_list->pfnOmSetStencilRef(list, 0);
    mock_selected_list->pfnCloseCommandList(list);
    CHECK(!mock.list_errors && trace_close_status == S_OK);

    _Static_assert(offsetof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0062, pfnSetPipelineState) ==
        0xe8, "trial 2906 SetPipelineState slot");
    reset_list(list);
    const UINT64 unknown_pso = 0;
    mock_selected_list->pfnSetPipelineState(list,
        (D3D12DDI_HPIPELINESTATE){(void *)&unknown_pso});
    CHECK(!mock.list_errors && strstr(trace_pipeline, "handle="));
    mock_selected_list->pfnSetPipelineState(list, dummy_graphics);
    mock_selected_list->pfnDrawInstanced(list, 3, 1, 0, 0);
    CHECK(mock.list_errors == 1 && mock.list_error == E_NOTIMPL &&
          mock.error_list == MOCK_RT_LIST && !mock.errors);

    /* A real runtime skips this DDI after an error. Call it to check diagnostics. */
    mock_selected_list->pfnCloseCommandList(list);
    char draw_close[80];
    snprintf(draw_close, sizeof(draw_close), "D3D12 list Close first unsupported offset=0x%zx",
        offsetof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0062, pfnDrawInstanced));
    CHECK(!strcmp(trace_close, draw_close) &&
          trace_close_status == E_NOTIMPL && mock.list_errors == 1);
    D3D12DDI_HCOMMANDQUEUE another_queue;
    CHECK(make_queue(&another_queue) == S_OK);
    drop_queue(another_queue);
    mock.list_errors = 0;

    reset_list(list);
    mock_selected_list->pfnSetPipelineState(list, (D3D12DDI_HPIPELINESTATE){0});
    mock_selected_list->pfnCloseCommandList(list);
    CHECK(!strcmp(trace_close, "D3D12 list Close") && trace_close_status == S_OK);
    execute_one(queue, list);
    D3D12DDIARG_FENCE_OPERATION fence = {.Value = 1};
    queue_funcs.pfnSignalFence(queue, &fence);
    CHECK(fence.PhysicalAdapterMask == 1);
    fence.PhysicalAdapterMask = 0;
    queue_funcs.pfnWaitForFence(queue, &fence);
    CHECK(fence.PhysicalAdapterMask == 1 && fence.Value == 1);
    CHECK(mock.submit_calls == 1 && !mock.errors && !mock.list_errors && !mock.bad_call);

    CHECK(osvgpu_d3d12_list_from(list)->executable);
    mock_selected_list->pfnDrawInstanced(list, 3, 1, 0, 0);
    CHECK(mock.list_errors == 1 && !osvgpu_d3d12_list_from(list)->executable);
    CHECK(!check_list_action_refusals(list));

    device_funcs.pfnDestroyCommandList(test_device, list);
    device_funcs.pfnDestroyCommandPool(test_device, pool);
    free(list.pDrvPrivate);
    free(pool.pDrvPrivate);
    drop_queue(queue);
    CHECK(nothing_left());

    /* A later device on the same adapter can get a different handle. */
    close_test_device(funcs);
    mock_reset(MOCK_GPU_AT_ONCE);
    mock_selected_list = NULL;
    CHECK(!open_test_device(funcs, adapter, MOCK_GUEST_CALLBACKS));
    CHECK(funcs->pfnFillDDITable(adapter, D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D, &list_funcs,
        sizeof(list_funcs), 0, (D3D12DDI_HRTTABLE){(HANDLE)0x398}) == S_OK);
    CHECK(make_list(&list) == S_OK);
    CHECK(mock_selected_list == &list_funcs && !mock.bad_call);
    device_funcs.pfnDestroyCommandList(test_device, list);
    free(list.pDrvPrivate);
    close_test_device(funcs);
    return 0;
}

#if OSVGPU_INTERNAL_D3D12_COMPUTE_STATE
static int check_compute_state(const D3D12DDI_ADAPTERFUNCS *funcs, D3D12DDI_HADAPTER adapter)
{
    mock_reset(MOCK_GPU_AT_ONCE);
    CHECK(!open_test_device(funcs, adapter, MOCK_GUEST_CALLBACKS));
    D3D12DDI_ROOT_PARAMETER_0013 params[] = {
        {.ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV},
        {.ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_SRV},
        {.ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_CBV},
    };
    const D3D12DDI_ROOT_SIGNATURE_0013 root_desc = {
        .NumParameters = ARRAYSIZE(params), .pRootParameters = params,
    };
    const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013 root_args = {
        .Version = D3D12DDI_ROOT_SIGNATURE_VERSION_1_1, .pRootSignature_1_1 = &root_desc,
    };
    D3D12DDI_HROOTSIGNATURE root = {calloc(1, device_funcs.pfnCalcPrivateRootSignatureSize(
        test_device, &root_args))};
    CHECK(root.pDrvPrivate && device_funcs.pfnCreateRootSignature(test_device, &root_args, root) == S_OK);
    params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_CBV;

    const UINT tokens[] = {0x00050050, 7, 0x0400009b, 1, 1, 1, 0x0100003e};
    const D3D12DDIARG_CREATE_SHADER_0026 shader_args = {.hRootSignature = root, .pShaderCode = tokens};
    const SIZE_T bytes = device_funcs.pfnCalcPrivateShaderSize(test_device, &shader_args);
    D3D12DDI_HSHADER shader = {calloc(1, bytes)};
    CHECK(shader.pDrvPrivate);
    device_funcs.pfnCreateComputeShader(test_device, &shader_args, shader);
    const D3D12DDIARG_CREATE_PIPELINE_STATE_0033 pso_args = {.hComputeShader = shader, .hRootSignature = root};
    D3D12DDI_HPIPELINESTATE pso = {calloc(1, device_funcs.pfnCalcPrivatePipelineStateSize(
        test_device, &pso_args))};
    CHECK(pso.pDrvPrivate && device_funcs.pfnCreatePipelineState(test_device, &pso_args, pso,
        (D3D12DDI_HRTPIPELINESTATE){0}) == S_OK);
    memset(shader.pDrvPrivate, 0, bytes);
    const struct osvgpu_d3d12_pipeline *saved = pso.pDrvPrivate;
    CHECK(saved->compute_bytes == sizeof(tokens) && !memcmp(saved->shaders, tokens, sizeof(tokens)));
    puts("PASS D3D12 compute PSO owns the shader bytecode");

    const struct mock_resource layout[6] = {
        {MOCK_DATA_ADDRESS, 128, 128}, {MOCK_DATA_ADDRESS + 128, 128, 128},
        {MOCK_DATA_ADDRESS + 256, 128, 128}, {MOCK_DATA_ADDRESS + 384, 128, 128},
    };
    mock_bind_resources(layout);
    const UINT expected[] = {2,4,6,8};
    memcpy(resource_bytes(0), expected, sizeof(expected));
    const D3D12DDI_COMMAND_QUEUE_FLAGS types[] = {DIRECT_FLAGS,
        D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE | D3D12DDI_COMMAND_QUEUE_FLAG_COPY,
        D3D12DDI_COMMAND_QUEUE_FLAG_COPY};
    D3D12DDI_HCOMMANDQUEUE queue[3];
    D3D12DDI_HCOMMANDLIST command[3];
    for (UINT i = 0; i < 3; ++i) {
        CHECK(make_queue_with(&(D3D12DDIARG_CREATECOMMANDQUEUE_0050){.QueueFlags = types[i]}, &queue[i]) == S_OK);
        CHECK(make_list_with(&(D3D12DDIARG_CREATE_COMMAND_LIST_0040){
            .Type = D3D12DDI_COMMAND_LIST_TYPE_DIRECT, .QueueFlags = types[i]}, &command[i]) == S_OK);
    }
    D3D12DDIARG_RESOURCE_BARRIER_0022 barrier = {.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION};
    barrier.Transition.hResource = place(1, 0).BaseAddress.UMD.hResource;
    barrier.Transition.StateBefore = D3D12DDI_RESOURCE_STATE_COMMON;
    barrier.Transition.StateAfter = D3D12DDI_RESOURCE_STATE_COPY_DEST;
    list_funcs.pfnResourceBarrier(command[0], 1, &barrier);
    copy_region(command[0], 1, 0, 0, 0, sizeof(expected));
    barrier.Transition.StateBefore = D3D12DDI_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter = D3D12DDI_RESOURCE_STATE_COMMON;
    list_funcs.pfnResourceBarrier(command[0], 1, &barrier);
    copy_region(command[1], 2, 0, 1, 0, sizeof(expected));
    copy_region(command[2], 3, 0, 2, 0, sizeof(expected));
    for (UINT i = 0; i < 3; ++i) {
        list_funcs.pfnCloseCommandList(command[i]);
        CHECK(trace_close_status == S_OK && !mock.list_errors);
        execute_one(queue[i], command[i]);
        D3D12DDIARG_FENCE_OPERATION fence = {.Value = i + 1u};
        queue_funcs.pfnSignalFence(queue[i], &fence);
        CHECK(fence.PhysicalAdapterMask == 1 && fence.Value == i + 1u);
        if (i + 1 < 3) {
            fence.PhysicalAdapterMask = 0;
            queue_funcs.pfnWaitForFence(queue[i+1], &fence);
            CHECK(fence.PhysicalAdapterMask == 1 && fence.Value == i + 1u);
        }
    }
    CHECK(mock.copies == 3 && !mock.fault && !mock.errors &&
        !memcmp(expected, resource_bytes(3), sizeof(expected)));
    puts("PASS D3D12 direct-compute-copy stand-in readback and fence masks");

    reset_list_with(command[1], types[1]);
    list_funcs.pfnSetComputeRootSignature(command[1], root);
    list_funcs.pfnSetPipelineState(command[1], pso);
    list_funcs.pfnSetComputeRootUnorderedAccessView(command[1], 0, MOCK_DATA_ADDRESS + 128);
    list_funcs.pfnSetComputeRootShaderResourceView(command[1], 1, MOCK_DATA_ADDRESS);
    list_funcs.pfnSetComputeRootConstantBufferView(command[1], 2, MOCK_DATA_ADDRESS + 256);
    struct osvgpu_d3d12_list *state = command[1].pDrvPrivate;
    list_funcs.pfnSetComputeRootSignature(command[1], root);
    CHECK(state->compute_address[0] == MOCK_DATA_ADDRESS + 128 &&
        state->compute_address[1] == MOCK_DATA_ADDRESS &&
        state->compute_address[2] == MOCK_DATA_ADDRESS + 256);
    list_funcs.pfnDispatch(command[1], 0, 1, 1);
    CHECK(!state->count && !mock.list_errors);
    list_funcs.pfnClearRootArguments(command[1]);
    CHECK(!state->compute_address[0] && !state->compute_address[1] && !state->compute_address[2]);
    list_funcs.pfnDispatch(command[1], 1, 1, 1);
    CHECK(mock.list_errors == 1 && mock.list_error == E_INVALIDARG);
    puts("PASS D3D12 UAV, SRV and CBV root recording, clearing and empty Dispatch");

    reset_list_with(command[1], types[1]);
    mock.list_errors = 0;
    const D3D12DDI_INDIRECT_ARGUMENT_DESC dispatch_arg = {.Type = D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH};
    const D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 signature_args = {
        .ByteStride = 16, .NumArgumentDescs = 1, .pArgumentDescs = &dispatch_arg,
    };
    D3D12DDI_HCOMMANDSIGNATURE sig = {calloc(1, device_funcs.pfnCalcPrivateCommandSignatureSize(
        test_device, &signature_args))};
    CHECK(sig.pDrvPrivate);
    CHECK(device_funcs.pfnCreateCommandSignature(test_device, &signature_args, sig) == S_OK);
    list_funcs.pfnExecuteIndirect(command[1], sig, 0, place(0, 0), place(-1, 0));
    CHECK(!mock.list_errors && !state->count);
    list_funcs.pfnSetComputeRootSignature(command[1], root);
    list_funcs.pfnSetPipelineState(command[1], pso);
    list_funcs.pfnSetComputeRootUnorderedAccessView(command[1], 0, MOCK_DATA_ADDRESS + 128);
    list_funcs.pfnSetComputeRootShaderResourceView(command[1], 1, MOCK_DATA_ADDRESS);
    list_funcs.pfnSetComputeRootConstantBufferView(command[1], 2, MOCK_DATA_ADDRESS + 256);
    list_funcs.pfnExecuteIndirect(command[1], sig, 1, place(0, 120), place(-1, 0));
    CHECK(mock.list_errors == 1 && mock.list_error == E_INVALIDARG && !state->count);
    device_funcs.pfnDestroyCommandSignature(test_device, sig);
    free(sig.pDrvPrivate);
    puts("PASS D3D12 dispatch-only signature, empty indirect and argument bounds");

    /* Two native-store packets and a following readback on the copy queue.
     * The stand-in interprets the QMD and the closed store template only. */
    reset_list_with(command[1], types[1]);
    reset_list_with(command[2], types[2]);
    mock.list_errors = 0;
    const UINT store_prefix[] = {
        0x00050050, 17, 0x0300009d, 0x0011e000, 0, 0x0400009b, 1, 1, 1,
        0x070000a6, 0x0011e012, 0, 0x4001, 12,
    };
    D3D12DDI_HSHADER store_shaders[2];
    D3D12DDI_HPIPELINESTATE store_pipelines[2];
    mock_resource_backings[2].address = MOCK_DATA_ADDRESS + 256;
    mock_resources[2].resource_flags |= D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
    osvgpu_d3d12_device_from(test_device)->buffers = &mock_resources[2];
    for (UINT i = 0; i < 2; ++i) {
        UINT code[17];
        memcpy(code, store_prefix, sizeof(store_prefix));
        code[14] = 0x4001; code[15] = i ? 23 : 19; code[16] = 0x0100003e;
        D3D12DDIARG_CREATE_SHADER_0026 args = {.hRootSignature = root, .pShaderCode = code};
        store_shaders[i].pDrvPrivate = calloc(1, device_funcs.pfnCalcPrivateShaderSize(test_device, &args));
        CHECK(store_shaders[i].pDrvPrivate);
        device_funcs.pfnCreateComputeShader(test_device, &args, store_shaders[i]);
        D3D12DDIARG_CREATE_PIPELINE_STATE_0033 pipeline = {
            .hRootSignature = root, .hComputeShader = store_shaders[i],
        };
        store_pipelines[i].pDrvPrivate = calloc(1, device_funcs.pfnCalcPrivatePipelineStateSize(
            test_device, &pipeline));
        CHECK(store_pipelines[i].pDrvPrivate);
        CHECK(device_funcs.pfnCreatePipelineState(test_device, &pipeline, store_pipelines[i],
            (D3D12DDI_HRTPIPELINESTATE){0}) == S_OK);
        CHECK(((struct osvgpu_d3d12_pipeline *)store_pipelines[i].pDrvPrivate)->static_store);
    }
    const D3D12DDIARG_RESOURCE_BARRIER_0022 uav = {.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_UAV,
        .UAV = {.hResource = {&mock_resources[2]}}};
    list_funcs.pfnSetComputeRootSignature(command[1], root);
    list_funcs.pfnSetComputeRootUnorderedAccessView(command[1], 0, MOCK_DATA_ADDRESS + 256);
    list_funcs.pfnSetComputeRootShaderResourceView(command[1], 1, MOCK_DATA_ADDRESS);
    list_funcs.pfnSetComputeRootConstantBufferView(command[1], 2, MOCK_DATA_ADDRESS + 256);
    list_funcs.pfnSetPipelineState(command[1], store_pipelines[0]);
    list_funcs.pfnDispatch(command[1], 1, 1, 1);
    list_funcs.pfnResourceBarrier(command[1], 1, &uav);
    list_funcs.pfnSetPipelineState(command[1], store_pipelines[1]);
    list_funcs.pfnDispatch(command[1], 1, 1, 1);
    list_funcs.pfnCloseCommandList(command[1]);
    CHECK(!mock.list_errors && state->dispatch_count == 2);
    execute_one(queue[1], command[1]);
    CHECK(!mock.fault && !mock.errors && mock.dispatches == 2);
    copy_region(command[2], 3, 0, 2, 0, sizeof(expected));
    list_funcs.pfnCloseCommandList(command[2]);
    execute_one(queue[2], command[2]);
    const UINT after[] = {2,4,6,23};
    CHECK(!mock.fault && !mock.errors && !memcmp(resource_bytes(3), after, sizeof(after)));
    puts("PASS D3D12 bounded DXBC Dispatch, UAV barrier and copy readback in the stand-in");
    for (UINT i = 0; i < 2; ++i) {
        device_funcs.pfnDestroyPipelineState(test_device, store_pipelines[i]);
        device_funcs.pfnDestroyShader(test_device, store_shaders[i]);
        free(store_pipelines[i].pDrvPrivate);
        free(store_shaders[i].pDrvPrivate);
    }
    osvgpu_d3d12_device_from(test_device)->buffers = NULL;

    for (UINT i = 0; i < 3; ++i) {
        device_funcs.pfnDestroyCommandList(test_device, command[i]);
        free(command[i].pDrvPrivate);
        drop_queue(queue[i]);
    }
    CHECK(nothing_left() && !mock.bad_call);
    device_funcs.pfnDestroyPipelineState(test_device, pso);
    device_funcs.pfnDestroyShader(test_device, shader);
    device_funcs.pfnDestroyRootSignature(test_device, root);
    free(pso.pDrvPrivate);
    free(shader.pDrvPrivate);
    free(root.pDrvPrivate);
    close_test_device(funcs);
    return 0;
}
#endif
