/* CPU-only replay of archived DXBC and native images through the UMD callbacks. */
#include "../src/um/osvgpu_umd_stub.c"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

struct archive {
    UINT tokens[1024], dwords;
    D3D10DDIARG_SIGNATURE_ENTRY inputs[128], outputs[128];
    UINT input_count, output_count;
    BYTE sph[128], code[512];
    size_t code_bytes;
    UINT gprs;
};

enum { REPLACEMENT_PIXEL = 3, FIRST_UPLOAD_HANDLE = 100 };
static struct archive images[4];
static struct {
    const BYTE *backing;
    D3DKMT_HANDLE handle;
    BOOL residency_reference;
    UINT image_index;
} uploads[11];
static D3DKMT_HANDLE bound_uploads[REPLACEMENT_PIXEL];

static UINT creating_image, allocates, make_residents, evicts, deallocates, frees, errors, waits;
static UINT residency_failures, queues_destroyed;
static const void *teardown_backings[2];
static HRESULT last_error;
static BOOL fail_wait, fail_allocate, fail_compile, fail_residency;
static void *uncertain_backing;
static const void *last_deallocated_backing, *recovery_backing;
static const struct osvgpu_compiled_program *last_freed_program;
static osvgpu_compiler_compile_fn real_compile;
static osvgpu_compiler_free_fn real_free;

static void check_released(const void *backing);

static void check_private(const osvgpu_umd_shader *shader, UINT image_index)
{
    const struct archive *image = &images[image_index];
    assert(shader->stage == image->tokens[0] >> 16);
    assert(shader->dwords == image->dwords);
    assert(!memcmp(shader->code, image->tokens, image->dwords * sizeof(UINT)));
    assert(shader->signatures.NumInputSignatureEntries == image->input_count);
    assert(shader->signatures.NumOutputSignatureEntries == image->output_count);
    assert(!memcmp(shader->signatures.pInputSignature, image->inputs,
                   image->input_count * sizeof(image->inputs[0])));
    assert(!memcmp(shader->signatures.pOutputSignature, image->outputs,
                   image->output_count * sizeof(image->outputs[0])));
    if (!OSVGPU_INTERNAL_GEOMETRY_DRAW && image_index == OSVGPU_SHADER_GEOMETRY) {
        assert(shader->triangle_passthrough && !shader->program.code && !shader->program_resource.allocation);
        return;
    }
    assert(shader->program.code_bytes == image->code_bytes && image->gprs && shader->program.gprs == image->gprs);
    assert(shader->program.stage == shader->stage && shader->program.sm == 89);
    assert(!memcmp(shader->program.sph, image->sph, sizeof(image->sph)));
    assert(!memcmp(shader->program.code, image->code, image->code_bytes));
}

static int compile_image(const struct osvgpu_compile_request *request,
    struct osvgpu_compiled_program *program, char *error, uint32_t bytes)
{
    if (fail_compile) return OSVGPU_COMPILE_NOMEM;
    int result = real_compile(request, program, error, bytes);
    if (result) fprintf(stderr, "Compiler stage %u: %s (%d)\n", request->stage, error, result);
    if (!result) {
        struct archive *image = &images[creating_image];
        assert(program->gprs && program->gprs <= 255);
        if (!image->gprs) image->gprs = program->gprs;
        assert(image->gprs == program->gprs);
    }
    if (!result && creating_image == REPLACEMENT_PIXEL && !images[REPLACEMENT_PIXEL].code_bytes) {
        struct archive *image = &images[REPLACEMENT_PIXEL];
        const struct archive *original = &images[OSVGPU_SHADER_PIXEL];
        assert(program->code_bytes && program->code_bytes <= sizeof(image->code));
        image->code_bytes = program->code_bytes;
        memcpy(image->code, program->code, program->code_bytes);
        memcpy(image->sph, program->sph, sizeof(image->sph));
        assert(image->code_bytes != original->code_bytes ||
               memcmp(image->code, original->code, image->code_bytes));
    }
    return result;
}

static void free_image(struct osvgpu_compiled_program *program)
{
    const struct archive *image = &images[program->stage];
    const struct archive *replacement = &images[REPLACEMENT_PIXEL];
    assert(program->code);
    if (program->stage == OSVGPU_SHADER_PIXEL && replacement->code_bytes &&
        program->code_bytes == replacement->code_bytes &&
        !memcmp(program->code, replacement->code, program->code_bytes))
        image = replacement;
    assert(program->code_bytes == image->code_bytes);
    assert(!memcmp(program->sph, image->sph, sizeof(image->sph)));
    assert(!memcmp(program->code, image->code, image->code_bytes));
    if (recovery_backing) {
        assert(last_deallocated_backing == recovery_backing);
        check_released(recovery_backing);
        recovery_backing = NULL;
    }
    last_freed_program = program;
    real_free(program);
    assert(!program->code);
    ++frees;
}

static HRESULT APIENTRY allocate_image(HANDLE device, D3DDDICB_ALLOCATE *args)
{
    assert(device && !args->hResource && args->NumAllocations == 1);
    D3DDDI_ALLOCATIONINFO2 *info = args->pAllocationInfo2;
    const osvgpu_umd_resource_desc *desc = info->pPrivateDriverData;
    const BYTE *backing = info->pSystemMem;
    const struct archive *image = &images[creating_image];
    MEMORY_BASIC_INFORMATION region;
    assert(info->PrivateDriverDataSize == sizeof(*desc));
    assert(desc->magic == OSVGPU_UMD_RESOURCE_MAGIC && desc->flags == OSVGPU_UMD_RESOURCE_BUFFER);
    assert(desc->user_address == (UINT64)(ULONG_PTR)backing);
    assert(desc->height == 1 && desc->width == 128 + image->code_bytes);
    assert(desc->pitch == desc->width && desc->allocation_bytes == 4096);
    assert(VirtualQuery(backing, &region, sizeof(region)) && region.Protect == PAGE_READWRITE);
    for (UINT i = desc->width; i < desc->allocation_bytes; ++i) assert(backing[i] == 0);
    assert(!memcmp(backing, image->sph, sizeof(image->sph)));
    assert(!memcmp(backing + sizeof(image->sph), image->code, image->code_bytes));
    ++allocates;
    if (fail_allocate) {
        uncertain_backing = (void *)backing;
        return E_OUTOFMEMORY;
    }
    UINT slot = allocates - 1;
    assert(slot < ARRAYSIZE(uploads) && !uploads[slot].handle);
    uploads[slot].backing = backing;
    uploads[slot].image_index = creating_image;
    uploads[slot].handle = info->hAllocation = FIRST_UPLOAD_HANDLE + slot;
    return S_OK;
}

static HRESULT APIENTRY resident_image(HANDLE device, D3DDDI_MAKERESIDENT *args)
{
    assert(device && args->NumAllocations == 1 && args->hPagingQueue == 2);
    UINT slot = *args->AllocationList - FIRST_UPLOAD_HANDLE;
    assert(slot < ARRAYSIZE(uploads) && uploads[slot].handle == *args->AllocationList);
    assert(!uploads[slot].residency_reference);
    ++make_residents;
    if (fail_residency) {
        assert(uploads[slot].image_index == creating_image);
        recovery_backing = uploads[slot].backing;
        ++residency_failures;
        return D3DDDIERR_OUTOFVIDEOMEMORY;
    }
    /* Pending residency also requires an eviction, even if the wait fails. */
    uploads[slot].residency_reference = TRUE;
    if (!fail_wait) return S_OK;
    args->PagingFenceValue = 5;
    return E_PENDING;
}

static HRESULT APIENTRY wait_image(HANDLE device, const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *args)
{
    assert(device && fail_wait && args->ObjectCount == 1);
    assert(*args->ObjectHandleArray == 3 && *args->FenceValueArray == 5);
    ++waits;
    return E_FAIL;
}

static HRESULT APIENTRY evict_image(HANDLE device, D3DDDICB_EVICT *args)
{
    (void)device;
    (void)args;
    assert(!"the UMD must not evict: submitted work may still use the allocation");
    return E_FAIL;
}

/* This GPU has finished everything by the time an event is queued. */
static HRESULT APIENTRY signal_image(HANDLE device,
    const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECT2 *signal)
{
    assert(device && signal->Flags.EnqueueCpuEvent && signal->CpuEventHandle);
    assert(SetEvent(signal->CpuEventHandle));
    return S_OK;
}

static HRESULT APIENTRY deallocate_image(HANDLE device, const D3DDDICB_DEALLOCATE *args)
{
    assert(device && !args->hResource && args->NumAllocations == 1);
    UINT slot = *args->HandleList - FIRST_UPLOAD_HANDLE;
    assert(slot < ARRAYSIZE(uploads) && uploads[slot].handle == *args->HandleList);
    if (uploads[slot].residency_reference) ++evicts; /* ended by destruction */
    const struct archive *image = &images[uploads[slot].image_index];
    assert(!memcmp(uploads[slot].backing, image->sph, sizeof(image->sph)));
    assert(!memcmp(uploads[slot].backing + sizeof(image->sph), image->code, image->code_bytes));
    last_deallocated_backing = uploads[slot].backing;
    memset(&uploads[slot], 0, sizeof(uploads[slot]));
    ++deallocates;
    return S_OK;
}

static void APIENTRY record_error(D3D10DDI_HRTCORELAYER core, HRESULT status)
{
    assert(core.handle);
    last_error = status;
    ++errors;
}

static size_t read_file(const char *path, void *data, size_t capacity)
{
    FILE *file = fopen(path, "rb");
    assert(file);
    size_t bytes = fread(data, 1, capacity, file);
    assert(bytes && fgetc(file) == EOF && !ferror(file) && !fclose(file));
    return bytes;
}

static void load_dxbc(struct archive *image, const char *path)
{
    UINT dxbc[1024];
    size_t bytes = read_file(path, dxbc, sizeof(dxbc));
    assert(bytes >= 32 && dxbc[0] == 0x43425844 && dxbc[6] == bytes);
    assert(dxbc[7] <= (bytes - 32) / 4);
    for (UINT i = 0; i < dxbc[7]; ++i) {
        UINT offset = dxbc[8 + i];
        assert(!(offset % 4) && offset <= bytes - 8);
        const UINT *chunk = dxbc + offset / 4;
        assert(chunk[1] <= bytes - offset - 8);
        if (chunk[0] == 0x52444853 || chunk[0] == 0x58454853) { /* SHDR / SHEX */
            assert(chunk[1] >= 8 && !(chunk[1] % 4) && chunk[3] == chunk[1] / 4);
            image->dwords = chunk[3];
            memcpy(image->tokens, chunk + 2, chunk[1]);
        } else if (chunk[0] == 0x4e475349 || chunk[0] == 0x4e47534f ||
                   chunk[0] == 0x3547534f) { /* ISGN / OSGN / OSG5 */
            BOOL has_stream = chunk[0] == 0x3547534f;
            UINT stride = has_stream ? 7 : 6;
            BOOL input = chunk[0] == 0x4e475349;
            assert(chunk[1] >= 8 && chunk[2] <= 128 && chunk[2] <= (chunk[1] - 8) / (stride * 4));
            D3D10DDIARG_SIGNATURE_ENTRY *entries = input ? image->inputs : image->outputs;
            for (UINT j = 0; j < chunk[2]; ++j) {
                const UINT *entry = chunk + 4 + stride * j;
                if (has_stream) assert(*entry++ == 0);
                entries[j] = (D3D10DDIARG_SIGNATURE_ENTRY){entry[2], entry[4], entry[5] & 15};
            }
            *(input ? &image->input_count : &image->output_count) = chunk[2];
        }
    }
    assert(image->dwords);
}

static void load_archive(struct archive *image, char **paths)
{
    load_dxbc(image, paths[0]);
    assert(read_file(paths[1], image->sph, sizeof(image->sph)) == sizeof(image->sph));
    image->code_bytes = read_file(paths[2], image->code, sizeof(image->code));
}

static D3D10DDI_HSHADER create_image(D3D10DDI_DEVICEFUNCS *funcs, D3D10DDI_HDEVICE device,
    UINT image_index, HRESULT expected)
{
    creating_image = image_index;
    struct archive *caller = malloc(sizeof(*caller));
    assert(caller);
    *caller = images[image_index];
    D3D10DDIARG_STAGE_IO_SIGNATURES io = {
        .pInputSignature = caller->inputs, .NumInputSignatureEntries = caller->input_count,
        .pOutputSignature = caller->outputs, .NumOutputSignatureEntries = caller->output_count,
    };
    SIZE_T bytes = funcs->pfnCalcPrivateShaderSize(device, caller->tokens, &io);
    assert(bytes && bytes != (SIZE_T)-1);
    D3D10DDI_HSHADER shader = {calloc(1, bytes)};
    assert(shader.pDrvPrivate);
    PFND3D10DDI_CREATEPIXELSHADER create[] = {
        funcs->pfnCreatePixelShader, funcs->pfnCreateVertexShader, funcs->pfnCreateGeometryShader,
    };
    UINT old_errors = errors;
    create[caller->tokens[0] >> 16](device, caller->tokens, shader, (D3D10DDI_HRTSHADER){0}, &io);
    SecureZeroMemory(caller, sizeof(*caller));
    free(caller);
    if (FAILED(expected)) {
        assert(errors == old_errors + 1 && last_error == expected);
        for (SIZE_T i = 0; i < bytes; ++i) assert(!((BYTE *)shader.pDrvPrivate)[i]);
        free(shader.pDrvPrivate); /* runtime need not call DestroyShader */
        return (D3D10DDI_HSHADER){0};
    }
    assert(errors == old_errors);
    check_private(shader.pDrvPrivate, image_index);
    return shader;
}

static struct osvgpu_wddm_geometry_draw packet;
static D3DDDI_ALLOCATIONLIST refs[8];
static D3DDDI_PATCHLOCATIONLIST patch;
static UINT64 fence;
static UINT renders;

static HRESULT APIENTRY create_context(HANDLE device, D3DDDICB_CREATECONTEXT *args)
{
    args->hContext = device;
    args->pCommandBuffer = &packet;
    args->CommandBufferSize = sizeof(packet);
    args->pAllocationList = refs;
    args->AllocationListSize = ARRAYSIZE(refs);
    args->pPatchLocationList = &patch;
    args->PatchLocationListSize = 1;
    return S_OK;
}

static HRESULT APIENTRY destroy_context(HANDLE device, const D3DDDICB_DESTROYCONTEXT *args)
{
    assert(device == args->hContext);
    return S_OK;
}

static HRESULT APIENTRY create_queue(HANDLE device, D3DDDICB_CREATEPAGINGQUEUE *args)
{
    assert(device);
    args->hPagingQueue = 2;
    args->hSyncObject = 3;
    args->FenceValueCPUVirtualAddress = &fence;
    return S_OK;
}

#if OSVGPU_INTERNAL_GEOMETRY_DRAW
static HRESULT APIENTRY destroy_empty_queue(HANDLE device, const D3DDDI_DESTROYPAGINGQUEUE *args)
{
    assert(device && args->hPagingQueue == 2);
    return S_OK;
}
#endif

static HRESULT APIENTRY destroy_queue(HANDLE device, const D3DDDI_DESTROYPAGINGQUEUE *args)
{
    assert(device && args->hPagingQueue == 2);
    assert(deallocates == make_residents && deallocates + 1 == allocates && frees == allocates);
    assert(evicts + residency_failures == deallocates);
    for (UINT i = 0; i < ARRAYSIZE(uploads); ++i)
        assert(!uploads[i].handle && !uploads[i].residency_reference && !uploads[i].backing);
    for (UINT i = 0; i < ARRAYSIZE(teardown_backings); ++i)
        if (teardown_backings[i]) check_released(teardown_backings[i]);
    ++queues_destroyed;
    return S_OK;
}

static HRESULT APIENTRY render(HANDLE device, D3DDDICB_RENDER *args)
{
    const struct osvgpu_wddm_draw *command = &packet.draw;
    assert(device);
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
    if (bound_uploads[OSVGPU_SHADER_GEOMETRY]) {
        assert(command->size == sizeof(packet));
        assert(args->CommandLength == sizeof(packet) && args->NumAllocations == 5);
        assert(command->operation == OSVGPU_WDDM_COMMAND_GEOMETRY_DRAW);
        assert(packet.gs < args->NumAllocations);
        assert(refs[packet.gs].hAllocation == bound_uploads[OSVGPU_SHADER_GEOMETRY]);
        UINT gs_slot = refs[packet.gs].hAllocation - FIRST_UPLOAD_HANDLE;
        assert(gs_slot < ARRAYSIZE(uploads) && uploads[gs_slot].residency_reference);
        assert(!refs[packet.gs].WriteOperation);
        assert(packet.gs_bytes == images[OSVGPU_SHADER_GEOMETRY].code_bytes && packet.gs_gprs == images[OSVGPU_SHADER_GEOMETRY].gprs);
    } else
#endif
    {
        assert(args->CommandLength == sizeof(*command) && args->NumAllocations == 4);
        assert(command->operation == OSVGPU_WDDM_COMMAND_DRAW);
    }
    assert(command->vs < args->NumAllocations && command->ps < args->NumAllocations);
    assert(refs[command->vs].hAllocation == bound_uploads[OSVGPU_SHADER_VERTEX]);
    assert(refs[command->ps].hAllocation == bound_uploads[OSVGPU_SHADER_PIXEL]);
    UINT vs_slot = bound_uploads[OSVGPU_SHADER_VERTEX] - FIRST_UPLOAD_HANDLE;
    assert(vs_slot < ARRAYSIZE(uploads) && uploads[vs_slot].residency_reference);
    assert(command->vs_bytes == images[uploads[vs_slot].image_index].code_bytes);
    UINT ps_slot = bound_uploads[OSVGPU_SHADER_PIXEL] - FIRST_UPLOAD_HANDLE;
    assert(ps_slot < ARRAYSIZE(uploads) && uploads[ps_slot].residency_reference);
    assert(command->ps_bytes == images[uploads[ps_slot].image_index].code_bytes);
    ++renders;
    return S_OK;
}

#define UNEXPECTED_CALLBACK(name, type) \
    static HRESULT APIENTRY name(HANDLE device, type *args) \
    { (void)device; (void)args; assert(0); return E_FAIL; }
UNEXPECTED_CALLBACK(escape, const D3DDDICB_ESCAPE)
UNEXPECTED_CALLBACK(lock, D3DDDICB_LOCK)
UNEXPECTED_CALLBACK(unlock, const D3DDDICB_UNLOCK)
#undef UNEXPECTED_CALLBACK

static void check_released(const void *backing)
{
    MEMORY_BASIC_INFORMATION region;
    assert(VirtualQuery(backing, &region, sizeof(region)) && region.State == MEM_FREE);
}

static void check_live_image(const osvgpu_umd_shader *shader)
{
    D3DKMT_HANDLE allocation = shader->program_resource.allocation;
    UINT slot = allocation - FIRST_UPLOAD_HANDLE;
    assert(slot < ARRAYSIZE(uploads) && uploads[slot].handle == allocation);
    assert(uploads[slot].residency_reference);
    UINT image_index = uploads[slot].image_index;
    const struct archive *image = &images[image_index];
    const BYTE *backing = uploads[slot].backing;
    assert(!memcmp(backing, image->sph, sizeof(image->sph)));
    assert(!memcmp(backing + sizeof(image->sph), image->code, image->code_bytes));
    check_private(shader, image_index);
}

static BOOL contains_shader(const osvgpu_umd_device *device, const osvgpu_umd_shader *shader)
{
    for (const osvgpu_umd_shader *entry = device->shader_list; entry; entry = entry->next)
        if (entry == shader) return TRUE;
    return FALSE;
}

static D3D10DDI_HSHADER replace_bound_shader(D3D10DDI_DEVICEFUNCS *funcs,
    D3D10DDI_HDEVICE handle, UINT shader_stage, D3D10DDI_HSHADER old)
{
    osvgpu_umd_device *device = handle.pDrvPrivate;
    osvgpu_umd_shader *original = old.pDrvPrivate;
    D3DKMT_HANDLE original_allocation = original->program_resource.allocation;
    const void *original_backing = uploads[original_allocation - FIRST_UPLOAD_HANDLE].backing;
    UINT old_frees = frees, old_evicts = evicts, old_deallocates = deallocates;
    UINT old_errors = errors, old_renders = renders, old_allocates = allocates;
    UINT old_make_residents = make_residents;
    assert(device->shaders[shader_stage] == original);

    D3D10DDI_HSHADER replacement = create_image(funcs, handle, shader_stage, S_OK);
    osvgpu_umd_shader *next = replacement.pDrvPrivate;
    D3DKMT_HANDLE next_allocation = next->program_resource.allocation;
    assert(next != original && next->program.code != original->program.code);
    assert(next_allocation != original_allocation && allocates == old_allocates + 1);
    assert(make_residents == old_make_residents + 1);
    check_live_image(next);
    const void *next_backing = uploads[next_allocation - FIRST_UPLOAD_HANDLE].backing;
    assert(next_backing != original_backing);
    assert(device->shaders[shader_stage] == original);
    funcs->pfnDraw(handle, 3, 0);
    assert(renders == old_renders + 1 && errors == old_errors);

    PFND3D10DDI_SETSHADER bind[] = {
        funcs->pfnPsSetShader, funcs->pfnVsSetShader, funcs->pfnGsSetShader,
    };
    bind[shader_stage](handle, replacement);
    bound_uploads[shader_stage] = next_allocation;
    assert(device->shaders[shader_stage] == next);
    assert(contains_shader(device, original) && contains_shader(device, next));
    assert(frees == old_frees && evicts == old_evicts && deallocates == old_deallocates);
    check_live_image(original);
    check_live_image(next);
    funcs->pfnDraw(handle, 3, 0);
    assert(renders == old_renders + 2 && errors == old_errors);

    funcs->pfnDestroyShader(handle, old);
    assert(!original->magic && !contains_shader(device, original));
    assert(device->shaders[shader_stage] == next && contains_shader(device, next));
    assert(frees == old_frees + 1 && evicts == old_evicts + 1 && deallocates == old_deallocates + 1);
    assert(last_deallocated_backing == original_backing);
    assert(last_freed_program == &original->program);
    check_released(original_backing);
    free(old.pDrvPrivate);
    check_live_image(next);
    funcs->pfnDraw(handle, 3, 0);
    assert(renders == old_renders + 3 && errors == old_errors);
    assert(make_residents == old_make_residents + 1);
    return replacement;
}

static const void *shader_backing(D3D10DDI_HSHADER handle)
{
    const osvgpu_umd_shader *shader = handle.pDrvPrivate;
    return uploads[shader->program_resource.allocation - FIRST_UPLOAD_HANDLE].backing;
}

static void retry_shader_replacement(D3D10DDI_DEVICEFUNCS *funcs, D3D10DDI_HDEVICE handle,
    UINT image_index, D3D10DDI_HSHADER vs, D3D10DDI_HSHADER ps)
{
    osvgpu_umd_device *device = handle.pDrvPrivate;
    const struct archive *image = &images[image_index];
    UINT stage = image->tokens[0] >> 16;
    D3D10DDI_HSHADER original = stage == OSVGPU_SHADER_VERTEX ? vs : ps;
    PFND3D10DDI_SETSHADER bind = stage == OSVGPU_SHADER_VERTEX ?
        funcs->pfnVsSetShader : funcs->pfnPsSetShader;
    D3DKMT_HANDLE original_allocation = bound_uploads[stage];
    const void *original_backing = shader_backing(original);
    const osvgpu_umd_shader *previous = device->shader_list;
    UINT old_allocates = allocates, old_make_residents = make_residents;
    UINT old_errors = errors, old_renders = renders, old_waits = waits;
    UINT old_frees = frees, old_deallocates = deallocates, old_evicts = evicts;
    UINT old_residency_failures = residency_failures;

    fail_residency = TRUE;
    create_image(funcs, handle, image_index, E_OUTOFMEMORY);
    fail_residency = FALSE;
    assert(errors == old_errors + 1 && device->shader_list == previous);
    assert(device->shaders[OSVGPU_SHADER_VERTEX] == vs.pDrvPrivate);
    assert(device->shaders[OSVGPU_SHADER_PIXEL] == ps.pDrvPrivate);
    assert(allocates == old_allocates + 1 && make_residents == old_make_residents + 1);
    assert(residency_failures == old_residency_failures + 1 && waits == old_waits && evicts == old_evicts);
    assert(deallocates == old_deallocates + 1 && frees == old_frees + 1);
    assert(!uploads[old_allocates].handle && !uploads[old_allocates].backing && !recovery_backing);
    check_live_image(vs.pDrvPrivate);
    check_live_image(ps.pDrvPrivate);
    funcs->pfnDraw(handle, 3, 0);
    assert(renders == old_renders + 1 && errors == old_errors + 1);
    assert(make_residents == old_make_residents + 1);

    D3D10DDI_HSHADER replacement = create_image(funcs, handle, image_index, S_OK);
    const osvgpu_umd_shader *next = replacement.pDrvPrivate;
    D3DKMT_HANDLE next_allocation = next->program_resource.allocation;
    const void *backing = shader_backing(replacement);
    assert(next_allocation != original_allocation && backing != original_backing);
    assert(next_allocation != FIRST_UPLOAD_HANDLE + old_allocates);
    assert(device->shaders[stage] == original.pDrvPrivate);
    assert(allocates == old_allocates + 2 && make_residents == old_make_residents + 2);
    check_live_image(next);
    funcs->pfnDraw(handle, 3, 0);
    assert(renders == old_renders + 2 && errors == old_errors + 1);

    bind(handle, replacement);
    bound_uploads[stage] = next_allocation;
    assert(device->shaders[stage] == next);
    assert(contains_shader(device, original.pDrvPrivate) && contains_shader(device, next));
    check_live_image(original.pDrvPrivate);
    funcs->pfnDraw(handle, 3, 0);
    assert(renders == old_renders + 3 && errors == old_errors + 1);

    recovery_backing = backing;
    funcs->pfnDestroyShader(handle, replacement);
    assert(!next->magic && !device->shaders[stage] && device->shader_list == previous);
    assert(evicts == old_evicts + 1 && deallocates == old_deallocates + 2 && frees == old_frees + 2);
    assert(make_residents == old_make_residents + 2 && waits == old_waits);
    assert(last_deallocated_backing == backing && last_freed_program == &next->program && !recovery_backing);
    free(replacement.pDrvPrivate);

    bind(handle, original);
    bound_uploads[stage] = original_allocation;
    assert(device->shaders[stage] == original.pDrvPrivate);
    check_live_image(original.pDrvPrivate);
    funcs->pfnDraw(handle, 3, 0);
    assert(renders == old_renders + 4 && errors == old_errors + 1);
    assert(make_residents == old_make_residents + 2);
    printf("PASS: replacement %s residency OOM, original draw, retry and ordered cleanup\n",
           stage == OSVGPU_SHADER_VERTEX ? "VS" : "PS");
}

static UINT adapter_features;
static HRESULT APIENTRY query_adapter(HANDLE adapter, const D3DDDICB_QUERYADAPTERINFO *args)
{
    assert(adapter == (HANDLE)3 && args->PrivateDriverDataSize == sizeof(osvgpu_umd_adapter_info));
    osvgpu_umd_adapter_info *info = args->pPrivateDriverData;
    *info = (osvgpu_umd_adapter_info){
        .magic = OSVGPU_UMD_ADAPTER_INFO_MAGIC, .version = OSVGPU_UMD_ADAPTER_INFO_VERSION,
        .size = sizeof(*info), .device_id = 0x26b1u,
        .features = OSVGPU_UMD_FEATURE_GRAPHICS_CLEAR | adapter_features,
    };
    return S_OK;
}

int main(int argc, char **argv)
{
    /* Pixel, vertex and geometry DXBC / SPH / code, then optional rejected SM5 GS. */
    assert(argc == 10 || argc == 11);
    const BOOL sm5 = argc == 11;
    assert(!sm5 || OSVGPU_INTERNAL_GEOMETRY_DRAW);
    for (UINT i = 0; i < REPLACEMENT_PIXEL; ++i) {
        load_archive(&images[i], argv + 1 + 3 * i);
        assert(images[i].tokens[0] >> 16 == i);
    }
    if (sm5) assert(images[OSVGPU_SHADER_GEOMETRY].tokens[0] == 0x00020050);
    /* Change the archived constant-color PS green immediate, preserving stage I/O. */
    images[REPLACEMENT_PIXEL] = images[OSVGPU_SHADER_PIXEL];
    struct archive *replacement = &images[REPLACEMENT_PIXEL];
    assert(replacement->dwords == 14 && replacement->tokens[5] == 0x08000036 &&
           replacement->tokens[8] == 0x00004002 && replacement->tokens[10] == 0x3e800000);
    replacement->tokens[10] = 0x3f000000;
    replacement->code_bytes = 0;

    const D3DDDI_DEVICECALLBACKS callbacks = {
        .pfnAllocateCb = allocate_image, .pfnDeallocateCb = deallocate_image,
        .pfnMakeResidentCb = resident_image, .pfnEvictCb = evict_image,
        .pfnWaitForSynchronizationObjectFromCpuCb = wait_image,
        .pfnCreateContextCb = create_context, .pfnDestroyContextCb = destroy_context,
        .pfnCreatePagingQueueCb = create_queue, .pfnDestroyPagingQueueCb = destroy_queue,
        .pfnEscapeCb = escape, .pfnLockCb = lock, .pfnUnlockCb = unlock, .pfnRenderCb = render,
        .pfnSignalSynchronizationObject2Cb = signal_image,
    };
    const D3D10DDI_CORELAYER_DEVICECALLBACKS core = {.pfnSetErrorCb = record_error};
    const D3DDDI_ADAPTERCALLBACKS adapter_callbacks = {.pfnQueryAdapterInfoCb = query_adapter};
    D3D10DDI_ADAPTERFUNCS adapter_funcs;
    D3D10DDIARG_OPENADAPTER open = {
        .hRTAdapter = {(HANDLE)3}, .Interface = D3D10_0_7_DDI_INTERFACE_VERSION,
        .pAdapterCallbacks = &adapter_callbacks, .pAdapterFuncs = &adapter_funcs,
    };
    adapter_features = OSVGPU_UMD_FEATURE_GEOMETRY_DRAW;
    assert(SetEnvironmentVariableW(L"OSVGPU_GEOMETRY_DRAW_QUALIFY", L"1"));
    osvgpu_umd_device device;
    D3D10DDI_HDEVICE handle = {&device};
    D3D10DDI_DEVICEFUNCS funcs;
    D3D10DDIARG_CREATEDEVICE args = {
        .Interface = D3D10_0_7_DDI_INTERFACE_VERSION, .hDrvDevice = handle,
        .hRTDevice = {(HANDLE)1}, .hRTCoreLayer = {(HANDLE)2}, .pDeviceFuncs = &funcs,
        .pKTCallbacks = &callbacks, .pUMCallbacks = &core,
    };
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
    const struct {
        UINT features;
        const WCHAR *opt_in;
        BOOL enabled;
    } cases[] = {
        {0, L"1", FALSE},
        {OSVGPU_UMD_FEATURE_GEOMETRY_DRAW, NULL, FALSE},
        {OSVGPU_UMD_FEATURE_GEOMETRY_DRAW, L"01", FALSE},
        {OSVGPU_UMD_FEATURE_GEOMETRY_DRAW, L"0", FALSE},
        {OSVGPU_UMD_FEATURE_GEOMETRY_DRAW, L"1", TRUE},
    };
    D3DDDI_DEVICECALLBACKS gate_callbacks = callbacks;
    gate_callbacks.pfnDestroyPagingQueueCb = destroy_empty_queue;
    args.pKTCallbacks = &gate_callbacks;
    for (UINT i = 0; i < ARRAYSIZE(cases); ++i) {
        adapter_features = cases[i].features;
        assert(osvgpu_open_adapter(&open) == S_OK);
        assert(SetEnvironmentVariableW(L"OSVGPU_GEOMETRY_DRAW_QUALIFY", cases[i].opt_in));
        assert(osvgpu_create_device(open.hAdapter, &args) == S_OK);
        assert(device.qualify_geometry_draw == cases[i].enabled);
        assert(SetEnvironmentVariableW(L"OSVGPU_GEOMETRY_DRAW_QUALIFY",
            cases[i].enabled ? L"0" : L"1"));
        assert(device.qualify_geometry_draw == cases[i].enabled);
        funcs.pfnDestroyDevice(handle);
        assert(osvgpu_close_adapter(open.hAdapter) == S_OK);
    }
    puts("PASS: production CreateDevice requires matching KMD capability and exact process opt-in");
    assert(SetEnvironmentVariableW(L"OSVGPU_GEOMETRY_DRAW_QUALIFY", L"1"));
    args.pKTCallbacks = &callbacks;
    assert(SetEnvironmentVariableW(L"OSVGPU_GEOMETRY_DRAW_RECEIPTS", L"1"));
#endif
    assert(osvgpu_open_adapter(&open) == S_OK);
    assert(osvgpu_create_device(open.hAdapter, &args) == S_OK);
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
    ULONG_PTR created, drawn;
    UINT draws;
    BOOL used_gs;
    assert(OsvgpuGeometryQualificationReceipt(&created, &drawn, &draws, &used_gs));
    assert(created == (ULONG_PTR)&device && !drawn && !draws);
#endif
    assert(osvgpu_load_compiler(&device) == S_OK);
    real_compile = device.compile_native;
    real_free = device.free_native;
    device.compile_native = compile_image;
    device.free_native = free_image;

    fail_compile = TRUE;
    create_image(&funcs, handle, OSVGPU_SHADER_VERTEX, E_OUTOFMEMORY);
    assert(!device.shader_list && !allocates && !make_residents && !frees);
    /* The runtime only hears "out of memory"; the driver's report is counted
     * under the stage and cause: one so far, and this call is the second. */
    const LONG failed_vertex = OSVGPU_REPORT_SHADER | (LONG)(OSVGPU_SHADER_VERTEX << 20) |
        (LONG)((ULONG)E_OUTOFMEMORY & 0xfffffu);
    assert(osvgpu_report_count(failed_vertex) == 2);
    fail_compile = FALSE;
    fail_allocate = TRUE;
    create_image(&funcs, handle, OSVGPU_SHADER_VERTEX, E_OUTOFMEMORY);
    assert(!device.shader_list && allocates == 1 && frees == 1 && !make_residents && !deallocates && !evicts);
    /* The offline callback published no allocation. Reclaim its retained
     * VAD here after confirming the UMD preserved uncertain backing. */
    assert(uncertain_backing && !memcmp(uncertain_backing, images[OSVGPU_SHADER_VERTEX].sph, 128));
    assert(VirtualFree(uncertain_backing, 0, MEM_RELEASE));
    fail_allocate = FALSE;
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
    assert(device.qualify_geometry_draw);
#endif

    D3D10DDI_HSHADER vs = create_image(&funcs, handle, OSVGPU_SHADER_VERTEX, S_OK);
    D3D10DDI_HSHADER ps = create_image(&funcs, handle, OSVGPU_SHADER_PIXEL, S_OK);
    funcs.pfnVsSetShader(handle, vs);
    funcs.pfnPsSetShader(handle, ps);
    bound_uploads[OSVGPU_SHADER_VERTEX] = ((osvgpu_umd_shader *)vs.pDrvPrivate)->program_resource.allocation;
    bound_uploads[OSVGPU_SHADER_PIXEL] = ((osvgpu_umd_shader *)ps.pDrvPrivate)->program_resource.allocation;
    osvgpu_umd_resource target = {.device = &device, .allocated = TRUE, .resident = TRUE,
        .allocation = 200, .desc = {.width = 32, .height = 32, .pitch = 128, .format = DXGI_FORMAT_R8G8B8A8_UNORM}};
    osvgpu_umd_rtv view = {.resource = &target, .format = DXGI_FORMAT_R8G8B8A8_UNORM};
    osvgpu_umd_resource vertex = {.device = &device, .allocated = TRUE, .resident = TRUE,
        .allocation = 201, .desc = {.width = 48, .height = 1, .pitch = 48,
                                    .flags = OSVGPU_UMD_RESOURCE_BUFFER}};
    osvgpu_umd_layout layout = {.count = 1};
    layout.elements[0].Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    device.input_layout = &layout;
    device.vertex_buffers[0] = &vertex;
    device.vertex_strides[0] = 16;
    device.topology = D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    device.render_targets[0] = &view;
    device.render_target_count = device.viewport_count = 1;
    device.viewports[0] = (D3D10_DDI_VIEWPORT){0, 0, 32, 32, 0, 1};

    funcs.pfnDraw(handle, 3, 0);
    assert(renders == 1 && errors == 2 && make_residents == 2);
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
    assert(OsvgpuGeometryQualificationReceipt(&created, &drawn, &draws, &used_gs));
    assert(created == (ULONG_PTR)&device && drawn == created && draws == 1 && !used_gs);
    assert(OsvgpuGeometryQualificationReceipt(&created, &drawn, &draws, &used_gs));
    assert(!drawn && !draws);
#endif
    retry_shader_replacement(&funcs, handle, REPLACEMENT_PIXEL, vs, ps);
    retry_shader_replacement(&funcs, handle, OSVGPU_SHADER_VERTEX, vs, ps);

    D3D10DDI_HSHADER gs = create_image(&funcs, handle, OSVGPU_SHADER_GEOMETRY, S_OK);
    funcs.pfnGsSetShader(handle, gs);
    assert(device.shaders[OSVGPU_SHADER_GEOMETRY] == gs.pDrvPrivate);
    funcs.pfnGsSetShader(handle, (D3D10DDI_HSHADER){0});
    assert(!device.shaders[OSVGPU_SHADER_GEOMETRY] && frees == 5 && deallocates == 4);
    if (OSVGPU_INTERNAL_GEOMETRY_DRAW)
        check_live_image(gs.pDrvPrivate);
    funcs.pfnDraw(handle, 3, 0);
    assert(renders == 10 && errors == 4);
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
    funcs.pfnGsSetShader(handle, gs);
    bound_uploads[OSVGPU_SHADER_GEOMETRY] = ((osvgpu_umd_shader *)gs.pDrvPrivate)->program_resource.allocation;
    gs = replace_bound_shader(&funcs, handle, OSVGPU_SHADER_GEOMETRY, gs);
    assert(OsvgpuGeometryQualificationReceipt(&created, &drawn, &draws, &used_gs));
    funcs.pfnDraw(handle, 3, 0);
    assert(OsvgpuGeometryQualificationReceipt(&created, &drawn, &draws, &used_gs));
    assert(created == (ULONG_PTR)&device && drawn == created && draws == 1 && used_gs);
    puts("PASS: production device and single-use draw receipts");

    if (sm5) {
        struct archive rejected = {0};
        load_dxbc(&rejected, argv[10]);
        assert(rejected.tokens[0] == 0x00020050);
        struct archive admitted = images[OSVGPU_SHADER_GEOMETRY];
        images[OSVGPU_SHADER_GEOMETRY] = rejected;
        osvgpu_umd_shader *head = device.shader_list;
        UINT old_allocates = allocates, old_frees = frees;
        create_image(&funcs, handle, OSVGPU_SHADER_GEOMETRY, D3DDDIERR_DEVICEREMOVED);
        images[OSVGPU_SHADER_GEOMETRY] = admitted;
        assert(device.shader_list == head && device.shaders[OSVGPU_SHADER_GEOMETRY] == gs.pDrvPrivate);
        assert(allocates == old_allocates && frees == old_frees);
        UINT old_renders = renders;
        funcs.pfnDraw(handle, 3, 0);
        assert(renders == old_renders + 1 && errors == 5);
        puts("PASS: rejected SM5 GS create preserves the original binding and submission");
    }
#else
    vs = replace_bound_shader(&funcs, handle, OSVGPU_SHADER_VERTEX, vs);
    ps = replace_bound_shader(&funcs, handle, OSVGPU_SHADER_PIXEL, ps);
    funcs.pfnGsSetShader(handle, gs);
    UINT old_renders = renders;
    UINT old_errors = errors;
    funcs.pfnDraw(handle, 3, 0);
    /* Public triangle-passthrough GS uses the VS/PS submission and never
     * owns a native geometry backing. */
    assert(renders == old_renders + 1 && errors == old_errors);
#endif

    const void *gs_backing = OSVGPU_INTERNAL_GEOMETRY_DRAW ? shader_backing(gs) : NULL;
    teardown_backings[0] = shader_backing(vs);
    teardown_backings[1] = shader_backing(ps);
    funcs.pfnDestroyShader(handle, gs);
    funcs.pfnDestroyShader(handle, gs);
    assert(!device.shaders[OSVGPU_SHADER_GEOMETRY] && !((osvgpu_umd_shader *)gs.pDrvPrivate)->magic);
    assert(device.shaders[OSVGPU_SHADER_VERTEX] == vs.pDrvPrivate);
    assert(device.shaders[OSVGPU_SHADER_PIXEL] == ps.pDrvPrivate);
    check_live_image(vs.pDrvPrivate);
    check_live_image(ps.pDrvPrivate);
    if (gs_backing) check_released(gs_backing);
    free(gs.pDrvPrivate);
    bound_uploads[OSVGPU_SHADER_GEOMETRY] = 0;
    const UINT before_unbound = renders, errors_before_unbound = errors;
    funcs.pfnDraw(handle, 3, 0);
    assert(renders == before_unbound + 1 && errors == errors_before_unbound);

    /* Device destruction also handles shaders whose runtime storage is live. */
    funcs.pfnDestroyDevice(handle);
    assert(!device.shader_list && !device.compiler_module);
    for (UINT i = 0; i < ARRAYSIZE(device.shaders); ++i) assert(!device.shaders[i]);
    for (UINT i = 0; i < ARRAYSIZE(uploads); ++i)
        assert(!uploads[i].handle && !uploads[i].residency_reference && !uploads[i].backing);
    assert(!((osvgpu_umd_shader *)vs.pDrvPrivate)->magic && !((osvgpu_umd_shader *)ps.pDrvPrivate)->magic);
    const UINT replacements = OSVGPU_INTERNAL_GEOMETRY_DRAW ? 1 : 2;
    const UINT native_gs = OSVGPU_INTERNAL_GEOMETRY_DRAW ? 1 : 0;
    assert(queues_destroyed == 1 && allocates == 7 + native_gs + replacements &&
        evicts == 4 + native_gs + replacements);
    assert(make_residents == allocates - 1 && deallocates == make_residents && frees == allocates);
    memset(teardown_backings, 0, sizeof(teardown_backings));
    memset(bound_uploads, 0, sizeof(bound_uploads));
    free(vs.pDrvPrivate);
    free(ps.pDrvPrivate);
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
    printf("PASS: gated %s replacement, draw references and cleanup\n",
           sm5 ? "gs_5_0" : "GS");
#else
    puts("PASS: public VS/PS replacement, draw references, GS passthrough and cleanup");
#endif
    /* A failed wait is terminal. Exercise it on a fresh device. */
    assert(osvgpu_create_device(open.hAdapter, &args) == S_OK);
    assert(osvgpu_load_compiler(&device) == S_OK);
    real_compile = device.compile_native;
    real_free = device.free_native;
    device.compile_native = compile_image;
    device.free_native = free_image;
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
    assert(device.qualify_geometry_draw);
#endif
    const UINT errors_before_wait = errors;
    fail_wait = TRUE;
    create_image(&funcs, handle, OSVGPU_INTERNAL_GEOMETRY_DRAW ? OSVGPU_SHADER_GEOMETRY :
        OSVGPU_SHADER_VERTEX, D3DDDIERR_DEVICEREMOVED);
    assert(errors == errors_before_wait + 1 && !device.shader_list &&
        !device.shaders[OSVGPU_SHADER_GEOMETRY] && !device.shaders[OSVGPU_SHADER_VERTEX]);
    assert(waits == 1 && allocates == 8 + native_gs + replacements && evicts == 5 + native_gs + replacements);
    assert(make_residents == allocates - 1 && deallocates == make_residents && frees == allocates);
    teardown_backings[0] = last_deallocated_backing;
    check_released(teardown_backings[0]);
    funcs.pfnDestroyDevice(handle);
    assert(queues_destroyed == 2);
    assert(osvgpu_close_adapter(open.hAdapter) == S_OK);
    puts("PASS: pending residency wait failure, eviction and teardown");
    return 0;
}
