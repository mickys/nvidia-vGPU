/* SPDX-License-Identifier: MIT */
#include "osvgpu/wddm_compute_general_protocol.h"
#include "osvgpu_umd_compute_dx11.inc"

typedef int (*osvgpu_compile_cs_profile)(const struct osvgpu_spirv_request *,
    struct osvgpu_spirv_compute_profile *, char *, uint32_t);

static void APIENTRY osvgpu_public_create_cs(D3D10DDI_HDEVICE h, const UINT *code,
    D3D10DDI_HSHADER handle, D3D10DDI_HRTSHADER runtime)
{
    osvgpu_umd_device *d = osvgpu_device_from_handle(h);
    osvgpu_umd_shader *shader = handle.pDrvPrivate;
    struct osvgpu_scalar_cs translated = {0};
    if (!d || !shader) return;
    if (!osvgpu_cs_translate(code, &translated) || FAILED(osvgpu_load_compiler(d)))
        goto refused;
    FARPROC proc = GetProcAddress(d->compiler_module, "osvgpu_compiler_compile_spirv_compute_profile");
    osvgpu_compile_cs_profile compile;
    memcpy(&compile, &proc, sizeof(compile));
    if (!compile) goto refused;
    struct osvgpu_spirv_request request = {.size = sizeof(request), .abi = OSVGPU_SPIRV_ABI,
        .stage = OSVGPU_SPIRV_COMPUTE, .sm = 89, .code = translated.words,
        .dwords = translated.used, .entry = "main", .entry_bytes = 4};
    struct osvgpu_spirv_compute_profile profile = {.size = sizeof(profile),
        .abi = OSVGPU_SPIRV_COMPUTE_GENERAL_PROFILE_ABI,
        .native.program = {.size = sizeof(profile.native.program), .abi = OSVGPU_COMPILER_ABI}};
    char error[128];
    if (compile(&request, &profile, error, sizeof(error))) goto refused;
    struct osvgpu_compiled_program *program = &profile.native.program;
    if (!program->code || !program->code_bytes || (program->code_bytes & 15) ||
        program->code_bytes > OSVGPU_COMPUTE_GENERAL_MAX_CODE_BYTES ||
        profile.storage_count != 1 || profile.storage[0].binding || profile.storage[0].set ||
        profile.native.local_size[0] != translated.local_x || profile.native.local_size[1] != 1 ||
        profile.native.local_size[2] != 1 || program->local_bytes || profile.native.shared_bytes ||
        profile.native.control_barriers) {
        d->free_native(program);
        goto refused;
    }

    memset(shader, 0, sizeof(*shader));
    shader->stage = OSVGPU_SHADER_COMPUTE;
    shader->device = d;
    shader->runtime_shader = runtime;
    shader->compute_local_x = translated.local_x;
    shader->compute_uav_slot = translated.uav_slot;
    osvgpu_umd_resource *r = &shader->program_resource;
    r->magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
    r->device = d;
    r->usage = D3D10_DDI_USAGE_IMMUTABLE;
    r->desc = (osvgpu_umd_resource_desc){.magic = OSVGPU_UMD_RESOURCE_MAGIC,
        .version = OSVGPU_UMD_RESOURCE_VERSION, .size = sizeof(r->desc),
        .flags = OSVGPU_UMD_RESOURCE_BUFFER, .width = program->code_bytes, .height = 1,
        .pitch = program->code_bytes, .allocation_bytes = 4096};
    r->pixels = VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!r->pixels) { d->free_native(program); goto refused; }
    memcpy(r->pixels, program->code, program->code_bytes);
    r->desc.user_address = (ULONG_PTR)r->pixels;
    shader->program.gprs = program->gprs;
    d->free_native(program);
    if (FAILED(osvgpu_allocate_internal_buffer(r))) {
        osvgpu_release_internal_buffer(r);
        goto refused;
    }
    shader->magic = OSVGPU_SHADER_HANDLE_MAGIC;
    shader->next = d->shader_list;
    d->shader_list = shader;
    return;
refused:
    osvgpu_shader_error(d);
}

static void APIENTRY osvgpu_public_bind_cs(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER shader)
{
    osvgpu_bind_shader(h, shader, OSVGPU_SHADER_COMPUTE);
}

static void APIENTRY osvgpu_public_dispatch(D3D10DDI_HDEVICE h, UINT x, UINT y, UINT z)
{
    osvgpu_umd_device *d = osvgpu_device_from_handle(h);
    if (!d || !x || !y || !z) return;
    osvgpu_umd_shader *shader = d->shaders[OSVGPU_SHADER_COMPUTE];
    if (!shader) return;
    osvgpu_umd_uav *view = d->cs_uavs[shader->compute_uav_slot];
    if (!view) return;
    osvgpu_umd_resource *out = view->resource;
    osvgpu_umd_resource *code = &shader->program_resource;
    if (view->format != DXGI_FORMAT_UNKNOWN || !out || out->structured_stride != 4 ||
        (UINT64)x * shader->compute_local_x > view->element_count ||
        (UINT64)view->first_element + view->element_count > out->desc.width / 4) goto refused;
    const struct osvgpu_wddm_compute_general packet = {
        .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = OSVGPU_WDDM_COMPUTE_GENERAL_BASE_BYTES, .operation = OSVGPU_WDDM_COMMAND_COMPUTE_GENERAL,
        .code_bytes = code->desc.width, .gprs = shader->program.gprs,
        .grid = {x, y, z}, .local = {shader->compute_local_x, 1, 1}, .bindings = 1,
        .buffer = {{view->first_element * 4, view->element_count * 4, OSVGPU_SPIRV_COMPUTE_WRITE}}};
    if (osvgpu_validate_wddm_compute_general(&packet, packet.size) ||
        FAILED(osvgpu_submit_pending_render(d)) || FAILED(osvgpu_make_resource_resident(code)) ||
        FAILED(osvgpu_make_resource_resident(out)) || !d->command_buffer ||
        d->command_buffer_size < packet.size || !d->allocation_list || d->allocation_list_size < 2)
        goto refused;
    memset(d->allocation_list, 0, 2 * sizeof(*d->allocation_list));
    d->allocation_list[0].hAllocation = code->allocation;
    d->allocation_list[1].hAllocation = out->allocation;
    d->allocation_list[1].WriteOperation = TRUE;
    memcpy(d->command_buffer, &packet, packet.size);
    d->pending_allocations = 2;
    d->pending_command_bytes = packet.size;
    d->render_pending = TRUE;
    if (SUCCEEDED(osvgpu_submit_pending_render(d))) return;
    d->render_pending = FALSE;
    d->pending_allocations = d->pending_command_bytes = 0;
refused:
    osvgpu_shader_error(d);
}
