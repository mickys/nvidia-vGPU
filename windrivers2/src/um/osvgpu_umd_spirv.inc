/* Private offscreen qualification scoped to one synchronous runtime Draw. */
#include "osvgpu/spirv_graphics.h"

typedef int (*osvgpu_compile_pair_fn)(const struct osvgpu_spirv_request *,
    const struct osvgpu_spirv_request *, struct osvgpu_spirv_graphics *, char *, uint32_t);
typedef void (WINAPI *osvgpu_spirv_invoke_fn)(void *);

struct osvgpu_spirv_call {
    const struct osvgpu_spirv_request *vertex, *fragment;
    UINT64 expected_device, drawn_device;
    HRESULT status;
    BOOL consumed;
};

static SRWLOCK osvgpu_spirv_call_lock = SRWLOCK_INIT;
static DWORD osvgpu_spirv_call_thread;
static struct osvgpu_spirv_call *osvgpu_spirv_active_call;

/* Pending receipts live in runtime-owned devices and are unlinked before
 * teardown. A TLS generation prevents receipt claims by recycled thread IDs. */
static UINT64 osvgpu_spirv_next_device;
static __thread UINT64 osvgpu_spirv_receipt_thread;
static osvgpu_umd_device *osvgpu_spirv_pending_devices;

static void osvgpu_record_spirv_device(osvgpu_umd_device *device)
{
    AcquireSRWLockExclusive(&osvgpu_spirv_call_lock);
    if (osvgpu_spirv_next_device != UINT64_MAX) {
        device->spirv_device_id = ++osvgpu_spirv_next_device;
        if (!osvgpu_spirv_receipt_thread)
            osvgpu_spirv_receipt_thread = device->spirv_device_id;
        device->spirv_receipt_thread = osvgpu_spirv_receipt_thread;

        /* A surviving candidate stays ambiguous after its peer is destroyed. */
        for (osvgpu_umd_device *pending = osvgpu_spirv_pending_devices; pending;
             pending = pending->spirv_receipt_next) {
            if (pending->spirv_receipt_thread == device->spirv_receipt_thread) {
                pending->spirv_receipt_ambiguous = TRUE;
                device->spirv_receipt_ambiguous = TRUE;
            }
        }
        device->spirv_receipt_next = osvgpu_spirv_pending_devices;
        osvgpu_spirv_pending_devices = device;
    }
    ReleaseSRWLockExclusive(&osvgpu_spirv_call_lock);
}

/* Caller holds osvgpu_spirv_call_lock. */
static void osvgpu_unlink_spirv_receipt(osvgpu_umd_device **link)
{
    osvgpu_umd_device *pending = *link;
    *link = pending->spirv_receipt_next;
    pending->spirv_receipt_next = NULL;
    pending->spirv_receipt_thread = 0;
}

static void osvgpu_forget_spirv_device(osvgpu_umd_device *device)
{
    AcquireSRWLockExclusive(&osvgpu_spirv_call_lock);
    if (device->spirv_receipt_thread) {
        osvgpu_umd_device **link = &osvgpu_spirv_pending_devices;
        while (*link != device) link = &(*link)->spirv_receipt_next;
        osvgpu_unlink_spirv_receipt(link);
    }
    ReleaseSRWLockExclusive(&osvgpu_spirv_call_lock);
}

__declspec(dllexport) UINT64 WINAPI OsvgpuSpirvDeviceReceipt(void)
{
    const UINT64 thread = osvgpu_spirv_receipt_thread;
    if (!thread) return 0;

    UINT64 id = 0;
    AcquireSRWLockExclusive(&osvgpu_spirv_call_lock);
    osvgpu_umd_device **link = &osvgpu_spirv_pending_devices;
    while (*link) {
        osvgpu_umd_device *pending = *link;
        if (pending->spirv_receipt_thread == thread) {
            if (!pending->spirv_receipt_ambiguous) id = pending->spirv_device_id;
            osvgpu_unlink_spirv_receipt(link);
        } else {
            link = &pending->spirv_receipt_next;
        }
    }
    ReleaseSRWLockExclusive(&osvgpu_spirv_call_lock);
    return id;
}

__declspec(dllexport) HRESULT WINAPI OsvgpuQualifySpirvDraw(UINT64 expected_device,
    const struct osvgpu_spirv_request *vertex, const struct osvgpu_spirv_request *fragment,
    osvgpu_spirv_invoke_fn invoke, void *object, UINT64 *drawn_device)
{
    if (!drawn_device) return E_INVALIDARG;
    *drawn_device = 0;
    if (!expected_device || !vertex || !fragment || !invoke) return E_INVALIDARG;
    struct osvgpu_spirv_call call = {
        .vertex = vertex, .fragment = fragment, .expected_device = expected_device,
        .status = DXGI_ERROR_UNSUPPORTED,
    };
    AcquireSRWLockExclusive(&osvgpu_spirv_call_lock);
    if (osvgpu_spirv_active_call) {
        ReleaseSRWLockExclusive(&osvgpu_spirv_call_lock);
        return DXGI_ERROR_INVALID_CALL;
    }
    osvgpu_spirv_call_thread = GetCurrentThreadId();
    osvgpu_spirv_active_call = &call;
    ReleaseSRWLockExclusive(&osvgpu_spirv_call_lock);
    invoke(object);
    AcquireSRWLockExclusive(&osvgpu_spirv_call_lock);
    osvgpu_spirv_active_call = NULL;
    ReleaseSRWLockExclusive(&osvgpu_spirv_call_lock);
    if (call.status == S_OK) *drawn_device = call.drawn_device;
    return call.status;
}

static void osvgpu_release_spirv_programs(osvgpu_umd_device *device)
{
    if (!device->spirv_programs) return;
    for (UINT i = 0; i < 2; ++i) {
        osvgpu_umd_shader *shader = &device->spirv_programs[i];
        if (shader->program_resource.device)
            osvgpu_release_shader_allocation(shader);
    }
    HeapFree(GetProcessHeap(), 0, device->spirv_programs);
    device->spirv_programs = NULL;
}

static HRESULT osvgpu_submit_spirv_draw(osvgpu_umd_device *device,
    const struct osvgpu_spirv_call *call, UINT count, UINT first)
{
    const osvgpu_umd_rtv *view = device->render_targets[0];
    osvgpu_umd_resource *target = view ? view->resource : NULL;
    osvgpu_umd_resource *vertices = device->vertex_buffers[0];
    struct osvgpu_wddm_spirv_draw packet = {
        .magic = OSVGPU_WDDM_COMMAND_MAGIC,
        .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = sizeof(packet),
        .operation = OSVGPU_WDDM_COMMAND_SPIRV_DRAW,
        .state = {
            .scale = {0x41400000, 0x41000000, 0x3f800000}, /* 12, 8, 1 */
            .offset = {0x41600000, 0x41300000, 0}, /* 14, 11, 0 */
            .scissor = {3, 4, 25, 18},
            .vertex_count = 3,
            .stride = 16,
        },
    };
    if (!device->qualify_spirv || device->spirv_programs || !device->context_created ||
        count != 3 || first || device->render_target_count != 1 || device->depth_view ||
        device->topology != D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST ||
        !target || target->device != device || !target->allocated || view->layer || view->mip ||
        target->desc.flags || target->desc.format != DXGI_FORMAT_R8G8B8A8_UNORM ||
        target->desc.width != 32 || target->desc.height != 24 ||
        !vertices || vertices->device != device || !vertices->allocated ||
        vertices->desc.flags != OSVGPU_UMD_RESOURCE_BUFFER || vertices->desc.width != 48 ||
        device->vertex_offsets[0] || device->vertex_strides[0] != 16)
        return DXGI_ERROR_UNSUPPORTED;

    HRESULT status = osvgpu_submit_pending_render(device);
    if (FAILED(status)) return status;
    if (!device->command_buffer || device->command_buffer_size < sizeof(packet) ||
        !device->allocation_list || device->allocation_list_size < 4)
        return DXGI_ERROR_UNSUPPORTED;

    status = osvgpu_load_compiler(device);
    if (FAILED(status)) return status;
    const osvgpu_compile_pair_fn compile = (osvgpu_compile_pair_fn)(ULONG_PTR)
        GetProcAddress(device->compiler_module, "osvgpu_compiler_compile_spirv_graphics");
    if (!compile) return DXGI_ERROR_UNSUPPORTED;

    struct osvgpu_spirv_graphics pair = {
        .vertex = {.size = sizeof(pair.vertex), .abi = OSVGPU_COMPILER_ABI},
        .fragment = {.size = sizeof(pair.fragment), .abi = OSVGPU_COMPILER_ABI},
    };
    if (compile(call->vertex, call->fragment, &pair, NULL, 0))
        return E_INVALIDARG;
    status = E_OUTOFMEMORY;
    if (pair.vertex_inputs != 1) {
        status = DXGI_ERROR_UNSUPPORTED;
    } else {
        device->spirv_programs = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
            2 * sizeof(*device->spirv_programs));
        if (device->spirv_programs) {
            osvgpu_umd_shader *vs = &device->spirv_programs[0];
            osvgpu_umd_shader *fs = &device->spirv_programs[1];
            vs->device = fs->device = device;
            vs->program = pair.vertex;
            fs->program = pair.fragment;
            status = osvgpu_upload_shader(vs);
            if (SUCCEEDED(status)) status = osvgpu_upload_shader(fs);
            vs->program.code = fs->program.code = NULL;
        }
    }
    packet.vertex_bytes = pair.vertex.code_bytes;
    packet.fragment_bytes = pair.fragment.code_bytes;
    packet.vertex_gprs = pair.vertex.gprs;
    packet.fragment_gprs = pair.fragment.gprs;
    packet.vertex_inputs = pair.vertex_inputs;
    packet.vertex_outputs = pair.vertex_outputs;
    packet.fragment_inputs = pair.fragment_inputs;
    device->free_native(&pair.vertex);
    device->free_native(&pair.fragment);
    if (SUCCEEDED(status)) status = osvgpu_make_resource_resident(target);
    if (SUCCEEDED(status)) status = osvgpu_make_resource_resident(vertices);
    if (FAILED(status)) {
        osvgpu_release_spirv_programs(device);
        return status;
    }

    const D3DKMT_HANDLE allocations[] = {target->allocation,
        device->spirv_programs[0].program_resource.allocation,
        device->spirv_programs[1].program_resource.allocation, vertices->allocation};
    memset(device->allocation_list, 0, sizeof(device->allocation_list[0]) * ARRAYSIZE(allocations));
    for (UINT i = 0; i < ARRAYSIZE(allocations); ++i)
        device->allocation_list[i].hAllocation = allocations[i];
    device->allocation_list[0].WriteOperation = TRUE;
    memcpy(device->command_buffer, &packet, sizeof(packet));
    device->pending_command_bytes = sizeof(packet);
    device->pending_allocations = ARRAYSIZE(allocations);
    device->render_pending = TRUE;
    status = osvgpu_submit_pending_render(device);
    /* Once handed to RenderCb, retain program backing through device teardown,
     * including an ambiguous submission failure. Never retry this packet. */
    device->render_pending = FALSE;
    device->pending_command_bytes = device->pending_allocations = 0;
    return status;
}

static BOOL osvgpu_dispatch_spirv_draw(osvgpu_umd_device *device, UINT count, UINT first)
{
    AcquireSRWLockShared(&osvgpu_spirv_call_lock);
    struct osvgpu_spirv_call *call = GetCurrentThreadId() == osvgpu_spirv_call_thread &&
        osvgpu_spirv_active_call &&
        osvgpu_spirv_active_call->expected_device == device->spirv_device_id ?
        osvgpu_spirv_active_call : NULL;
    ReleaseSRWLockShared(&osvgpu_spirv_call_lock);
    if (!call) return FALSE;
    if (call->consumed) {
        call->status = DXGI_ERROR_INVALID_CALL;
        return TRUE;
    }
    call->consumed = TRUE;
    const HRESULT status = osvgpu_submit_spirv_draw(device, call, count, first);
    if (status == S_OK) call->drawn_device = device->spirv_device_id;
    if (call->status != DXGI_ERROR_INVALID_CALL) call->status = status;
    return TRUE;
}
