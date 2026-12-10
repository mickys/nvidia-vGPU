/* Production 11.0 compute callbacks for the experimental typed UAV profile. */
#include "osvgpu/wddm_compute_general_protocol.h"

static BOOL osvgpu_d3d11_compute_capable(const osvgpu_umd_adapter *adapter)
{
    return adapter && (adapter->features4 & OSVGPU_UMD_FEATURE4_D3D11_COMPUTE) &&
        (adapter->adapter_info.features3 & OSVGPU_UMD_FEATURE3_ISOLATED_GENERAL_COMPUTE);
}

static BOOL osvgpu_d3d11_bind_compute(osvgpu_umd_device *device)
{
    osvgpu_escape_packet packet = {OSVGPU_ESCAPE_MAGIC, OSVGPU_ESCAPE_VERSION,
        OSVGPU_ESCAPE_BIND_COMPUTE_PROCESS, 0, {0}};
    D3DDDICB_ESCAPE request = {0};
    request.hDevice = device->runtime_device.handle;
    request.pPrivateDriverData = &packet;
    request.PrivateDriverDataSize = sizeof(packet);
    return SUCCEEDED(device->callbacks->pfnEscapeCb(device->adapter->runtime_adapter.handle,
        &request)) && !packet.status;
}

static SIZE_T APIENTRY osvgpu_calc_compute_size_11(D3D10DDI_HDEVICE handle,
    const UINT *code, const D3D10DDIARG_STAGE_IO_SIGNATURES *signatures)
{
    if (code && code[0] == 0x00050050u)
        return sizeof(osvgpu_umd_compute_program);
    return osvgpu_calc_shader_size(handle, code, signatures);
}

static void APIENTRY osvgpu_create_compute_11(D3D10DDI_HDEVICE handle,
    const UINT *code, D3D10DDI_HSHADER shader, D3D10DDI_HRTSHADER runtime)
{
    (void)runtime;
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device || !device->compute_bound) return;
    if (!shader.pDrvPrivate || !code || code[0] != 0x00050050u ||
        osvgpu_shader_validate_framing(code, code[1])) {
        osvgpu_shader_error_at(device, E_INVALIDARG, __FILE__, __LINE__);
        return;
    }
    osvgpu_umd_compute_program *state = shader.pDrvPrivate;
    memset(state, 0, sizeof(*state));
    struct osvgpu_spirv_compute_profile profile = {
        .size = sizeof(profile), .abi = OSVGPU_SPIRV_COMPUTE_IMAGE_PROFILE_ABI,
        .native.program = {.size = sizeof(profile.native.program), .abi = OSVGPU_COMPILER_ABI},
    };
    HRESULT status = osvgpu_load_compiler(device);
    if (FAILED(status)) goto failed;
    if (!device->compile_compute) {
        FARPROC entry = GetProcAddress(device->compiler_module, "osvgpu_compiler_compile_d3d11_compute");
        memcpy(&device->compile_compute, &entry, sizeof(device->compile_compute));
    }
    if (!device->compile_compute) {
        status = DXGI_ERROR_UNSUPPORTED;
        goto failed;
    }
    char error[256];
    const int result = device->compile_compute(code, code[1], &profile, error, sizeof(error));
    if (result) {
        status = result == OSVGPU_COMPILE_NOMEM ? E_OUTOFMEMORY : DXGI_ERROR_UNSUPPORTED;
        goto failed;
    }
    osvgpu_umd_resource *resource = &state->production_code;
    const UINT bytes = profile.native.program.code_bytes;
    status = E_INVALIDARG;
    if (!profile.native.program.code || !bytes || bytes > OSVGPU_COMPUTE_GENERAL_MAX_CODE_BYTES ||
        (bytes & 15u) || profile.storage_count > ARRAYSIZE(device->compute_uavs) ||
        profile.access_count > OSVGPU_SPIRV_COMPUTE_ACCESSES)
        goto failed;
    resource->pixels = VirtualAlloc(NULL, OSVGPU_PAGE_BYTES, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!resource->pixels) {
        status = E_OUTOFMEMORY;
        goto failed;
    }
    memcpy(resource->pixels, profile.native.program.code, bytes);
    resource->device = device;
    resource->desc = (osvgpu_umd_resource_desc){
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(resource->desc), .flags = OSVGPU_UMD_RESOURCE_BUFFER,
        .width = bytes, .height = 1, .pitch = bytes, .allocation_bytes = OSVGPU_PAGE_BYTES,
        .user_address = (UINT64)(ULONG_PTR)resource->pixels,
    };
    status = osvgpu_allocate_internal_buffer(resource);
    if (FAILED(status)) {
        osvgpu_release_internal_buffer(resource);
        goto failed;
    }
    struct osvgpu_compiled_program compiled = profile.native.program;
    device->free_native(&compiled);
    profile.native.program.code = NULL;
    state->profile = profile;
    state->next = device->compute_programs;
    device->compute_programs = state;
    return;
failed:
    if (profile.native.program.code)
        device->free_native(&profile.native.program);
    osvgpu_shader_error_at(device, status, __FILE__, __LINE__);
}

static void APIENTRY osvgpu_destroy_compute_11(D3D10DDI_HDEVICE handle,
    D3D10DDI_HSHADER shader)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device || !shader.pDrvPrivate) return;
    osvgpu_umd_compute_program **link = &device->compute_programs;
    while (*link && *link != shader.pDrvPrivate) link = &(*link)->next;
    if (!*link) {
        osvgpu_destroy_shader(handle, shader);
        return;
    }
    osvgpu_umd_compute_program *state = *link;
    *link = state->next;
    if (device->cs_program == state) device->cs_program = NULL;
    osvgpu_release_internal_buffer(&state->production_code);
    memset(state, 0, sizeof(*state));
}

static void APIENTRY osvgpu_bind_compute_shader_11(D3D10DDI_HDEVICE handle,
    D3D10DDI_HSHADER shader)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device) return;
    osvgpu_umd_compute_program *state = device->compute_programs;
    while (state && state != shader.pDrvPrivate) state = state->next;
    if (!state && shader.pDrvPrivate) {
        osvgpu_shader_error_at(device, E_INVALIDARG, __FILE__, __LINE__);
        return;
    }
    device->cs_program = state;
}

static void APIENTRY osvgpu_bind_compute_uavs_11(D3D10DDI_HDEVICE handle,
    UINT first, UINT count, const D3D11DDI_HUNORDEREDACCESSVIEW *views,
    const UINT *initial_counts)
{
    (void)initial_counts; /* Typed views have no structure counter. */
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device) return;
    if (!count) return;
    if (first >= ARRAYSIZE(device->compute_uavs) ||
        count > ARRAYSIZE(device->compute_uavs) - first || !views)
        goto invalid;
    osvgpu_umd_uav *checked[ARRAYSIZE(device->compute_uavs)] = {0};
    for (UINT i = 0; i < count; ++i) {
        if (!views[i].pDrvPrivate) continue;
        osvgpu_umd_uav *view = device->uav_list;
        while (view && view != views[i].pDrvPrivate) view = view->next;
        if (!view || !view->resource || view->format != DXGI_FORMAT_R32_UINT)
            goto invalid;
        checked[i] = view;
    }
    memcpy(device->compute_uavs + first, checked, count * sizeof(*checked));
    return;
invalid:
    osvgpu_shader_error_at(device, E_INVALIDARG, __FILE__, __LINE__);
}

static HRESULT osvgpu_dispatch_compute(osvgpu_umd_device *device, UINT x, UINT y, UINT z)
{
    if (!x || !y || !z || !device->cs_program) return S_OK;
    osvgpu_umd_compute_program *state = device->cs_program;
    const struct osvgpu_spirv_compute_profile *profile = &state->profile;
    const struct osvgpu_spirv_compute *shader = &profile->native;
    struct osvgpu_wddm_compute_general packet = {
        .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = OSVGPU_WDDM_COMPUTE_GENERAL_BASE_BYTES,
        .operation = OSVGPU_WDDM_COMMAND_COMPUTE_GENERAL,
        .code_bytes = shader->program.code_bytes, .gprs = shader->program.gprs,
        .shared_bytes = shader->shared_bytes, .barriers = shader->control_barriers,
        .local_bytes = shader->program.local_bytes, .grid = {x, y, z},
        .bindings = profile->storage_count,
    };
    memcpy(packet.local, shader->local_size, sizeof(packet.local));
    osvgpu_umd_resource *resources[ARRAYSIZE(device->compute_uavs) + 1] = {
        &state->production_code,
    };
    for (UINT i = 0; i < packet.bindings; ++i) {
        const UINT slot = profile->storage[i].binding;
        if (profile->storage[i].set || slot >= ARRAYSIZE(device->compute_uavs))
            return E_INVALIDARG;
        osvgpu_umd_uav *view = device->compute_uavs[slot];
        osvgpu_umd_resource *resource = view ? view->resource : NULL;
        if (!resource || !resource->allocated || !resource->allocation || resource->mapped)
            return E_INVALIDARG;
        /* The runtime normally resolves write hazards. Keep the allocation
         * list unique even when called directly through the DDI. */
        for (UINT j = 0; j <= i; ++j)
            if (resources[j]->allocation == resource->allocation)
                return E_INVALIDARG;
        resources[i + 1] = resource;
        UINT access = 0;
        for (UINT j = 0; j < profile->access_count; ++j)
            if (profile->accesses[j].slot == i) access |= profile->accesses[j].access;
        const BOOL texel = (access & OSVGPU_COMPUTE_IMAGE_TEXEL_BUFFER) != 0;
        if (texel != (resource->desc.flags == OSVGPU_UMD_RESOURCE_BUFFER) ||
            !(access & OSVGPU_SPIRV_COMPUTE_IMAGE))
            return E_INVALIDARG;
        packet.buffer[i] = (struct osvgpu_wddm_compute_binding){
            .offset = texel ? view->first_element * 4u : 0,
            .bytes = texel ? view->element_count * 4u : resource->desc.allocation_bytes,
            .access = access | (33u << OSVGPU_COMPUTE_IMAGE_FORMAT_SHIFT), /* R32ui */
        };
    }
    if (osvgpu_validate_wddm_compute_general(&packet, packet.size) != OSVGPU_OK)
        return E_INVALIDARG;
    HRESULT status = osvgpu_submit_pending_render(device);
    if (FAILED(status)) return status;
    const UINT count = packet.bindings + 1;
    if (!device->command_buffer || device->command_buffer_size < packet.size ||
        !device->allocation_list || device->allocation_list_size < count)
        return E_INVALIDARG;
    for (UINT i = 0; i < count; ++i) {
        status = osvgpu_make_resource_resident(resources[i]);
        if (FAILED(status)) return status;
    }
    memset(device->allocation_list, 0, count * sizeof(device->allocation_list[0]));
    for (UINT i = 0; i < count; ++i) {
        device->allocation_list[i].hAllocation = resources[i]->allocation;
        device->allocation_list[i].WriteOperation =
            i && (packet.buffer[i - 1].access & OSVGPU_SPIRV_COMPUTE_WRITE);
    }
    memcpy(device->command_buffer, &packet, packet.size);
    device->pending_command_bytes = packet.size;
    device->pending_allocations = count;
    device->render_pending = TRUE;
    status = osvgpu_submit_pending_render(device);
    device->render_pending = FALSE;
    device->pending_command_bytes = device->pending_allocations = 0;
    return status;
}

static void APIENTRY osvgpu_dispatch_compute_11(D3D10DDI_HDEVICE handle, UINT x, UINT y, UINT z)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device) return;
    const HRESULT status = osvgpu_dispatch_compute(device, x, y, z);
    if (FAILED(status)) osvgpu_shader_error_at(device, status, __FILE__, __LINE__);
}

static HRESULT osvgpu_read_indirect_args(osvgpu_umd_device *, D3D10DDI_HRESOURCE, UINT, void *, UINT);

static void APIENTRY osvgpu_dispatch_compute_indirect_11(D3D10DDI_HDEVICE handle,
    D3D10DDI_HRESOURCE arguments, UINT offset)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device) return;
    UINT grid[3];
    const HRESULT status = osvgpu_read_indirect_args(device, arguments, offset, grid, sizeof(grid));
    if (FAILED(status)) osvgpu_shader_error_at(device, status, __FILE__, __LINE__);
    else osvgpu_dispatch_compute_11(handle, grid[0], grid[1], grid[2]);
}

static void osvgpu_set_compute_general_callbacks_11(D3D11DDI_DEVICEFUNCS *funcs)
{
    funcs->pfnCalcPrivateShaderSize = osvgpu_calc_compute_size_11;
    funcs->pfnCreateComputeShader = osvgpu_create_compute_11;
    funcs->pfnDestroyShader = osvgpu_destroy_compute_11;
    funcs->pfnCsSetShader = osvgpu_bind_compute_shader_11;
    funcs->pfnCsSetUnorderedAccessViews = osvgpu_bind_compute_uavs_11;
    funcs->pfnDispatch = osvgpu_dispatch_compute_11;
    funcs->pfnDispatchIndirect = osvgpu_dispatch_compute_indirect_11;
}
