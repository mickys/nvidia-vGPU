/* SPDX-License-Identifier: MIT */
#include "../osvgpu_tessellation_draw.h"

typedef int (*osvgpu_compile_tessellation_fn)(const void *, size_t,
    const void *, size_t, struct osvgpu_tessellation_pair *, char *, uint32_t);

/* Resolve only handles owned by the runtime device. The offline caller keeps
 * the GPU mappings stable for the duration of encoding. */
typedef HRESULT (*osvgpu_tessellation_resolve_fn)(void *, D3DKMT_HANDLE, uint64_t *);

struct osvgpu_prepared_tessellation {
    const struct osvgpu_tessellation_pair *pair;
    const osvgpu_umd_resource *hull, *domain;
    osvgpu_tessellation_resolve_fn resolve;
    void *runtime;
    uint32_t *push;
    size_t capacity, *written;
};

static BOOL osvgpu_tessellation_resource_free(const struct osvgpu_compiled_program *p)
{
    return !p->local_bytes && !p->cb_mask && !p->sampler_mask &&
        !(p->srv_mask[0] | p->srv_mask[1] | p->srv_mask[2] | p->srv_mask[3]) &&
        !(p->buffer_mask[0] | p->buffer_mask[1] | p->buffer_mask[2] | p->buffer_mask[3]);
}

static BOOL osvgpu_tessellation_linkage(const osvgpu_umd_shader *vs, const osvgpu_umd_shader *ps)
{
    if (!vs || !ps || vs->native_status != S_OK || ps->native_status != S_OK ||
        !vs->program_resource.pixels || !ps->program_resource.pixels ||
        !osvgpu_tessellation_resource_free(&vs->program) ||
        !osvgpu_tessellation_resource_free(&ps->program) ||
        vs->signatures.NumOutputSignatureEntries != 1 ||
        ps->signatures.NumInputSignatureEntries)
        return FALSE;
    /* SM89 SPHV4 VTG OMAP generic starts at bit 432. Its first four bits
     * correspond to all four components at native attribute address 0x80. */
    const D3D10DDIARG_SIGNATURE_ENTRY *output = vs->signatures.pOutputSignature;
    if (output->SystemValue || output->Register || output->Mask != 15 ||
        ((vs->program.sph[13] >> 16) & 15) != 15)
        return FALSE;
    /* SPHV4 fragment generic IMAP uses bits 192..447. */
    for (UINT i = 6; i < 14; ++i)
        if (ps->program.sph[i]) return FALSE;
    return TRUE;
}

/* Compare the upload with trusted compiler output after resolving mappings.
 * This is a CPU replay check, not a guarantee that user-backed pages stay
 * immutable once a scheduler accepts a command. */
static BOOL osvgpu_tessellation_image_matches(const osvgpu_umd_resource *r,
    const struct osvgpu_compiled_program *program)
{
    size_t allocation_bytes;
    if (!r->pixels || !program->code ||
        osvgpu_shader_image_size(program->code_bytes, r->desc.allocation_bytes,
            &allocation_bytes) ||
        r->desc.width != OSVGPU_SHADER_HEADER_BYTES + (size_t)program->code_bytes ||
        r->desc.pitch != r->desc.width)
        return FALSE;

    const BYTE *image = r->pixels;
    return !memcmp(image, program->sph, OSVGPU_SHADER_HEADER_BYTES) &&
        !memcmp(image + OSVGPU_SHADER_HEADER_BYTES, program->code, program->code_bytes);
}

static HRESULT osvgpu_encode_prepared_tessellation(void *opaque, struct osvgpu_wddm_draw *draw,
    osvgpu_umd_resource *const *resources, UINT count)
{
    struct osvgpu_prepared_tessellation *state = opaque;
    if (count != 4 || osvgpu_patch_points(draw->topology) != state->pair->input_control_points)
        return DXGI_ERROR_UNSUPPORTED;
    const osvgpu_umd_resource *refs[] = {
        resources[0], resources[1], resources[2], resources[3], state->hull, state->domain,
    };
    struct osvgpu_draw_allocation allocations[ARRAYSIZE(refs)] = {0};
    for (UINT i = 0; i < ARRAYSIZE(refs); ++i) {
        const osvgpu_umd_resource *r = refs[i];
        if (r->device != state->hull->device || !r->allocated || !r->resident || !r->allocation)
            return E_INVALIDARG;
        for (UINT j = 0; j < i; ++j)
            if (r->allocation == refs[j]->allocation) return E_INVALIDARG;
        HRESULT status = state->resolve(state->runtime, r->allocation, &allocations[i].gpu_va);
        if (FAILED(status)) return status;
        const osvgpu_umd_resource_desc *desc = &r->desc;
        allocations[i].bytes = desc->allocation_bytes;
        allocations[i].flags = desc->flags;
        allocations[i].width = desc->width;
        allocations[i].height = desc->height;
        allocations[i].pitch = desc->pitch;
        allocations[i].format = desc->format;
    }
    const osvgpu_umd_device *device = state->hull->device;
    const osvgpu_umd_shader *vs = device->shaders[OSVGPU_SHADER_VERTEX];
    const osvgpu_umd_shader *ps = device->shaders[OSVGPU_SHADER_PIXEL];
    if (draw->vs >= count || draw->ps >= count ||
        refs[draw->vs] != &vs->program_resource || refs[draw->ps] != &ps->program_resource ||
        draw->vs_bytes != vs->program.code_bytes || draw->ps_bytes != ps->program.code_bytes ||
        draw->vs_gprs != vs->program.gprs || draw->ps_gprs != ps->program.gprs ||
        !osvgpu_tessellation_image_matches(refs[draw->vs], &vs->program) ||
        !osvgpu_tessellation_image_matches(refs[draw->ps], &ps->program) ||
        !osvgpu_tessellation_image_matches(state->hull, &state->pair->hull) ||
        !osvgpu_tessellation_image_matches(state->domain, &state->pair->domain))
        return E_INVALIDARG;

    return osvgpu_encode_c997_tessellation_replay(draw, state->pair, 4, 5,
        allocations, ARRAYSIZE(allocations), UINT64_C(1) << draw->target,
        state->push, state->capacity, state->written) ? E_INVALIDARG : S_OK;
}

/* Compare the complete compiler fixture to the instruction stream copied
 * by the DDI create call before replay uses its container signatures. */
static BOOL osvgpu_bound_tessellation_code(const osvgpu_umd_shader *shader,
    const void *data, size_t bytes)
{
    if (!shader || !data || bytes < 32 || bytes > 4096 || bytes % 4) return FALSE;
    UINT words[1024];
    memcpy(words, data, bytes);
    if (words[0] != 0x43425844 || words[6] != bytes ||
        words[7] > (bytes - 32) / 4) return FALSE;
    for (UINT i = 0; i < words[7]; ++i) {
        const UINT offset = words[8 + i];
        if (offset % 4 || offset > bytes - 8) return FALSE;
        const UINT *chunk = words + offset / 4;
        if (chunk[1] > bytes - offset - 8) return FALSE;
        if (chunk[0] == 0x58454853) {
            return chunk[1] == shader->dwords * sizeof(*words) &&
                !memcmp(chunk + 2, shader->code, chunk[1]);
        }
    }
    return FALSE;
}

/* CPU-only packet replay. The returned stream records the resident mappings
 * at encode time. The temporary HS/DS allocations are retired before return. */
static HRESULT osvgpu_replay_tessellation(osvgpu_umd_device *device,
    const void *hs, size_t hs_bytes, const void *ds, size_t ds_bytes,
    osvgpu_tessellation_resolve_fn resolve, void *runtime,
    uint32_t *push, size_t capacity, size_t *written)
{
    if (!written) return E_INVALIDARG;
    *written = 0;
    if (!device || !resolve || !push || !device->context_created ||
        device->render_pending || !device->viewport_count || !(device->sample_mask & 1) ||
        !osvgpu_patch_points(device->topology) ||
        !osvgpu_bound_tessellation_code(device->shaders[OSVGPU_UMD_STAGE_HULL], hs, hs_bytes) ||
        !osvgpu_bound_tessellation_code(device->shaders[OSVGPU_UMD_STAGE_DOMAIN], ds, ds_bytes) ||
        device->render_target_count != 1 || !device->render_targets[0] ||
        device->render_targets[0]->mip || device->render_targets[0]->layer ||
        !device->render_targets[0]->resource || device->render_targets[0]->resource->desc.flags ||
        device->depth_view || device->shaders[OSVGPU_SHADER_GEOMETRY] ||
        !osvgpu_tessellation_linkage(device->shaders[OSVGPU_SHADER_VERTEX],
            device->shaders[OSVGPU_SHADER_PIXEL]))
        return DXGI_ERROR_UNSUPPORTED;
    HRESULT status = osvgpu_load_compiler(device);
    if (FAILED(status)) return status;
    osvgpu_compile_tessellation_fn compile = (osvgpu_compile_tessellation_fn)(ULONG_PTR)
        GetProcAddress(device->compiler_module, "osvgpu_compile_tessellation_pair");
    if (!compile) return DXGI_ERROR_UNSUPPORTED;

    struct osvgpu_tessellation_pair pair = {
        .hull = {.size = sizeof(pair.hull), .abi = OSVGPU_COMPILER_ABI},
        .domain = {.size = sizeof(pair.domain), .abi = OSVGPU_COMPILER_ABI},
    };
    if (compile(hs, hs_bytes, ds, ds_bytes, &pair, NULL, 0)) return E_INVALIDARG;

    osvgpu_umd_shader hull = {.device = device, .stage = OSVGPU_TESS_HULL, .program = pair.hull};
    osvgpu_umd_shader domain = {.device = device, .stage = OSVGPU_TESS_DOMAIN, .program = pair.domain};
    status = osvgpu_upload_shader(&hull);
    if (SUCCEEDED(status)) status = osvgpu_upload_shader(&domain);
    if (SUCCEEDED(status)) {
        struct osvgpu_prepared_tessellation state = {
            &pair, &hull.program_resource, &domain.program_resource, resolve,
            runtime, push, capacity, written,
        };
        status = osvgpu_prepare_draw(device, pair.input_control_points, 0, FALSE, 0, 1, 0,
            osvgpu_encode_prepared_tessellation, &state);
    }
    if (SUCCEEDED(status) && !*written) status = DXGI_ERROR_UNSUPPORTED;
    osvgpu_umd_shader *stages[] = {&domain, &hull};
    for (UINT i = 0; i < ARRAYSIZE(stages); ++i) {
        if (!stages[i]->program_resource.device) continue;
        HRESULT cleanup = osvgpu_release_shader_allocation(stages[i]);
        if (SUCCEEDED(status) && FAILED(cleanup)) status = cleanup;
    }
    device->free_native(&pair.domain);
    device->free_native(&pair.hull);
    if (FAILED(status)) *written = 0;
    return status;
}
