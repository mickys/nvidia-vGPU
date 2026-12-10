/* Private typed callback qualification. No public compute capability is exposed.
 * The scheduler does not yet accept COMPUTE_PREPARE; mock RenderCb validates
 * packet ownership and ordering without claiming GPU execution. */
#include "osvgpu/spirv_compute.h"
#define OSVGPU_COMPUTE_PROGRAM_MAGIC 0x4350474fu
struct osvgpu_umd_compute_program {
    UINT magic;
    osvgpu_umd_device *device;
    osvgpu_umd_resource *code_resource;
    struct osvgpu_spirv_compute compute;
#if OSVGPU_INTERNAL_D3D11_COMPUTE
    osvgpu_umd_compute_program *next;
    osvgpu_umd_resource production_code;
    struct osvgpu_spirv_compute_profile profile;
#endif
};

static void APIENTRY osvgpu_cs_set_uav_11(D3D10DDI_HDEVICE handle,
    UINT first, UINT count, const D3D11DDI_HUNORDEREDACCESSVIEW *views,
    const UINT *initial_counts)
{
    (void)initial_counts;
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device || !(device->public_compute || device->qualify_compute_prepare)) return;
    /* An empty update changes no slots; unbinding uses a NULL view in a nonempty range. */
    if (!count) return;
    const UINT slots = device->public_compute ? ARRAYSIZE(device->cs_uavs) : 1;
    if (first >= slots || count > slots - first || (!device->public_compute && !views)) {
        osvgpu_shader_error_at(device, E_INVALIDARG, __FILE__, __LINE__);
        return;
    }
    for (UINT i = 0; i < count; ++i) {
        osvgpu_umd_uav *view = views ? views[i].pDrvPrivate : NULL;
        if (!view) continue;
        osvgpu_umd_uav *owned = device->uav_list;
        while (owned && owned != view) owned = owned->next;
        if (!owned || view->device != device || !view->resource || !view->resource->allocated ||
            (device->public_compute ? view->format != DXGI_FORMAT_UNKNOWN ||
                view->resource->structured_stride != 4 : view->format != DXGI_FORMAT_R32_UINT)) {
            osvgpu_shader_error_at(device, E_INVALIDARG, __FILE__, __LINE__);
            return;
        }
    }
    for (UINT i = 0; i < count; ++i)
        device->cs_uavs[first + i] = views ? views[i].pDrvPrivate : NULL;
}

static void APIENTRY osvgpu_cs_set_shader_11(D3D10DDI_HDEVICE handle,
    D3D10DDI_HSHADER shader)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device || !device->qualify_compute_prepare) return;
    osvgpu_umd_compute_program *program = shader.pDrvPrivate;
    if (program && (program->magic != OSVGPU_COMPUTE_PROGRAM_MAGIC ||
                    program->device != device)) {
        osvgpu_shader_error_at(device, E_INVALIDARG, __FILE__, __LINE__);
        return;
    }
    device->cs_program = program;
}

static void APIENTRY osvgpu_cs_dispatch_11(D3D10DDI_HDEVICE handle,
    UINT x, UINT y, UINT z)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    /* A zero-sized grid has no work and must leave pending submissions alone. */
    if (!device || !device->qualify_compute_prepare || !x || !y || !z) return;
    osvgpu_umd_compute_program *shader = device->cs_program;
    osvgpu_umd_uav *view = device->cs_uavs[0];
    osvgpu_umd_resource *code = shader ? shader->code_resource : NULL;
    osvgpu_umd_resource *storage = view ? view->resource : NULL;
    const struct osvgpu_spirv_compute *compute = shader ? &shader->compute : NULL;
    struct osvgpu_wddm_compute_prepare packet = {0};
    if (!shader || !view || !code || !storage || !compute ||
        !code->allocated || !storage->allocated || code->device != device ||
        storage->device != device || code == storage ||
        code->desc.flags != OSVGPU_UMD_RESOURCE_BUFFER ||
        storage->desc.flags != OSVGPU_UMD_RESOURCE_BUFFER ||
        !code->allocation || !storage->allocation ||
        code->allocation == storage->allocation ||
        osvgpu_validate_spirv_compute_metadata(compute) ||
        compute->program.code_bytes > code->desc.width ||
        compute->program.code_bytes > code->desc.allocation_bytes ||
        x != 1 || y != 1 || z != 1 ||
        (UINT64)view->element_count * 4 < compute->storage_min_bytes ||
        (UINT64)view->first_element * 4 + (UINT64)view->element_count * 4 >
            storage->desc.width ||
        !device->context_created || !device->context ||
        !device->callbacks || !device->callbacks->pfnRenderCb) {
        osvgpu_shader_error_at(device, E_INVALIDARG, __FILE__, __LINE__);
        return;
    }
    HRESULT status = osvgpu_submit_pending_render(device);
    if (FAILED(status)) { osvgpu_shader_error_at(device, status, __FILE__, __LINE__); return; }
    /* RenderCb may rotate both pointers and capacities during the flush. */
    if (!device->command_buffer || device->command_buffer_size < sizeof(packet) ||
        !device->allocation_list || device->allocation_list_size < 2) {
        osvgpu_shader_error_at(device, E_INVALIDARG, __FILE__, __LINE__);
        return;
    }
    packet.magic = OSVGPU_WDDM_COMMAND_MAGIC;
    packet.version = OSVGPU_WDDM_COMMAND_VERSION;
    packet.size = sizeof(packet);
    packet.operation = OSVGPU_WDDM_COMMAND_COMPUTE_PREPARE;
    packet.code_bytes = compute->program.code_bytes;
    packet.gprs = compute->program.gprs;
    packet.storage_offset = compute->storage_offset;
    packet.storage_min_bytes = compute->storage_min_bytes;
    packet.first_element = view->first_element;
    packet.element_count = view->element_count;
    packet.format = view->format;
    packet.group_count[0] = x; packet.group_count[1] = y; packet.group_count[2] = z;
    /* As for every submission: resident, and marked as the GPU's, so that the
     * CPU takes a lock before it touches either again (osvgpu_cpu_owned). */
    status = osvgpu_make_resource_resident(code);
    if (SUCCEEDED(status)) status = osvgpu_make_resource_resident(storage);
    if (FAILED(status)) { osvgpu_shader_error_at(device, status, __FILE__, __LINE__); return; }
    memset(device->allocation_list, 0, 2 * sizeof(device->allocation_list[0]));
    device->allocation_list[0].hAllocation = code->allocation;
    device->allocation_list[1].hAllocation = storage->allocation;
    device->allocation_list[1].WriteOperation = TRUE;
    memcpy(device->command_buffer, &packet, sizeof(packet));
    device->pending_command_bytes = sizeof(packet);
    device->pending_allocations = 2;
    device->render_pending = TRUE;
    status = osvgpu_submit_pending_render(device);
    device->render_pending = FALSE;
    device->pending_command_bytes = device->pending_allocations = 0;
    if (FAILED(status)) osvgpu_shader_error_at(device, status, __FILE__, __LINE__);
}

static void APIENTRY osvgpu_cs_dispatch_indirect_11(D3D10DDI_HDEVICE handle,
    D3D10DDI_HRESOURCE arguments, UINT offset);

static inline void osvgpu_set_compute_prepare_callbacks_11(D3D11DDI_DEVICEFUNCS *funcs)
{
    funcs->pfnCsSetUnorderedAccessViews = osvgpu_cs_set_uav_11;
    funcs->pfnCsSetShader = osvgpu_cs_set_shader_11;
    funcs->pfnDispatch = osvgpu_cs_dispatch_11;
    funcs->pfnDispatchIndirect = osvgpu_cs_dispatch_indirect_11;
}
