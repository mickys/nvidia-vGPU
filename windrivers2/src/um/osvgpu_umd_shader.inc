/* Shader object lifetime, stage state and eager native-code cache.
 * Compilation by itself is not evidence of GPU shader execution. */
#define OSVGPU_SHADER_HANDLE_MAGIC 0x5347564fu
#define OSVGPU_SHADER_MAX_SIGNATURES 128u
#define OSVGPU_SO_MAX_DECLARATIONS 128u
struct osvgpu_umd_shader {
    UINT magic;
    osvgpu_umd_device *device;
    D3D10DDI_HRTSHADER runtime_shader;
    UINT stage;
    UINT dwords;
    UINT compute_local_x, compute_uav_slot;
    HRESULT native_status;
    struct osvgpu_compiled_program program;
    uint32_t array_mask[4];
    uint32_t cube_mask[4];
    uint32_t texture_1d_mask[4];
    BOOL scene_pairs;
    BOOL triangle_passthrough;
    osvgpu_umd_resource program_resource;
#ifdef OSVGPU_TEST_INLINE_GEOMETRY_PROGRAMS
    BOOL driver_owned_program;
#endif
    osvgpu_umd_shader *next;
    D3D10DDIARG_STAGE_IO_SIGNATURES signatures;
    UINT so_stride[4];
    BOOL so_no_raster;
    UINT so_count;
    D3D10DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY so_entries[OSVGPU_SO_MAX_DECLARATIONS];
#if OSVGPU_INTERNAL_D3D11_DDI
    D3D11DDIARG_TESSELLATION_IO_SIGNATURES tessellation_signatures;
#endif
    UINT code[];
};

#include "osvgpu_umd_compiler_loader.inc"

static HRESULT osvgpu_load_compiler(osvgpu_umd_device *device)
{
    if (device->compiler_attempted) return device->compiler_status;
    HRESULT status = osvgpu_open_compiler(&device->compiler_module);
    if (FAILED(status)) goto done;
    FARPROC proc = GetProcAddress(device->compiler_module, "osvgpu_compiler_compile");
    memcpy(&device->compile_native, &proc, sizeof(device->compile_native));
    proc = GetProcAddress(device->compiler_module, "osvgpu_compiler_free");
    memcpy(&device->free_native, &proc, sizeof(device->free_native));
    if (!device->compile_native || !device->free_native) {
        FreeLibrary(device->compiler_module); device->compiler_module = NULL;
        device->compile_native = NULL; device->free_native = NULL;
        status = HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND); goto done;
    }
    proc = GetProcAddress(device->compiler_module, "osvgpu_compiler_compile_array");
    memcpy(&device->compile_array, &proc, sizeof(device->compile_array));
    proc = GetProcAddress(device->compiler_module, "osvgpu_compiler_compile_cube");
    memcpy(&device->compile_cube, &proc, sizeof(device->compile_cube));
    proc = GetProcAddress(device->compiler_module, "osvgpu_compiler_compile_1d");
    memcpy(&device->compile_1d, &proc, sizeof(device->compile_1d));
    osvgpu_redirect_compiler_scratch(device->compiler_module);
    /* Every unload of the compiler leaks a thread-local storage slot, and a
     * process that keeps creating devices runs out of them. Keep a usable
     * compiler loaded; later devices get the same module. */
    HMODULE pinned;
    (void)GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
        (LPCWSTR)(ULONG_PTR)device->compile_native, &pinned);
    status = S_OK;
done:
    if (status == HRESULT_FROM_WIN32(ERROR_NOT_ENOUGH_MEMORY))
        status = E_OUTOFMEMORY;
    /* Retry memory exhaustion. Cache successful loads and durable package
     * failures on this device only. */
    device->compiler_status = status;
    device->compiler_attempted = status != E_OUTOFMEMORY;
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("Load shader compiler", status);
#endif
    return status;
}

/* All internal buffers pair hResource=NULL allocation with handle-list
 * deallocation. Published backing is retained on uncertain callback failures. */
static HRESULT osvgpu_allocate_internal_buffer_data(osvgpu_umd_resource *resource,
    void *private_data, UINT private_bytes)
{
    osvgpu_umd_device *device=resource->device;
    D3DDDICB_ALLOCATE allocate;D3DDDI_ALLOCATIONINFO2 info;HRESULT status;
    memset(&allocate, 0, sizeof(allocate)); memset(&info, 0, sizeof(info));
    info.pSystemMem = resource->pixels;
    info.pPrivateDriverData = private_data;
    info.PrivateDriverDataSize = private_bytes;
    allocate.NumAllocations = 1; allocate.pAllocationInfo2 = &info;
    status = device->callbacks->pfnAllocateCb(device->runtime_device.handle, &allocate);
    if (FAILED(status)) {
        /* KMD can retain a published MDL after an uncertain remote failure.
         * Without a returned allocation handle, ownership cannot be resolved
         * here. Preserve its VAD until device/process teardown. */
        resource->pixels = NULL;
        return status;
    }
    if (!info.hAllocation) {
        /* A successful callback without a usable handle violates the contract.
         * Preserve backing rather than unpin memory of uncertain ownership. */
        resource->pixels = NULL;
        return E_FAIL;
    }
    resource->allocation = info.hAllocation; resource->allocated = TRUE;
    status = osvgpu_make_resource_resident(resource);
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("Internal buffer allocation", (HRESULT)resource->allocation);
    osvgpu_trace_status("Internal buffer resident", status);
#endif
    return status;
}

static HRESULT osvgpu_allocate_internal_buffer(osvgpu_umd_resource *resource)
{
    return osvgpu_allocate_internal_buffer_data(resource, &resource->desc, sizeof(resource->desc));
}

#ifdef OSVGPU_TEST_INLINE_GEOMETRY_PROGRAMS
/* Offline callback contract. The private blob is copied during AllocateCb.
 * The receiving driver owns its copy and retires it by allocation handle. */
#define OSVGPU_QUALIFY_PROGRAM_MAGIC 0x5047564fu
struct osvgpu_qualify_program_upload {
    UINT magic, stage, gprs, image_bytes;
    BYTE image[4096];
};

static HRESULT osvgpu_upload_qualification_program(osvgpu_umd_shader *shader,
    size_t allocation_bytes)
{
    struct osvgpu_qualify_program_upload upload = {0};
    osvgpu_umd_resource *resource = &shader->program_resource;
    size_t used_bytes;
    if (allocation_bytes != sizeof(upload.image) ||
        osvgpu_shader_image_pack(shader->program.sph, shader->program.code,
            shader->program.code_bytes, upload.image, allocation_bytes, &used_bytes))
        return DXGI_ERROR_UNSUPPORTED;

    upload.magic = OSVGPU_QUALIFY_PROGRAM_MAGIC;
    upload.stage = shader->stage;
    upload.gprs = shader->program.gprs;
    upload.image_bytes = (UINT)used_bytes;
    resource->desc.width = resource->desc.pitch = upload.image_bytes;
    HRESULT status = osvgpu_allocate_internal_buffer_data(resource, &upload,
        offsetof(struct osvgpu_qualify_program_upload, image) + upload.image_bytes);
    shader->driver_owned_program = SUCCEEDED(status);
    return status;
}
#endif

/* Native programs are device-private allocations, not fake runtime resources.
 * pfnAllocateCb(hResource=NULL) and handle-list deallocation are paired. */
static HRESULT osvgpu_upload_shader(osvgpu_umd_shader *shader)
{
    osvgpu_umd_device *device = shader->device;
    osvgpu_umd_resource *resource = &shader->program_resource;
    size_t allocation_bytes, used_bytes;
    if (!device->callbacks || !device->callbacks->pfnAllocateCb ||
        !device->callbacks->pfnDeallocateCb ||
        osvgpu_shader_image_size(shader->program.code_bytes,
            OSVGPU_UMD_MAX_RESOURCE_BYTES, &allocation_bytes))
        return E_INVALIDARG;
    resource->magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
    resource->device = device;
    resource->usage = D3D10_DDI_USAGE_IMMUTABLE;
    resource->desc.magic = OSVGPU_UMD_RESOURCE_MAGIC;
    resource->desc.version = OSVGPU_UMD_RESOURCE_VERSION;
    resource->desc.size = sizeof(resource->desc);
    resource->desc.flags = OSVGPU_UMD_RESOURCE_BUFFER;
    resource->desc.height = 1;
    resource->desc.allocation_bytes = (UINT)allocation_bytes;
#ifdef OSVGPU_TEST_INLINE_GEOMETRY_PROGRAMS
    if (device->qualify_geometry_draw)
        return osvgpu_upload_qualification_program(shader, allocation_bytes);
#endif
    resource->pixels = VirtualAlloc(NULL, allocation_bytes,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!resource->pixels) return E_OUTOFMEMORY;
    if (osvgpu_shader_image_pack(shader->program.sph, shader->program.code,
            shader->program.code_bytes, resource->pixels, allocation_bytes, &used_bytes)) {
        VirtualFree(resource->pixels, 0, MEM_RELEASE); resource->pixels = NULL;
        return E_INVALIDARG;
    }
    resource->desc.width = resource->desc.pitch = (UINT)used_bytes;
    resource->desc.user_address = (UINT64)(ULONG_PTR)resource->pixels;
    return osvgpu_allocate_internal_buffer(resource);

}

static HRESULT osvgpu_release_internal_buffer(osvgpu_umd_resource *resource)
{
    osvgpu_umd_device *device = resource->device;
    HRESULT cleanup = S_OK;
    osvgpu_cancel_render_for_allocation(device, resource->allocation);
    /* No EvictCb: see osvgpu_destroy_resource. */
    if (resource->allocated)
        cleanup = osvgpu_destroy_allocation(device, NULL, &resource->allocation,
            resource->pixels, resource->desc.allocation_bytes);
    else if (resource->pixels)
        VirtualFree(resource->pixels, 0, MEM_RELEASE);
    memset(resource, 0, sizeof(*resource));
    if (FAILED(cleanup)) device->last_error = cleanup;
    return cleanup;
}

static HRESULT osvgpu_release_shader_allocation(osvgpu_umd_shader *shader)
{ return osvgpu_release_internal_buffer(&shader->program_resource); }

/* A scheduler-tracked scratch allocation shared by counted draws on this
 * device. The blocking read lock retires each GPU write before reuse. */
static HRESULT osvgpu_get_zero_cbuf(osvgpu_umd_device *device,osvgpu_umd_resource **out)
{
    if(device->zero_cbuf){
        if(SUCCEEDED(device->zero_cbuf_status))*out=device->zero_cbuf;
        return device->zero_cbuf_status;
    }
    if(!device->callbacks || !device->callbacks->pfnAllocateCb ||
        !device->callbacks->pfnDeallocateCb)return DXGI_ERROR_UNSUPPORTED;
    osvgpu_umd_resource *r=HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,sizeof(*r));
    if(!r)return E_OUTOFMEMORY;
    r->pixels=VirtualAlloc(NULL,65536,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE);
    if(!r->pixels){HeapFree(GetProcessHeap(),0,r);return E_OUTOFMEMORY;}
    r->magic=OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;r->device=device;
    r->usage=D3D10_DDI_USAGE_IMMUTABLE;r->bind_flags=D3D10_DDI_BIND_CONSTANT_BUFFER;
    r->desc.magic=OSVGPU_UMD_RESOURCE_MAGIC;r->desc.version=OSVGPU_UMD_RESOURCE_VERSION;
    r->desc.size=sizeof(r->desc);r->desc.flags=OSVGPU_UMD_RESOURCE_BUFFER;
    r->desc.width=r->desc.pitch=r->desc.allocation_bytes=65536;r->desc.height=1;
    r->desc.user_address=(UINT64)(ULONG_PTR)r->pixels;
    device->zero_cbuf=r; /* cache even uncertain failures; never republish blindly */
    device->zero_cbuf_status=osvgpu_allocate_internal_buffer(r);
    if(SUCCEEDED(device->zero_cbuf_status))*out=r;
    return device->zero_cbuf_status;
}

/* Owned shaders have already passed token framing validation. */
static BOOL osvgpu_declares_texture_1d(const osvgpu_umd_shader *shader)
{
    for (UINT i = 2; i < shader->dwords;) {
        const UINT token = shader->code[i];
        if ((token & 0x0000ffffu) == 0x1058u) /* DCL_RESOURCE, Texture1D */
            return TRUE;
        i += (token & 0x7ffu) == 53u ? shader->code[i + 1] : (token >> 24) & 0x7fu;
    }
    return FALSE;
}

static void osvgpu_compile_owned_shader(osvgpu_umd_shader *shader)
{
    osvgpu_umd_device *device = shader->device;
    struct osvgpu_compiler_signature inputs[OSVGPU_SHADER_MAX_SIGNATURES];
    struct osvgpu_compiler_signature outputs[OSVGPU_SHADER_MAX_SIGNATURES];
    struct osvgpu_compile_request request;
    char error[256] = {0};
    int result;
    shader->native_status = osvgpu_load_compiler(device);
    if (FAILED(shader->native_status)) return;
    memset(&request, 0, sizeof(request));
    request.size = sizeof(request); request.abi = OSVGPU_COMPILER_ABI;
    request.stage = shader->stage; request.sm = 89;
    request.flags = OSVGPU_COMPILE_BOUND_CBUFS | OSVGPU_COMPILE_BOUND_TEXTURES |
        OSVGPU_COMPILE_ZERO_BASED_VERTEX_ID | OSVGPU_COMPILE_BUFFER_LOADS;
    /* No device can bind a multisampled resource as a shader resource, so
     * every Texture2DMS slot is empty (card #188): the 4x colour path admits
     * exactly RENDER_TARGET, or RENDER_TARGET|PRESENT for the discard primary,
     * and the 4x D24S8 path takes DEPTH_STENCIL only. Whoever adds a
     * multisampled shader resource must revisit this flag. */
    request.flags |= OSVGPU_COMPILE_NULL_MULTISAMPLE;
    /* No Texture3D can be created: both the size query and the creation of a
     * resource refuse the dimension, and no shader resource view takes it, so
     * every Texture3D slot is empty (card #216). Whoever adds volume textures
     * must revisit this flag. */
    request.flags |= OSVGPU_COMPILE_NULL_VOLUME;
    /* Preserve the legacy null-read path for shaders outside the 1D sample profile. */
    if (shader->stage == OSVGPU_SHADER_VERTEX || shader->stage == OSVGPU_SHADER_PIXEL)
        request.flags |= OSVGPU_COMPILE_ZERO_1D;
    request.code = shader->code; request.dwords = shader->dwords;
    request.input_count = shader->signatures.NumInputSignatureEntries;
    request.output_count = shader->signatures.NumOutputSignatureEntries;
    request.inputs = inputs; request.outputs = outputs;
    for (UINT i = 0; i < request.input_count; ++i) {
        const D3D10DDIARG_SIGNATURE_ENTRY *s = &shader->signatures.pInputSignature[i];
        inputs[i] = (struct osvgpu_compiler_signature){s->SystemValue, s->Register, s->Mask};
    }
    for (UINT i = 0; i < request.output_count; ++i) {
        const D3D10DDIARG_SIGNATURE_ENTRY *s = &shader->signatures.pOutputSignature[i];
        outputs[i] = (struct osvgpu_compiler_signature){s->SystemValue, s->Register, s->Mask};
    }
    shader->program.size = sizeof(shader->program);
    shader->program.abi = OSVGPU_COMPILER_ABI;
    result = OSVGPU_COMPILE_UNSUPPORTED;
    if (OSVGPU_INTERNAL_TILED_RGBA32_1D && shader->stage == OSVGPU_SHADER_PIXEL &&
        device->compile_1d && device->adapter &&
        (device->adapter->adapter_info.features & OSVGPU_UMD_FEATURE_TILED_RGBA32_1D) &&
        osvgpu_declares_texture_1d(shader)) {
        const UINT flags = request.flags;
        request.flags = (flags & ~OSVGPU_COMPILE_ZERO_1D) | OSVGPU_COMPILE_SAMPLE_1D;
        result = device->compile_1d(&request, &shader->program, error, sizeof(error),
            shader->texture_1d_mask);
        request.flags = flags;
    }
    if (result == OSVGPU_COMPILE_UNSUPPORTED) {
        if (shader->stage == OSVGPU_SHADER_PIXEL && osvgpu_array_sample_capable(device) &&
            device->compile_array) {
            request.flags |= OSVGPU_COMPILE_ARRAY_SAMPLE;
            result = OSVGPU_COMPILE_UNSUPPORTED;
            if (device->adapter->adapter_info.features & OSVGPU_UMD_FEATURE_SCENE_SAMPLER) {
                request.flags |= OSVGPU_COMPILE_SCENE_PAIRS;
                result = device->compile_array(&request, &shader->program, error, sizeof(error),
                    shader->array_mask);
                shader->scene_pairs = result == 0;
                request.flags &= ~OSVGPU_COMPILE_SCENE_PAIRS;
            }
            if (result == OSVGPU_COMPILE_UNSUPPORTED || result == OSVGPU_COMPILE_INVALID)
                result = device->compile_array(&request, &shader->program, error, sizeof(error),
                    shader->array_mask);
        } else {
            result = device->compile_native(&request, &shader->program, error, sizeof(error));
        }
    }
    /* Try the cube profile after the ordinary compiler paths. */
    if (result == OSVGPU_COMPILE_UNSUPPORTED &&
        shader->stage == OSVGPU_SHADER_PIXEL && device->compile_cube) {
        request.flags &= ~OSVGPU_COMPILE_ARRAY_SAMPLE;
        request.flags |= OSVGPU_COMPILE_CUBE_SAMPLE;
        shader->program = (struct osvgpu_compiled_program){
            .size = sizeof(shader->program), .abi = OSVGPU_COMPILER_ABI,
        };
        memset(shader->array_mask, 0, sizeof(shader->array_mask));
        result = device->compile_cube(&request, &shader->program, error, sizeof(error),
            shader->cube_mask);
        if (result == 0 && !(shader->cube_mask[0] | shader->cube_mask[1] |
                             shader->cube_mask[2] | shader->cube_mask[3])) {
            device->free_native(&shader->program);
            result = OSVGPU_COMPILE_UNSUPPORTED;
        }
    }
    /* Packet masks cover fourteen CBs,128SRVs and16samplers per stage. */
    if (result == 0 && ((shader->program.cb_mask & ~0x3fffu) ||
        (shader->program.sampler_mask & ~0xffffu))) {
        device->free_native(&shader->program);
        result = OSVGPU_COMPILE_UNSUPPORTED;
    }
    if(result==0){
        for(UINT i=0;i<4;i++)if(
            ((shader->program.buffer_mask[i] | shader->array_mask[i] | shader->cube_mask[i] |
                shader->texture_1d_mask[i]) &
                ~shader->program.srv_mask[i]) ||
            (shader->program.buffer_mask[i] & (shader->array_mask[i] | shader->cube_mask[i])) ||
            (shader->array_mask[i] & shader->cube_mask[i]) ||
            (shader->texture_1d_mask[i] & (shader->program.buffer_mask[i] |
                shader->array_mask[i] | shader->cube_mask[i]))){
            /* Each typed slot must be an SRV of exactly one dimension. */
            device->free_native(&shader->program);
            result=OSVGPU_COMPILE_UNSUPPORTED;break;
        }
    }
    if (result == 0 && (shader->program.size != sizeof(shader->program) ||
        shader->program.abi != OSVGPU_COMPILER_ABI ||
        shader->program.stage != shader->stage || shader->program.sm != 89 ||
        !shader->program.code || !shader->program.code_bytes ||
        shader->program.code_bytes > OSVGPU_UMD_MAX_RESOURCE_BYTES ||
        shader->program.code_bytes % 16 || !shader->program.gprs ||
        shader->program.gprs > 255)) {
        if (shader->program.code) device->free_native(&shader->program);
        result = OSVGPU_COMPILE_FAILED;
    }
    shader->native_status = result == 0 ? S_OK : result == OSVGPU_COMPILE_NOMEM ?
        E_OUTOFMEMORY : result == OSVGPU_COMPILE_UNSUPPORTED ? DXGI_ERROR_UNSUPPORTED : E_FAIL;
    if (SUCCEEDED(shader->native_status))
        shader->native_status = osvgpu_upload_shader(shader);
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("Shader native result", shader->native_status);
    osvgpu_trace_status("Shader native bytes", (HRESULT)shader->program.code_bytes);
    /* Capture one bounded failed input per stage/process for offline replay.
     * Validated owned tokens/signatures only; no application pointers. */
    if (result != 0 && shader->stage < 2 && shader->dwords <= 512) {
        static volatile LONG captured[2];
        if (InterlockedCompareExchange(&captured[shader->stage],1,0)==0) {
            osvgpu_trace_status("ShaderCapture begin",(HRESULT)GetCurrentProcessId());
            osvgpu_trace_status("ShaderCapture result",(HRESULT)result);
            osvgpu_trace_status("ShaderCapture stage",(HRESULT)shader->stage);
            osvgpu_trace_status("ShaderCapture dwords",(HRESULT)shader->dwords);
            osvgpu_trace_status("ShaderCapture inputs",(HRESULT)request.input_count);
            osvgpu_trace_status("ShaderCapture outputs",(HRESULT)request.output_count);
            for (UINT i=0;i<shader->dwords;i++)
                osvgpu_trace_status("ShaderCapture token",(HRESULT)shader->code[i]);
            for (UINT i=0;i<request.input_count;i++) {
                osvgpu_trace_status("ShaderCapture input sys",(HRESULT)inputs[i].system_value);
                osvgpu_trace_status("ShaderCapture input reg",(HRESULT)inputs[i].reg);
                osvgpu_trace_status("ShaderCapture input mask",(HRESULT)inputs[i].mask);
            }
            for (UINT i=0;i<request.output_count;i++) {
                osvgpu_trace_status("ShaderCapture output sys",(HRESULT)outputs[i].system_value);
                osvgpu_trace_status("ShaderCapture output reg",(HRESULT)outputs[i].reg);
                osvgpu_trace_status("ShaderCapture output mask",(HRESULT)outputs[i].mask);
            }
            osvgpu_trace_status("ShaderCapture end",(HRESULT)GetCurrentProcessId());
        }
    }
    if (error[0]) osvgpu_trace_ddi(error, (DWORD)strlen(error));
#endif
}

static void osvgpu_destroy_shader_compiler(osvgpu_umd_device *device)
{
    while (device->shader_list != NULL) {
        osvgpu_umd_shader *shader = device->shader_list;
        device->shader_list = shader->next;
        osvgpu_release_shader_allocation(shader);
        if (device->free_native && shader->program.code)
            device->free_native(&shader->program);
        shader->magic = 0; shader->device = NULL;
    }
    memset(device->shaders, 0, sizeof(device->shaders));
    if (device->compiler_module) FreeLibrary(device->compiler_module);
    device->compiler_module = NULL; device->compile_native = NULL; device->free_native = NULL;
}

static SIZE_T APIENTRY osvgpu_calc_shader_size(D3D10DDI_HDEVICE handle,
    CONST UINT *code, CONST D3D10DDIARG_STAGE_IO_SIGNATURES *io)
{
    UINT stage, count;
    UINT inputs = io != NULL ? io->NumInputSignatureEntries : 0;
    UINT outputs = io != NULL ? io->NumOutputSignatureEntries : 0;
    if (osvgpu_device_from_handle(handle) == NULL || code == NULL ||
        osvgpu_shader_validate(code, code[1], &stage, &count) != 0 ||
        inputs > OSVGPU_SHADER_MAX_SIGNATURES ||
        outputs > OSVGPU_SHADER_MAX_SIGNATURES ||
        (inputs != 0 && io->pInputSignature == NULL) ||
        (outputs != 0 && io->pOutputSignature == NULL))
        return OSVGPU_REFUSED_SIZE;
    return sizeof(osvgpu_umd_shader) + count * sizeof(UINT) +
        (inputs + outputs) * sizeof(D3D10DDIARG_SIGNATURE_ENTRY);
}

static void osvgpu_shader_error_at(osvgpu_umd_device *device, HRESULT status,
    const char *file, UINT line)
{
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status(file,line);
#else
    (void)file;(void)line;
#endif
    if (device == NULL) return;
    device->last_error = status;
    if (device->core_callbacks != NULL && device->core_callbacks->pfnSetErrorCb != NULL)
        device->core_callbacks->pfnSetErrorCb(device->runtime_core, device->last_error);
}

#define osvgpu_shader_error(device) \
    osvgpu_shader_error_at((device), D3DDDIERR_DEVICEREMOVED, __FILE__, __LINE__)

static void osvgpu_init_shader(osvgpu_umd_device *device, SIZE_T size, CONST UINT *code,
    D3D10DDI_HSHADER shader_handle, D3D10DDI_HRTSHADER runtime_shader,
    CONST D3D10DDIARG_STAGE_IO_SIGNATURES *io, UINT stage)
{
    osvgpu_umd_shader *shader = (osvgpu_umd_shader *)shader_handle.pDrvPrivate;
    D3D10DDIARG_SIGNATURE_ENTRY *entries;
    memset(shader, 0, size);
    shader->magic = OSVGPU_SHADER_HANDLE_MAGIC;
    shader->device = device;
    shader->runtime_shader = runtime_shader;
    shader->stage = stage;
    shader->dwords = code ? code[1] : 0;
    shader->native_status = E_PENDING;
    if (code) memcpy(shader->code, code, shader->dwords * sizeof(UINT));
    entries = (D3D10DDIARG_SIGNATURE_ENTRY *)(shader->code + shader->dwords);
    if (io != NULL) {
        shader->signatures.NumInputSignatureEntries = io->NumInputSignatureEntries;
        shader->signatures.NumOutputSignatureEntries = io->NumOutputSignatureEntries;
        shader->signatures.pInputSignature = entries;
        if (io->NumInputSignatureEntries != 0)
            memcpy(entries, io->pInputSignature,
                io->NumInputSignatureEntries * sizeof(*entries));
        entries += io->NumInputSignatureEntries;
        shader->signatures.pOutputSignature = entries;
        if (io->NumOutputSignatureEntries != 0)
            memcpy(entries, io->pOutputSignature,
                io->NumOutputSignatureEntries * sizeof(*entries));
    }
}

static void osvgpu_create_shader(D3D10DDI_HDEVICE handle, CONST UINT *code,
    D3D10DDI_HSHADER shader_handle, D3D10DDI_HRTSHADER runtime_shader,
    CONST D3D10DDIARG_STAGE_IO_SIGNATURES *io, UINT stage)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    osvgpu_umd_shader *shader = (osvgpu_umd_shader *)shader_handle.pDrvPrivate;
    SIZE_T size = osvgpu_calc_shader_size(handle, code, io);
    if (device == NULL || shader == NULL || size == (SIZE_T)-1 ||
        (code[0] >> 16) != stage) {
        osvgpu_shader_error(device);
        return;
    }
    osvgpu_init_shader(device, size, code, shader_handle, runtime_shader, io, stage);
    if (stage == OSVGPU_SHADER_GEOMETRY &&
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
        !device->qualify_geometry_draw &&
#endif
        io &&
        io->NumOutputSignatureEntries && io->NumInputSignatureEntries == io->NumOutputSignatureEntries) {
        uint8_t masks[32] = {0};
        BOOL matched = TRUE;
        for (UINT i = 0; i < io->NumOutputSignatureEntries; ++i) {
            const D3D10DDIARG_SIGNATURE_ENTRY *in = &io->pInputSignature[i], *out = &io->pOutputSignature[i];
            if (in->Register != out->Register || in->Mask != out->Mask || in->SystemValue != out->SystemValue ||
                out->Register >= 32 || masks[out->Register]) { matched = FALSE; break; }
            masks[out->Register] = out->Mask;
        }
        shader->triangle_passthrough = matched && osvgpu_triangle_passthrough(code, shader->dwords, masks);
    }
    if (shader->triangle_passthrough) shader->native_status = S_OK;
    else osvgpu_compile_owned_shader(shader);

    if (FAILED(shader->native_status)) {
        const HRESULT cause = shader->native_status;
        /* The DDI can only say out of memory or device removed. */
        osvgpu_report_failed_shader(stage, cause);
        /* The runtime can discard its private storage after a failed create
         * without calling DestroyShader. Clean up before reporting the error. */
        const HRESULT cleanup = osvgpu_release_shader_allocation(shader);
        if (device->free_native && shader->program.code)
            device->free_native(&shader->program);
        memset(shader, 0, size);
        /* Shader creation can report OOM or device removal. A compiler or
         * upload failure that leaves the device unable to create this shader
         * must not leak its private HRESULT across the DDI. */
        const HRESULT status = (cause == E_OUTOFMEMORY ||
            cause == D3DDDIERR_OUTOFVIDEOMEMORY) && cleanup != D3DDDIERR_DEVICEREMOVED
            ? E_OUTOFMEMORY : D3DDDIERR_DEVICEREMOVED;
        osvgpu_shader_error_at(device, status, __FILE__, __LINE__);
        return;
    }
    shader->next = device->shader_list;
    device->shader_list = shader;
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("Shader owned stage", (HRESULT)stage);
    osvgpu_trace_status("Shader owned dwords", (HRESULT)shader->dwords);
#endif
}

#define OSVGPU_CREATE_SHADER(name, stage) \
static void APIENTRY name(D3D10DDI_HDEVICE device, CONST UINT *code, \
    D3D10DDI_HSHADER shader, D3D10DDI_HRTSHADER runtime, \
    CONST D3D10DDIARG_STAGE_IO_SIGNATURES *io) \
{ osvgpu_create_shader(device, code, shader, runtime, io, stage); }
OSVGPU_CREATE_SHADER(osvgpu_create_vs, OSVGPU_SHADER_VERTEX)
OSVGPU_CREATE_SHADER(osvgpu_create_ps, OSVGPU_SHADER_PIXEL)
OSVGPU_CREATE_SHADER(osvgpu_create_gs, OSVGPU_SHADER_GEOMETRY)
#undef OSVGPU_CREATE_SHADER

#if OSVGPU_INTERNAL_D3D11_DDI
/* Tokenized SM5 program types, distinct from the native compiler's stages. */
#define OSVGPU_DDI_SHADER_HULL 3u
#define OSVGPU_DDI_SHADER_DOMAIN 4u

static SIZE_T APIENTRY osvgpu_11_calc_tessellation_shader_size(D3D10DDI_HDEVICE handle,
    CONST UINT *code, CONST D3D11DDIARG_TESSELLATION_IO_SIGNATURES *io)
{
    const UINT inputs = io ? io->NumInputSignatureEntries : 0;
    const UINT outputs = io ? io->NumOutputSignatureEntries : 0;
    const UINT patches = io ? io->NumPatchConstantSignatureEntries : 0;
    if (osvgpu_device_from_handle(handle) == NULL || code == NULL ||
        (code[0] != ((OSVGPU_DDI_SHADER_HULL << 16) | 0x50u) &&
         code[0] != ((OSVGPU_DDI_SHADER_DOMAIN << 16) | 0x50u)) ||
        osvgpu_shader_validate_framing(code, code[1]) != 0 ||
        inputs > OSVGPU_SHADER_MAX_SIGNATURES ||
        outputs > OSVGPU_SHADER_MAX_SIGNATURES ||
        patches > OSVGPU_SHADER_MAX_SIGNATURES ||
        (inputs && !io->pInputSignature) ||
        (outputs && !io->pOutputSignature) ||
        (patches && !io->pPatchConstantSignature))
        return OSVGPU_REFUSED_SIZE;

    return sizeof(osvgpu_umd_shader) + code[1] * sizeof(UINT) +
        (inputs + outputs + patches) * sizeof(D3D10DDIARG_SIGNATURE_ENTRY);
}

static D3D10DDIARG_SIGNATURE_ENTRY *osvgpu_copy_tessellation_signature(
    D3D10DDIARG_SIGNATURE_ENTRY **next, const D3D10DDIARG_SIGNATURE_ENTRY *source, UINT count)
{
    if (!count) return NULL;
    D3D10DDIARG_SIGNATURE_ENTRY *entries = *next;
    memcpy(entries, source, count * sizeof(*entries));
    *next += count;
    return entries;
}

static void osvgpu_11_create_tessellation_shader(D3D10DDI_HDEVICE handle, CONST UINT *code,
    D3D10DDI_HSHADER shader_handle, D3D10DDI_HRTSHADER runtime_shader,
    CONST D3D11DDIARG_TESSELLATION_IO_SIGNATURES *io, UINT token_type, UINT stage)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    osvgpu_umd_shader *shader = shader_handle.pDrvPrivate;
    if (!shader || !code || (code[0] >> 16) != token_type) {
        osvgpu_shader_error(device);
        return;
    }
    const SIZE_T size = osvgpu_11_calc_tessellation_shader_size(handle, code, io);
    if (size == (SIZE_T)-1) {
        osvgpu_shader_error(device);
        return;
    }

    memset(shader, 0, size);
    shader->magic = OSVGPU_SHADER_HANDLE_MAGIC;
    shader->device = device;
    shader->runtime_shader = runtime_shader;
    shader->stage = stage;
    shader->dwords = code ? code[1] : 0;
    /* The eventual draw path compiles the two stages together. */
    shader->native_status = E_PENDING;
    if (code) memcpy(shader->code, code, shader->dwords * sizeof(*code));
    if (io) {
        D3D10DDIARG_SIGNATURE_ENTRY *next =
            (D3D10DDIARG_SIGNATURE_ENTRY *)(shader->code + shader->dwords);
        D3D11DDIARG_TESSELLATION_IO_SIGNATURES *owned = &shader->tessellation_signatures;
        owned->NumInputSignatureEntries = io->NumInputSignatureEntries;
        owned->NumOutputSignatureEntries = io->NumOutputSignatureEntries;
        owned->NumPatchConstantSignatureEntries = io->NumPatchConstantSignatureEntries;
        owned->pInputSignature = osvgpu_copy_tessellation_signature(
            &next, io->pInputSignature, owned->NumInputSignatureEntries);
        owned->pOutputSignature = osvgpu_copy_tessellation_signature(
            &next, io->pOutputSignature, owned->NumOutputSignatureEntries);
        owned->pPatchConstantSignature = osvgpu_copy_tessellation_signature(
            &next, io->pPatchConstantSignature, owned->NumPatchConstantSignatureEntries);
    }
    shader->next = device->shader_list;
    device->shader_list = shader;
}

static void APIENTRY osvgpu_11_create_hull_shader(D3D10DDI_HDEVICE handle, CONST UINT *code,
    D3D10DDI_HSHADER shader, D3D10DDI_HRTSHADER runtime,
    CONST D3D11DDIARG_TESSELLATION_IO_SIGNATURES *io)
{
    osvgpu_11_create_tessellation_shader(handle, code, shader, runtime, io,
        OSVGPU_DDI_SHADER_HULL, OSVGPU_UMD_STAGE_HULL);
}

static void APIENTRY osvgpu_11_create_domain_shader(D3D10DDI_HDEVICE handle, CONST UINT *code,
    D3D10DDI_HSHADER shader, D3D10DDI_HRTSHADER runtime,
    CONST D3D11DDIARG_TESSELLATION_IO_SIGNATURES *io)
{
    osvgpu_11_create_tessellation_shader(handle, code, shader, runtime, io,
        OSVGPU_DDI_SHADER_DOMAIN, OSVGPU_UMD_STAGE_DOMAIN);
}
#endif

#if !OSVGPU_INTERNAL_STREAM_OUTPUT
/* Validate and retain stream-output declarations during shader creation.
 * Draw admission checks the shader pair and bound stream targets. */
static BOOL osvgpu_validate_so_decl_10(
    const D3D10DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *args,
    const D3D10DDIARG_STAGE_IO_SIGNATURES *io)
{
    if (!args || !args->pShaderCode || !io || !io->pOutputSignature ||
        !args->pOutputStreamDecl || !args->NumEntries ||
        args->NumEntries > OSVGPU_SO_MAX_DECLARATIONS ||
        !args->StreamOutputStrideInBytes || args->StreamOutputStrideInBytes > 2048 ||
        (args->StreamOutputStrideInBytes & 3))
        return FALSE;
    /* The implemented stream-capture path writes one float4 POSITION.
     * Reject other declarations before any shader allocation or compilation. */
    if (args->NumEntries != 1 || args->StreamOutputStrideInBytes != 16 ||
        args->pOutputStreamDecl[0].OutputSlot || args->pOutputStreamDecl[0].RegisterIndex ||
        args->pOutputStreamDecl[0].RegisterMask != 15 ||
        io->NumOutputSignatureEntries > OSVGPU_SHADER_MAX_SIGNATURES)
        return FALSE;
    UINT masks[4][32] = {{0}}, bytes[4] = {0};
    for (UINT i = 0; i < args->NumEntries; ++i) {
        const D3D10DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *entry =
            &args->pOutputStreamDecl[i];
        if (entry->OutputSlot >= 4 || entry->RegisterIndex >= 32 ||
            !entry->RegisterMask || (entry->RegisterMask & ~15u) ||
            (masks[entry->OutputSlot][entry->RegisterIndex] & entry->RegisterMask))
            return FALSE;
        BYTE signature_mask = 0;
        for (UINT j = 0; j < io->NumOutputSignatureEntries; ++j)
            if (io->pOutputSignature[j].Register == entry->RegisterIndex)
                signature_mask |= io->pOutputSignature[j].Mask;
        if ((entry->RegisterMask & signature_mask) != entry->RegisterMask)
            return FALSE;
        masks[entry->OutputSlot][entry->RegisterIndex] |= entry->RegisterMask;
        for (UINT component = 0; component < 4; ++component)
            if (entry->RegisterMask & (1u << component))
                bytes[entry->OutputSlot] += 4;
        if (bytes[entry->OutputSlot] > args->StreamOutputStrideInBytes)
            return FALSE;
    }
    return TRUE;
}

static SIZE_T APIENTRY osvgpu_calc_gs_so_10(D3D10DDI_HDEVICE handle,
    const D3D10DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *args,
    const D3D10DDIARG_STAGE_IO_SIGNATURES *io)
{
    if (!osvgpu_validate_so_decl_10(args, io) ||
        (args->pShaderCode[0] >> 16) != OSVGPU_SHADER_GEOMETRY)
        return OSVGPU_REFUSED_SIZE;
    return osvgpu_calc_shader_size(handle, args->pShaderCode, io);
}

static void APIENTRY osvgpu_create_gs_so_10(D3D10DDI_HDEVICE handle,
    const D3D10DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *args,
    D3D10DDI_HSHADER shader_handle, D3D10DDI_HRTSHADER runtime,
    const D3D10DDIARG_STAGE_IO_SIGNATURES *io)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (osvgpu_calc_gs_so_10(handle, args, io) == (SIZE_T)-1) {
        osvgpu_shader_error(device);
        return;
    }
    osvgpu_create_shader(handle, args->pShaderCode, shader_handle, runtime, io,
        OSVGPU_SHADER_GEOMETRY);
    osvgpu_umd_shader *shader = shader_handle.pDrvPrivate;
    if (shader && shader->magic == OSVGPU_SHADER_HANDLE_MAGIC && shader->device == device) {
        shader->so_stride[0] = args->StreamOutputStrideInBytes;
        shader->so_count = args->NumEntries;
        memcpy(shader->so_entries, args->pOutputStreamDecl,
            args->NumEntries * sizeof(shader->so_entries[0]));
    }
}

/* D3D11 declarations add streams and per-buffer strides. The internal
 * prerequisite handles only stream zero in one buffer. */
static BOOL osvgpu_translate_so_decl_11(
    const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *args,
    D3D10DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *legacy,
    D3D10DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *entries)
{
    if (!args || !args->pOutputStreamDecl || !args->BufferStridesInBytes ||
        !args->NumEntries || args->NumEntries > OSVGPU_SO_MAX_DECLARATIONS ||
        args->NumStrides != 1 ||
        args->RasterizedStream != 0)
        return FALSE;
    for (UINT i = 0; i < args->NumEntries; ++i) {
        const D3D11DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *entry =
            &args->pOutputStreamDecl[i];
        if (entry->Stream || entry->OutputSlot)
            return FALSE;
        entries[i] = (D3D10DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY){
            entry->OutputSlot, entry->RegisterIndex, entry->RegisterMask};
    }
    *legacy = (D3D10DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT){
        args->pShaderCode, entries, args->NumEntries, args->BufferStridesInBytes[0]};
    return TRUE;
}

static __attribute__((unused)) SIZE_T APIENTRY osvgpu_calc_gs_so_11(D3D10DDI_HDEVICE handle,
    const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *args,
    const D3D10DDIARG_STAGE_IO_SIGNATURES *io)
{
    D3D10DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY entries[OSVGPU_SO_MAX_DECLARATIONS];
    D3D10DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT legacy;
    return osvgpu_translate_so_decl_11(args, &legacy, entries) ?
        osvgpu_calc_gs_so_10(handle, &legacy, io) : OSVGPU_REFUSED_SIZE;
}

static __attribute__((unused)) void APIENTRY osvgpu_create_gs_so_11(D3D10DDI_HDEVICE handle,
    const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *args,
    D3D10DDI_HSHADER shader, D3D10DDI_HRTSHADER runtime,
    const D3D10DDIARG_STAGE_IO_SIGNATURES *io)
{
    D3D10DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY entries[OSVGPU_SO_MAX_DECLARATIONS];
    D3D10DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT legacy;
    if (!osvgpu_translate_so_decl_11(args, &legacy, entries)) {
        osvgpu_shader_error(osvgpu_device_from_handle(handle));
        return;
    }
    osvgpu_create_gs_so_10(handle, &legacy, shader, runtime, io);
}

#else
#if OSVGPU_INTERNAL_STREAM_OUTPUT
#include "osvgpu_umd_so_shader.inc"
#endif

typedef struct {
    const UINT *code;
    UINT count, stride[4];
    BOOL no_raster;
    D3D10DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY entries[OSVGPU_SO_MAX_DECLARATIONS];
} osvgpu_so_decl;

static BOOL osvgpu_so_layout(osvgpu_so_decl *decl,
    const D3D10DDIARG_STAGE_IO_SIGNATURES *io, BOOL legacy)
{
    UINT bytes[4] = {0}, seen[32] = {0};
    UINT total_bytes = 0;
    if (!io || !io->pOutputSignature || io->NumOutputSignatureEntries > OSVGPU_SHADER_MAX_SIGNATURES)
        return FALSE;
    for (UINT i = 0; i < decl->count; ++i) {
        const D3D10DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *entry = &decl->entries[i];
        if (entry->OutputSlot >= 4 || !entry->RegisterMask || (entry->RegisterMask & ~15u))
            return FALSE;
        if (entry->RegisterIndex != UINT_MAX) {
            UINT mask = 0;
            if (entry->RegisterIndex >= 32) return FALSE;
            for (UINT j = 0; j < io->NumOutputSignatureEntries; ++j)
                if (io->pOutputSignature[j].Register == entry->RegisterIndex)
                    mask |= io->pOutputSignature[j].Mask;
            if (entry->RegisterMask & (~mask | seen[entry->RegisterIndex])) return FALSE;
            seen[entry->RegisterIndex] |= entry->RegisterMask;
        }
        for (UINT c = 0; c < 4; ++c)
            if (entry->RegisterMask & (1u << c)) bytes[entry->OutputSlot] += 4;
    }
    for (UINT i = 0; i < 4; ++i) {
        if (legacy && (!decl->stride[i] || i != 0)) decl->stride[i] = bytes[i];
        if (!bytes[i]) decl->stride[i] = 0;
        total_bytes += bytes[i];
        if (decl->stride[i] > 2048 || (decl->stride[i] & 3) || bytes[i] > decl->stride[i])
            return FALSE;
    }
    return total_bytes <= 128 * sizeof(UINT);
}

static BOOL osvgpu_so_decl_10(osvgpu_so_decl *decl,
    const D3D10DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *args,
    const D3D10DDIARG_STAGE_IO_SIGNATURES *io)
{
    if (!args || !args->pOutputStreamDecl || !args->NumEntries ||
        args->NumEntries > OSVGPU_SO_MAX_DECLARATIONS) return FALSE;
    decl->code = args->pShaderCode;
    decl->count = args->NumEntries;
    decl->stride[0] = args->StreamOutputStrideInBytes;
    memcpy(decl->entries, args->pOutputStreamDecl, decl->count * sizeof(decl->entries[0]));
    return osvgpu_so_layout(decl, io, TRUE);
}

static BOOL osvgpu_so_decl_11(osvgpu_so_decl *decl,
    const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *args,
    const D3D10DDIARG_STAGE_IO_SIGNATURES *io)
{
    if (!args || !args->pOutputStreamDecl || !args->BufferStridesInBytes ||
        !args->NumEntries || args->NumEntries > OSVGPU_SO_MAX_DECLARATIONS ||
        !args->NumStrides || args->NumStrides > 4 ||
        (args->RasterizedStream != 0 && args->RasterizedStream != UINT_MAX))
        return FALSE;
    decl->code = args->pShaderCode;
    decl->count = args->NumEntries;
    decl->no_raster = args->RasterizedStream == UINT_MAX;
    memcpy(decl->stride, args->BufferStridesInBytes, args->NumStrides * sizeof(UINT));
    for (UINT i = 0; i < decl->count; ++i) {
        const D3D11DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *entry = &args->pOutputStreamDecl[i];
        if (entry->Stream || entry->OutputSlot >= args->NumStrides) return FALSE;
        decl->entries[i] = (D3D10DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY){
            entry->OutputSlot, entry->RegisterIndex, entry->RegisterMask};
    }
    return osvgpu_so_layout(decl, io, FALSE);
}

static SIZE_T osvgpu_so_size(D3D10DDI_HDEVICE handle, const osvgpu_so_decl *decl,
    const D3D10DDIARG_STAGE_IO_SIGNATURES *io)
{
    if (!decl->code) {
        if (!osvgpu_device_from_handle(handle) || io->NumInputSignatureEntries ||
            !OSVGPU_INTERNAL_STREAM_OUTPUT) return OSVGPU_REFUSED_SIZE;
        return sizeof(osvgpu_umd_shader) +
            io->NumOutputSignatureEntries * sizeof(D3D10DDIARG_SIGNATURE_ENTRY);
    }
    if ((decl->code[0] >> 16) != OSVGPU_SHADER_GEOMETRY) return OSVGPU_REFUSED_SIZE;
    const SIZE_T size = osvgpu_calc_shader_size(handle, decl->code, io);
#if OSVGPU_INTERNAL_STREAM_OUTPUT
    if (size != (SIZE_T)-1) {
        const osvgpu_so_registers input[3] = {0};
        osvgpu_so_machine machine = {.input = input, .input_vertices = 3};
        if (!osvgpu_so_execute(decl->code, &machine) ||
            machine.input_primitive < 1 || machine.input_primitive > 3 ||
            (machine.output_topology != 1 && machine.output_topology != 3 &&
             machine.output_topology != 5))
            return OSVGPU_REFUSED_SIZE;
    }
#endif
    return size;
}

static void osvgpu_so_create(D3D10DDI_HDEVICE handle, const osvgpu_so_decl *decl,
    D3D10DDI_HSHADER out, D3D10DDI_HRTSHADER runtime,
    const D3D10DDIARG_STAGE_IO_SIGNATURES *io)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    const SIZE_T size = osvgpu_so_size(handle, decl, io);
    if (!out.pDrvPrivate || size == (SIZE_T)-1) {
        osvgpu_shader_error(device);
        return;
    }
    if (OSVGPU_INTERNAL_STREAM_OUTPUT) {
        osvgpu_init_shader(device, size, decl->code, out, runtime, io, OSVGPU_SHADER_GEOMETRY);
        osvgpu_umd_shader *shader = out.pDrvPrivate;
        shader->next = device->shader_list;
        device->shader_list = shader;
    } else {
        osvgpu_create_shader(handle, decl->code, out, runtime, io, OSVGPU_SHADER_GEOMETRY);
    }
    osvgpu_umd_shader *shader = out.pDrvPrivate;
    if (shader->magic != OSVGPU_SHADER_HANDLE_MAGIC) return;
    memcpy(shader->so_stride, decl->stride, sizeof(shader->so_stride));
    memcpy(shader->so_entries, decl->entries, decl->count * sizeof(decl->entries[0]));
    shader->so_no_raster = decl->no_raster;
    shader->so_count = decl->count;
}

#define OSVGPU_SO_CALLBACKS(version, arg_type) \
static __attribute__((unused)) SIZE_T APIENTRY osvgpu_calc_gs_so_##version( \
    D3D10DDI_HDEVICE handle, const arg_type *args, const D3D10DDIARG_STAGE_IO_SIGNATURES *io) \
{ \
    osvgpu_so_decl decl = {0}; \
    return osvgpu_so_decl_##version(&decl, args, io) ? \
        osvgpu_so_size(handle, &decl, io) : OSVGPU_REFUSED_SIZE; \
} \
static __attribute__((unused)) void APIENTRY osvgpu_create_gs_so_##version( \
    D3D10DDI_HDEVICE handle, const arg_type *args, D3D10DDI_HSHADER out, \
    D3D10DDI_HRTSHADER runtime, const D3D10DDIARG_STAGE_IO_SIGNATURES *io) \
{ \
    osvgpu_so_decl decl = {0}; \
    if (osvgpu_so_decl_##version(&decl, args, io)) \
        osvgpu_so_create(handle, &decl, out, runtime, io); \
    else \
        osvgpu_shader_error(osvgpu_device_from_handle(handle)); \
}
OSVGPU_SO_CALLBACKS(10, D3D10DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT)
OSVGPU_SO_CALLBACKS(11, D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT)
#undef OSVGPU_SO_CALLBACKS

#endif

static void osvgpu_bind_shader(D3D10DDI_HDEVICE handle,
    D3D10DDI_HSHADER shader_handle, UINT stage)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    osvgpu_umd_shader *shader = (osvgpu_umd_shader *)shader_handle.pDrvPrivate;
    if (device == NULL) return;
    if (shader != NULL && (shader->magic != OSVGPU_SHADER_HANDLE_MAGIC ||
        shader->device != device || shader->stage != stage)) {
        osvgpu_shader_error(device);
        return;
    }
    device->shaders[stage] = shader;
}
#define OSVGPU_BIND_SHADER(name, stage) \
static void APIENTRY name(D3D10DDI_HDEVICE device, D3D10DDI_HSHADER shader) \
{ osvgpu_bind_shader(device, shader, stage); }
OSVGPU_BIND_SHADER(osvgpu_bind_vs, OSVGPU_SHADER_VERTEX)
OSVGPU_BIND_SHADER(osvgpu_bind_ps, OSVGPU_SHADER_PIXEL)
OSVGPU_BIND_SHADER(osvgpu_bind_gs, OSVGPU_SHADER_GEOMETRY)
#if OSVGPU_INTERNAL_D3D11_DDI
/* A runtime can use the interface-aware setter for an ordinary shader. */
#define OSVGPU_BIND_WITH_IFACES(name, stage) \
static void APIENTRY name(D3D10DDI_HDEVICE device, D3D10DDI_HSHADER shader, UINT count, \
    CONST UINT *instances, CONST D3D11DDIARG_POINTERDATA *data) \
{ \
    (void)instances; (void)data; \
    if (count) osvgpu_shader_error(osvgpu_device_from_handle(device)); \
    else osvgpu_bind_shader(device, shader, stage); \
}
OSVGPU_BIND_WITH_IFACES(osvgpu_bind_vs_with_ifaces, OSVGPU_SHADER_VERTEX)
OSVGPU_BIND_WITH_IFACES(osvgpu_bind_ps_with_ifaces, OSVGPU_SHADER_PIXEL)
#undef OSVGPU_BIND_WITH_IFACES
OSVGPU_BIND_SHADER(osvgpu_bind_hs, OSVGPU_UMD_STAGE_HULL)
OSVGPU_BIND_SHADER(osvgpu_bind_ds, OSVGPU_UMD_STAGE_DOMAIN)
#endif
#undef OSVGPU_BIND_SHADER

static void APIENTRY osvgpu_destroy_shader(D3D10DDI_HDEVICE handle,
    D3D10DDI_HSHADER shader_handle)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    osvgpu_umd_shader *shader = (osvgpu_umd_shader *)shader_handle.pDrvPrivate;
    if (device == NULL || shader == NULL ||
        shader->magic != OSVGPU_SHADER_HANDLE_MAGIC || shader->device != device)
        return;
    if (shader->stage < ARRAYSIZE(device->shaders) && device->shaders[shader->stage] == shader)
        device->shaders[shader->stage] = NULL;
    osvgpu_umd_shader **link = &device->shader_list;
    while (*link && *link != shader) link = &(*link)->next;
    if (*link == shader) *link = shader->next;
    osvgpu_release_shader_allocation(shader);
    if (device->free_native && shader->program.code)
        device->free_native(&shader->program);
    UINT signatures = shader->signatures.NumInputSignatureEntries +
        shader->signatures.NumOutputSignatureEntries;
#if OSVGPU_INTERNAL_D3D11_DDI
    signatures += shader->tessellation_signatures.NumInputSignatureEntries +
        shader->tessellation_signatures.NumOutputSignatureEntries +
        shader->tessellation_signatures.NumPatchConstantSignatureEntries;
#endif
    memset(shader, 0, sizeof(*shader) + shader->dwords * sizeof(UINT) +
        signatures * sizeof(D3D10DDIARG_SIGNATURE_ENTRY));
}
