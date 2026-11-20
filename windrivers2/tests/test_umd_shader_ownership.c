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
};

static struct archive images[3];
static struct {
    const BYTE *backing;
    D3DKMT_HANDLE handle;
    BOOL resident;
    UINT stage;
    BOOL callback_owned;
} uploads[8];
static D3DKMT_HANDLE bound_uploads[ARRAYSIZE(images)];

static UINT stage, allocates, evicts, deallocates, frees, errors, waits;
static HRESULT last_error;
static BOOL fail_wait, fail_allocate, fail_compile;
static void *uncertain_backing;
static const void *last_deallocated_backing;
static const struct osvgpu_compiled_program *last_freed_program;
static osvgpu_compiler_compile_fn real_compile;
static osvgpu_compiler_free_fn real_free;

static void check_private(const osvgpu_umd_shader *shader)
{
    const struct archive *image = &images[shader->stage];
    assert(shader->dwords == image->dwords);
    assert(!memcmp(shader->code, image->tokens, image->dwords * sizeof(UINT)));
    assert(shader->signatures.NumInputSignatureEntries == image->input_count);
    assert(shader->signatures.NumOutputSignatureEntries == image->output_count);
    assert(!memcmp(shader->signatures.pInputSignature, image->inputs,
                   image->input_count * sizeof(image->inputs[0])));
    assert(!memcmp(shader->signatures.pOutputSignature, image->outputs,
                   image->output_count * sizeof(image->outputs[0])));
    assert(shader->program.code_bytes == image->code_bytes && shader->program.gprs == 24);
    assert(!memcmp(shader->program.sph, image->sph, sizeof(image->sph)));
    assert(!memcmp(shader->program.code, image->code, image->code_bytes));
}

static int compile_image(const struct osvgpu_compile_request *request,
    struct osvgpu_compiled_program *program, char *error, uint32_t bytes)
{
    if (fail_compile) return OSVGPU_COMPILE_NOMEM;
    int result = real_compile(request, program, error, bytes);
    if (result) fprintf(stderr, "Compiler stage %u: %s (%d)\n", request->stage, error, result);
    return result;
}

static void free_image(struct osvgpu_compiled_program *program)
{
    const struct archive *image = &images[program->stage];
    assert(program->code && program->code_bytes == image->code_bytes);
    assert(!memcmp(program->code, image->code, image->code_bytes));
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
    const struct archive *image = &images[stage];
    BOOL callback_owned = FALSE;
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
    if (!backing) {
        const struct osvgpu_qualify_program_upload *upload = info->pPrivateDriverData;
        assert(info->PrivateDriverDataSize == offsetof(struct osvgpu_qualify_program_upload, image) +
            sizeof(image->sph) + image->code_bytes);
        assert(upload->magic == OSVGPU_QUALIFY_PROGRAM_MAGIC && upload->stage == stage);
        assert(upload->gprs == 24 && upload->image_bytes == sizeof(image->sph) + image->code_bytes);
        assert(!fail_allocate);
        void *copy = VirtualAlloc(NULL, sizeof(upload->image), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        assert(copy);
        memcpy(copy, upload->image, upload->image_bytes);
        backing = copy;
        callback_owned = TRUE;
    } else
#endif
    {
        MEMORY_BASIC_INFORMATION region;
        assert(info->PrivateDriverDataSize == sizeof(*desc));
        assert(desc->magic == OSVGPU_UMD_RESOURCE_MAGIC && desc->flags == OSVGPU_UMD_RESOURCE_BUFFER);
        assert(desc->user_address == (UINT64)(ULONG_PTR)backing);
        assert(desc->height == 1 && desc->width == 128 + image->code_bytes);
        assert(desc->pitch == desc->width && desc->allocation_bytes == 4096);
        assert(VirtualQuery(backing, &region, sizeof(region)) && region.Protect == PAGE_READWRITE);
        for (UINT i = desc->width; i < desc->allocation_bytes; ++i) assert(backing[i] == 0);
    }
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
    uploads[slot].stage = stage;
    uploads[slot].callback_owned = callback_owned;
    uploads[slot].handle = info->hAllocation = 100 + slot;
    return S_OK;
}

static HRESULT APIENTRY resident_image(HANDLE device, D3DDDI_MAKERESIDENT *args)
{
    assert(device && args->NumAllocations == 1 && args->hPagingQueue == 2);
    UINT slot = *args->AllocationList - 100;
    assert(slot < ARRAYSIZE(uploads) && uploads[slot].handle == *args->AllocationList);
    assert(!uploads[slot].resident);
    uploads[slot].resident = TRUE;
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
    assert(device && args->NumAllocations == 1);
    UINT slot = *args->AllocationList - 100;
    assert(slot < ARRAYSIZE(uploads) && uploads[slot].handle && uploads[slot].resident);
    uploads[slot].resident = FALSE;
    ++evicts;
    return S_OK;
}

static HRESULT APIENTRY deallocate_image(HANDLE device, const D3DDDICB_DEALLOCATE *args)
{
    assert(device && !args->hResource && args->NumAllocations == 1);
    UINT slot = *args->HandleList - 100;
    assert(slot < ARRAYSIZE(uploads) && uploads[slot].handle && !uploads[slot].resident);
    const struct archive *image = &images[uploads[slot].stage];
    assert(!memcmp(uploads[slot].backing, image->sph, sizeof(image->sph)));
    assert(!memcmp(uploads[slot].backing + sizeof(image->sph), image->code, image->code_bytes));
    last_deallocated_backing = uploads[slot].backing;
    if (uploads[slot].callback_owned)
        assert(VirtualFree((void *)uploads[slot].backing, 0, MEM_RELEASE));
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

static void load_archive(struct archive *image, char **paths)
{
    UINT dxbc[1024];
    size_t bytes = read_file(paths[0], dxbc, sizeof(dxbc));
    assert(bytes >= 32 && dxbc[0] == 0x43425844 && dxbc[6] == bytes);
    assert(dxbc[7] <= (bytes - 32) / 4);
    for (UINT i = 0; i < dxbc[7]; ++i) {
        UINT offset = dxbc[8 + i];
        assert(!(offset % 4) && offset <= bytes - 8);
        const UINT *chunk = dxbc + offset / 4;
        assert(chunk[1] <= bytes - offset - 8);
        if (chunk[0] == 0x52444853) { /* SHDR */
            assert(chunk[1] >= 8 && !(chunk[1] % 4) && chunk[3] == chunk[1] / 4);
            image->dwords = chunk[3];
            memcpy(image->tokens, chunk + 2, chunk[1]);
        } else if (chunk[0] == 0x4e475349 || chunk[0] == 0x4e47534f) { /* ISGN / OSGN */
            BOOL input = chunk[0] == 0x4e475349;
            assert(chunk[1] >= 8 && chunk[2] <= 128 && chunk[2] <= (chunk[1] - 8) / 24);
            D3D10DDIARG_SIGNATURE_ENTRY *entries = input ? image->inputs : image->outputs;
            for (UINT j = 0; j < chunk[2]; ++j) {
                const UINT *entry = chunk + 4 + 6 * j;
                entries[j] = (D3D10DDIARG_SIGNATURE_ENTRY){entry[2], entry[4], entry[5] & 15};
            }
            *(input ? &image->input_count : &image->output_count) = chunk[2];
        }
    }
    assert(image->dwords);
    assert(read_file(paths[1], image->sph, sizeof(image->sph)) == sizeof(image->sph));
    image->code_bytes = read_file(paths[2], image->code, sizeof(image->code));
}

static D3D10DDI_HSHADER create_image(D3D10DDI_DEVICEFUNCS *funcs, D3D10DDI_HDEVICE device,
    UINT shader_stage, HRESULT expected)
{
    stage = shader_stage;
    struct archive *caller = malloc(sizeof(*caller));
    assert(caller);
    *caller = images[stage];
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
    create[stage](device, caller->tokens, shader, (D3D10DDI_HRTSHADER){0}, &io);
    SecureZeroMemory(caller, sizeof(*caller));
    free(caller);
    if (FAILED(expected)) {
        assert(errors == old_errors + 1 && last_error == expected);
        for (SIZE_T i = 0; i < bytes; ++i) assert(!((BYTE *)shader.pDrvPrivate)[i]);
        free(shader.pDrvPrivate); /* runtime need not call DestroyShader */
        return (D3D10DDI_HSHADER){0};
    }
    assert(errors == old_errors);
    check_private(shader.pDrvPrivate);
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

static HRESULT APIENTRY destroy_queue(HANDLE device, const D3DDDI_DESTROYPAGINGQUEUE *args)
{
    assert(device && args->hPagingQueue == 2);
    assert(deallocates + 1 == allocates && frees == allocates && evicts == deallocates);
    return S_OK;
}

static HRESULT APIENTRY render(HANDLE device, D3DDDICB_RENDER *args)
{
    const struct osvgpu_wddm_draw *command = &packet.draw;
    assert(device);
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
    if (bound_uploads[OSVGPU_SHADER_GEOMETRY]) {
        assert(args->CommandLength == sizeof(packet) && args->NumAllocations == 5);
        assert(command->operation == OSVGPU_WDDM_COMMAND_GEOMETRY_DRAW);
        assert(packet.gs < args->NumAllocations);
        assert(refs[packet.gs].hAllocation == bound_uploads[OSVGPU_SHADER_GEOMETRY]);
        assert(packet.gs_bytes == images[OSVGPU_SHADER_GEOMETRY].code_bytes && packet.gs_gprs == 24);
    } else
#endif
    {
        assert(args->CommandLength == sizeof(*command) && args->NumAllocations == 4);
        assert(command->operation == OSVGPU_WDDM_COMMAND_DRAW);
    }
    assert(command->vs < args->NumAllocations && command->ps < args->NumAllocations);
    assert(refs[command->vs].hAllocation == bound_uploads[OSVGPU_SHADER_VERTEX]);
    assert(refs[command->ps].hAllocation == bound_uploads[OSVGPU_SHADER_PIXEL]);
    assert(command->vs_bytes == images[OSVGPU_SHADER_VERTEX].code_bytes);
    assert(command->ps_bytes == images[OSVGPU_SHADER_PIXEL].code_bytes);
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
    UINT slot = allocation - 100;
    assert(slot < ARRAYSIZE(uploads) && uploads[slot].handle == allocation);
    assert(uploads[slot].resident && uploads[slot].stage == shader->stage);
    const struct archive *image = &images[shader->stage];
    const BYTE *backing = uploads[slot].backing;
    assert(!memcmp(backing, image->sph, sizeof(image->sph)));
    assert(!memcmp(backing + sizeof(image->sph), image->code, image->code_bytes));
    check_private(shader);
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
    const void *original_backing = uploads[original_allocation - 100].backing;
    UINT old_frees = frees, old_evicts = evicts, old_deallocates = deallocates;
    UINT old_errors = errors, old_renders = renders, old_allocates = allocates;
    assert(device->shaders[shader_stage] == original);

    D3D10DDI_HSHADER replacement = create_image(funcs, handle, shader_stage, S_OK);
    osvgpu_umd_shader *next = replacement.pDrvPrivate;
    D3DKMT_HANDLE next_allocation = next->program_resource.allocation;
    assert(next != original && next->program.code != original->program.code);
    assert(next_allocation != original_allocation && allocates == old_allocates + 1);
    check_live_image(next);
    const void *next_backing = uploads[next_allocation - 100].backing;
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
    return replacement;
}

static const void *shader_backing(D3D10DDI_HSHADER handle)
{
    const osvgpu_umd_shader *shader = handle.pDrvPrivate;
    return uploads[shader->program_resource.allocation - 100].backing;
}

int main(int argc, char **argv)
{
    assert(argc == 10); /* pixel, vertex, geometry, each DXBC / SPH / code */
    for (UINT i = 0; i < ARRAYSIZE(images); ++i) {
        load_archive(&images[i], argv + 1 + 3 * i);
        assert(images[i].tokens[0] >> 16 == i);
    }
    const D3DDDI_DEVICECALLBACKS callbacks = {
        .pfnAllocateCb = allocate_image, .pfnDeallocateCb = deallocate_image,
        .pfnMakeResidentCb = resident_image, .pfnEvictCb = evict_image,
        .pfnWaitForSynchronizationObjectFromCpuCb = wait_image,
        .pfnCreateContextCb = create_context, .pfnDestroyContextCb = destroy_context,
        .pfnCreatePagingQueueCb = create_queue, .pfnDestroyPagingQueueCb = destroy_queue,
        .pfnEscapeCb = escape, .pfnLockCb = lock, .pfnUnlockCb = unlock, .pfnRenderCb = render,
    };
    const D3D10DDI_CORELAYER_DEVICECALLBACKS core = {.pfnSetErrorCb = record_error};
    osvgpu_umd_adapter adapter = {0};
    osvgpu_umd_device device;
    D3D10DDI_HDEVICE handle = {&device};
    D3D10DDI_DEVICEFUNCS funcs;
    D3D10DDIARG_CREATEDEVICE args = {
        .Interface = D3D10_0_7_DDI_INTERFACE_VERSION, .hDrvDevice = handle,
        .hRTDevice = {(HANDLE)1}, .hRTCoreLayer = {(HANDLE)2}, .pDeviceFuncs = &funcs,
        .pKTCallbacks = &callbacks, .pUMCallbacks = &core,
    };
    assert(osvgpu_create_device((D3D10DDI_HADAPTER){&adapter}, &args) == S_OK);
    assert(osvgpu_load_compiler(&device) == S_OK);
    real_compile = device.compile_native;
    real_free = device.free_native;
    device.compile_native = compile_image;
    device.free_native = free_image;

    fail_compile = TRUE;
    create_image(&funcs, handle, OSVGPU_SHADER_VERTEX, E_OUTOFMEMORY);
    assert(!device.shader_list && !allocates && !frees);
    fail_compile = FALSE;
    fail_allocate = TRUE;
    create_image(&funcs, handle, OSVGPU_SHADER_VERTEX, E_OUTOFMEMORY);
    assert(!device.shader_list && allocates == 1 && frees == 1 && !deallocates && !evicts);
    /* The offline callback published no allocation. Reclaim its retained
     * VAD here after confirming the UMD preserved uncertain backing. */
    assert(uncertain_backing && !memcmp(uncertain_backing, images[OSVGPU_SHADER_VERTEX].sph, 128));
    assert(VirtualFree(uncertain_backing, 0, MEM_RELEASE));
    fail_allocate = FALSE;
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
    device.qualify_geometry_draw = TRUE;
#endif

    D3D10DDI_HSHADER vs = create_image(&funcs, handle, OSVGPU_SHADER_VERTEX, S_OK);
    D3D10DDI_HSHADER ps = create_image(&funcs, handle, OSVGPU_SHADER_PIXEL, S_OK);
    funcs.pfnVsSetShader(handle, vs);
    funcs.pfnPsSetShader(handle, ps);
    bound_uploads[OSVGPU_SHADER_VERTEX] = ((osvgpu_umd_shader *)vs.pDrvPrivate)->program_resource.allocation;
    bound_uploads[OSVGPU_SHADER_PIXEL] = ((osvgpu_umd_shader *)ps.pDrvPrivate)->program_resource.allocation;
    osvgpu_umd_shader *previous = device.shader_list;
    fail_wait = TRUE;
    create_image(&funcs, handle, OSVGPU_SHADER_GEOMETRY, D3DDDIERR_DEVICEREMOVED);
    assert(device.shader_list == previous && !device.shaders[OSVGPU_SHADER_GEOMETRY]);
    assert(device.shaders[OSVGPU_SHADER_VERTEX] == vs.pDrvPrivate);
    assert(device.shaders[OSVGPU_SHADER_PIXEL] == ps.pDrvPrivate);
    assert(waits == 1 && evicts == 1 && deallocates == 1 && frees == 2);
    check_released(last_deallocated_backing);
    fail_wait = FALSE;
    D3D10DDI_HSHADER gs = create_image(&funcs, handle, OSVGPU_SHADER_GEOMETRY, S_OK);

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
    assert(renders == 1 && errors == 3);
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
    device.qualify_geometry_draw = FALSE;
#endif
    funcs.pfnGsSetShader(handle, gs);
    assert(device.shaders[OSVGPU_SHADER_GEOMETRY] == gs.pDrvPrivate);
    funcs.pfnDraw(handle, 3, 0);
    assert(renders == 1 && errors == 4 && last_error == D3DDDIERR_DEVICEREMOVED);
    funcs.pfnGsSetShader(handle, (D3D10DDI_HSHADER){0});
    assert(!device.shaders[OSVGPU_SHADER_GEOMETRY] && frees == 2 && deallocates == 1);
    check_private(gs.pDrvPrivate);
    funcs.pfnDraw(handle, 3, 0);
    assert(renders == 2 && errors == 4);
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
    device.qualify_geometry_draw = TRUE;
    funcs.pfnGsSetShader(handle, gs);
    bound_uploads[OSVGPU_SHADER_GEOMETRY] = ((osvgpu_umd_shader *)gs.pDrvPrivate)->program_resource.allocation;
    gs = replace_bound_shader(&funcs, handle, OSVGPU_SHADER_GEOMETRY, gs);
    device.qualify_geometry_draw = FALSE;
    funcs.pfnDraw(handle, 3, 0);
    assert(renders == 5 && errors == 5 && last_error == D3DDDIERR_DEVICEREMOVED);
#else
    vs = replace_bound_shader(&funcs, handle, OSVGPU_SHADER_VERTEX, vs);
    ps = replace_bound_shader(&funcs, handle, OSVGPU_SHADER_PIXEL, ps);
    funcs.pfnGsSetShader(handle, gs);
#endif

    const void *gs_backing = shader_backing(gs);
    const void *vs_backing = shader_backing(vs);
    const void *ps_backing = shader_backing(ps);
    funcs.pfnDestroyShader(handle, gs);
    funcs.pfnDestroyShader(handle, gs);
    assert(!device.shaders[OSVGPU_SHADER_GEOMETRY] && !((osvgpu_umd_shader *)gs.pDrvPrivate)->magic);
    assert(device.shaders[OSVGPU_SHADER_VERTEX] == vs.pDrvPrivate);
    assert(device.shaders[OSVGPU_SHADER_PIXEL] == ps.pDrvPrivate);
    check_private(vs.pDrvPrivate);
    check_private(ps.pDrvPrivate);
    check_released(gs_backing);
    free(gs.pDrvPrivate);

    /* Device destruction also handles shaders whose runtime storage is live. */
    funcs.pfnDestroyDevice(handle);
    assert(!device.shader_list && !device.compiler_module);
    for (UINT i = 0; i < ARRAYSIZE(device.shaders); ++i) assert(!device.shaders[i]);
    for (UINT i = 0; i < ARRAYSIZE(uploads); ++i)
        assert(!uploads[i].handle && !uploads[i].resident && !uploads[i].backing);
    assert(!((osvgpu_umd_shader *)vs.pDrvPrivate)->magic && !((osvgpu_umd_shader *)ps.pDrvPrivate)->magic);
    const UINT replacements = OSVGPU_INTERNAL_GEOMETRY_DRAW ? 1 : 2;
    assert(allocates == 5 + replacements && evicts == 4 + replacements);
    assert(deallocates == evicts && frees == allocates);
    check_released(vs_backing);
    check_released(ps_backing);
    free(vs.pDrvPrivate);
    free(ps.pDrvPrivate);
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
    puts("PASS: gated GS replacement, draw references, gate rejection and cleanup");
#else
    puts("PASS: public VS/PS replacement, draw references, GS rejection and cleanup");
#endif
    return 0;
}
