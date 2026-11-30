/* Draws of pre-transformed, coloured vertices, included by
 * osvgpu_umd_d3d9_context.c when the HAL switch is on.
 *
 * These caps claim no hardware vertex processing, so d3d9.dll transforms
 * vertices itself (running a vertex shader on the CPU if there is one) and
 * hands the driver screen-space vertices in a buffer of its own, with
 * SetStreamSource and DrawPrimitive2. It may draw while it holds that buffer
 * locked (D3DDDI_LOCKFLAGS.MightDrawFromLocked). The driver converts them to clip space
 * into a vertex buffer it owns and draws with two pass-through shaders through
 * the miniport's ordinary draw packet.
 *
 * Indexed draws arrive as DrawIndexedPrimitive2, with the indices behind a CPU
 * pointer. The driver reads them while it converts, so the packet it submits is
 * not indexed.
 *
 * Covered: triangle lists and strips of POSITIONT and COLOR0, one render
 * target, culling, the viewport, the scissor test, the colour write mask,
 * alpha blending and the depth test on a D24S8 surface.
 *
 * The hardware takes no linear colour target beside its block-linear depth
 * buffer. Such a draw goes to a block-linear copy of the render target: the
 * driver copies the target into it first, and the miniport's batched packet
 * copies the drawn rectangle back.
 * Everything else the packet could not express is refused. */

#define OSVGPU_D3D9_VERTEX_BYTES 65536u
#define OSVGPU_D3D9_MAX_VERTICES (OSVGPU_D3D9_VERTEX_BYTES / sizeof(osvgpu_d3d9_clip_vertex))

typedef struct osvgpu_d3d9_clip_vertex {
    float position[4], color[4];
} osvgpu_d3d9_clip_vertex;

/* vs_4_0: mov o0 (SV_Position), v0; mov o1, v1. */
static const uint32_t osvgpu_d3d9_vs[] = {
    0x00010040u, 26u,
    0x0300005fu, 0x001010f2u, 0u,                 /* dcl_input v0.xyzw */
    0x0300005fu, 0x001010f2u, 1u,                 /* dcl_input v1.xyzw */
    0x04000067u, 0x001020f2u, 0u, 1u,             /* dcl_output_siv o0, position */
    0x03000065u, 0x001020f2u, 1u,                 /* dcl_output o1.xyzw */
    0x05000036u, 0x001020f2u, 0u, 0x00101e46u, 0u,
    0x05000036u, 0x001020f2u, 1u, 0x00101e46u, 1u,
    0x0100003eu,
};
/* ps_4_0: mov o0 (SV_Target), v1. */
static const uint32_t osvgpu_d3d9_ps[] = {
    0x00000040u, 14u,
    0x03001062u, 0x001010f2u, 1u,                 /* dcl_input_ps linear v1.xyzw */
    0x03000065u, 0x001020f2u, 0u,                 /* dcl_output o0.xyzw */
    0x05000036u, 0x001020f2u, 0u, 0x00101e46u, 1u,
    0x0100003eu,
};

/* A device-private allocation (no runtime resource), resident for its life. */
static void release_internal(osvgpu_d3d9_device *device, osvgpu_d3d9_internal *buffer)
{
    HRESULT status = S_OK;
    BOOL finished = !buffer->submitted;
    if (buffer->allocation) {
        if (buffer->submitted && device->deallocate2) {
            D3DDDICB_DEALLOCATE2 synchronous = {
                .NumAllocations = 1, .HandleList = &buffer->allocation,
            };
            synchronous.Flags.SynchronousDestroy = 1;
            status = device->deallocate2(device->runtime_device, &synchronous);
            finished = TRUE;
        } else {
            const D3DDDICB_DEALLOCATE deallocate = {
                .NumAllocations = 1, .HandleList = &buffer->allocation,
            };
            status = device->deallocate(device->runtime_device, &deallocate);
        }
    }
    /* As for render targets: pages the GPU may still read are never freed. */
    if (buffer->pages && SUCCEEDED(status) && finished)
        VirtualFree(buffer->pages, 0, MEM_RELEASE);
    *buffer = (osvgpu_d3d9_internal){0};
}

/* The caller has allocated and filled buffer->pages, which desc names. */
static HRESULT publish_allocation(osvgpu_d3d9_device *device, osvgpu_d3d9_internal *buffer,
                                  osvgpu_umd_resource_desc desc)
{
    D3DDDI_ALLOCATIONINFO2 info = {
        .pSystemMem = buffer->pages, .pPrivateDriverData = &desc,
        .PrivateDriverDataSize = sizeof(desc),
    };
    D3DDDICB_ALLOCATE allocate = {.NumAllocations = 1, .pAllocationInfo2 = &info};
    HRESULT status = device->allocate(device->runtime_device, &allocate);
    if (FAILED(status) || !info.hAllocation) {
        /* The kernel may still hold the pages; without a handle they stay. */
        buffer->pages = NULL;
        return FAILED(status) ? status : E_FAIL;
    }
    buffer->allocation = info.hAllocation;
    status = make_allocation_resident(device, info.hAllocation);
    if (FAILED(status))
        release_internal(device, buffer);
    return status;
}

static HRESULT publish_internal(osvgpu_d3d9_device *device, osvgpu_d3d9_internal *buffer,
                                UINT used, UINT bytes)
{
    const osvgpu_umd_resource_desc desc = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(desc), .width = used, .height = 1, .pitch = used,
        .flags = OSVGPU_UMD_RESOURCE_BUFFER, .allocation_bytes = bytes,
        .user_address = (UINT64)(ULONG_PTR)buffer->pages,
    };
    return publish_allocation(device, buffer, desc);
}

/* Submits one packet with its allocation list. The caller marks the
 * allocations as submitted first. */
static HRESULT submit_packet(osvgpu_d3d9_device *device, const void *packet, UINT bytes,
                             const D3DKMT_HANDLE *allocations, UINT writes, UINT count)
{
    if (!device->render || !device->command_buffer || device->command_buffer_size < bytes ||
        !device->allocation_list || device->allocation_list_size < count)
        return D3DERR_NOTAVAILABLE;
    for (UINT i = 0; i < count; ++i)
        device->allocation_list[i] = (D3DDDI_ALLOCATIONLIST){
            .hAllocation = allocations[i], .WriteOperation = (writes >> i) & 1u,
        };
    memcpy(device->command_buffer, packet, bytes);
    D3DDDICB_RENDER render = {
        .CommandLength = bytes, .NumAllocations = count, .hContext = device->context,
    };
    HRESULT status = device->render(device->runtime_device, &render);
    if (FAILED(status)) return status;
    device->command_buffer = render.pNewCommandBuffer;
    device->command_buffer_size = render.NewCommandBufferSize;
    device->allocation_list = render.pNewAllocationList;
    device->allocation_list_size = render.NewAllocationListSize;
    return status;
}

static HRESULT prepare_tiled_target(osvgpu_d3d9_device *device,
                                    osvgpu_d3d9_resource *target)
{
    if (target->tiled.allocation) return S_OK;
    struct osvgpu_mip_layout layout;
    if (osvgpu_color_mip_layout_make(target->wddm_format, target->width, target->height,
                                     1, &layout))
        return D3DERR_NOTAVAILABLE;
    const UINT bytes = (layout.bytes + OSVGPU_PAGE_BYTES - 1u) & ~(OSVGPU_PAGE_BYTES - 1u);
    target->tiled.pages = VirtualAlloc(NULL, bytes, MEM_RESERVE | MEM_COMMIT,
                                       PAGE_READWRITE);
    if (!target->tiled.pages) return E_OUTOFMEMORY;
    const osvgpu_umd_resource_desc desc = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(desc), .width = layout.levels[0].width,
        .height = layout.levels[0].height, .pitch = layout.levels[0].row_bytes,
        .format = target->wddm_format,
        .flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
        .allocation_bytes = bytes,
        .user_address = (UINT64)(ULONG_PTR)target->tiled.pages,
    };
    target->tiled_pitch = desc.pitch;
    return publish_allocation(device, &target->tiled, desc);
}

/* The same packaged compiler the Direct3D 10/11 paths load, from the
 * directory of this module. It stays loaded (card #67). */
static HRESULT load_compiler(osvgpu_d3d9_device *device)
{
    static const WCHAR name[] = L"osvgpu-shader-compiler.dll";
    HMODULE self, module;
    WCHAR path[MAX_PATH];
    if (device->compile) return S_OK;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            (LPCWSTR)osvgpu_d3d9_vs, &self))
        return HRESULT_FROM_WIN32(GetLastError());
    DWORD length = GetModuleFileNameW(self, path, MAX_PATH);
    if (!length || length >= MAX_PATH) return E_FAIL;
    while (length && path[length - 1] != L'\\' && path[length - 1] != L'/')
        --length;
    if (length + ARRAYSIZE(name) > MAX_PATH) return E_FAIL;
    memcpy(path + length, name, sizeof(name));
    module = LoadLibraryExW(path, NULL,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) return HRESULT_FROM_WIN32(GetLastError());
    FARPROC compile = GetProcAddress(module, "osvgpu_compiler_compile");
    FARPROC free_program = GetProcAddress(module, "osvgpu_compiler_free");
    if (!compile || !free_program) {
        FreeLibrary(module);
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    }
    HMODULE pinned;
    (void)GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
        GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCWSTR)(ULONG_PTR)compile, &pinned);
    memcpy(&device->compile, &compile, sizeof(device->compile));
    memcpy(&device->free_program, &free_program, sizeof(device->free_program));
    return S_OK;
}

static HRESULT build_program(osvgpu_d3d9_device *device, UINT stage,
                             const uint32_t *code, UINT dwords,
                             const struct osvgpu_compiler_signature *inputs, UINT input_count,
                             const struct osvgpu_compiler_signature *outputs, UINT output_count,
                             osvgpu_d3d9_program *program)
{
    const struct osvgpu_compile_request request = {
        .size = sizeof(request), .abi = OSVGPU_COMPILER_ABI, .stage = stage, .sm = 89,
        .dwords = dwords, .code = code, .inputs = inputs, .input_count = input_count,
        .outputs = outputs, .output_count = output_count,
        .flags = OSVGPU_COMPILE_BOUND_CBUFS | OSVGPU_COMPILE_BOUND_TEXTURES |
            OSVGPU_COMPILE_ZERO_BASED_VERTEX_ID | OSVGPU_COMPILE_BUFFER_LOADS,
    };
    struct osvgpu_compiled_program compiled = {
        .size = sizeof(compiled), .abi = OSVGPU_COMPILER_ABI,
    };
    char error[256] = {0};
    const int result = device->compile(&request, &compiled, error, sizeof(error));
    if (result)
        return result == OSVGPU_COMPILE_NOMEM ? E_OUTOFMEMORY : E_FAIL;
    HRESULT status = E_FAIL;
    size_t bytes = 0, used = 0;
    if (compiled.code && compiled.gprs && compiled.gprs <= 255 && !compiled.local_bytes &&
        !compiled.cb_mask && !compiled.sampler_mask &&
        !osvgpu_shader_image_size(compiled.code_bytes, OSVGPU_D3D9_VERTEX_BYTES, &bytes)) {
        program->buffer.pages = VirtualAlloc(NULL, bytes, MEM_RESERVE | MEM_COMMIT,
                                             PAGE_READWRITE);
        if (!program->buffer.pages) {
            status = E_OUTOFMEMORY;
        } else if (!osvgpu_shader_image_pack(compiled.sph, compiled.code, compiled.code_bytes,
                       program->buffer.pages, bytes, &used)) {
            program->code_bytes = compiled.code_bytes;
            program->gprs = compiled.gprs;
            status = publish_internal(device, &program->buffer, (UINT)used, (UINT)bytes);
        }
        if (FAILED(status) && program->buffer.pages && !program->buffer.allocation) {
            VirtualFree(program->buffer.pages, 0, MEM_RELEASE);
            program->buffer.pages = NULL;
        }
    }
    device->free_program(&compiled);
    return status;
}

static void release_pipeline(osvgpu_d3d9_device *device)
{
    release_internal(device, &device->vs.buffer);
    release_internal(device, &device->ps.buffer);
    release_internal(device, &device->vertices);
}

static HRESULT prepare_pipeline(osvgpu_d3d9_device *device)
{
    static const struct osvgpu_compiler_signature
        vs_in[] = {{0, 0, 0xf}, {0, 1, 0xf}},
        vs_out[] = {{1, 0, 0xf}, {0, 1, 0xf}},
        ps_in[] = {{0, 1, 0xf}},
        ps_out[] = {{0, 0, 0xf}};
    if (device->vertices.allocation) return S_OK;
    if (!device->allocate || !device->deallocate) return D3DERR_NOTAVAILABLE;
    HRESULT status = load_compiler(device);
    if (SUCCEEDED(status))
        status = build_program(device, OSVGPU_SHADER_VERTEX, osvgpu_d3d9_vs,
            ARRAYSIZE(osvgpu_d3d9_vs), vs_in, 2, vs_out, 2, &device->vs);
    if (SUCCEEDED(status))
        status = build_program(device, OSVGPU_SHADER_PIXEL, osvgpu_d3d9_ps,
            ARRAYSIZE(osvgpu_d3d9_ps), ps_in, 1, ps_out, 1, &device->ps);
    if (SUCCEEDED(status)) {
        device->vertices.pages = VirtualAlloc(NULL, OSVGPU_D3D9_VERTEX_BYTES,
            MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        status = device->vertices.pages ?
            publish_internal(device, &device->vertices, OSVGPU_D3D9_VERTEX_BYTES,
                             OSVGPU_D3D9_VERTEX_BYTES) : E_OUTOFMEMORY;
    }
    if (FAILED(status))
        release_pipeline(device);
    return status;
}

/* The packet takes the Direct3D 10 values, which Direct3D 9's factors 1..11,
 * BLENDFACTOR and INVBLENDFACTOR share. The two legacy BOTH factors and the
 * second-source ones are not covered. */
static BOOL blend_factor(DWORD factor, BOOL alpha_channel, BOOL destination_alpha,
                         uint32_t *out)
{
    if ((factor < D3DBLEND_ZERO || factor > D3DBLEND_SRCALPHASAT) &&
        factor != D3DBLEND_BLENDFACTOR && factor != D3DBLEND_INVBLENDFACTOR)
        return FALSE;
    if (alpha_channel) {
        /* In the alpha channel a colour factor means its alpha. */
        if (factor == D3DBLEND_SRCCOLOR) factor = D3DBLEND_SRCALPHA;
        else if (factor == D3DBLEND_INVSRCCOLOR) factor = D3DBLEND_INVSRCALPHA;
        else if (factor == D3DBLEND_DESTCOLOR) factor = D3DBLEND_DESTALPHA;
        else if (factor == D3DBLEND_INVDESTCOLOR) factor = D3DBLEND_INVDESTALPHA;
        else if (factor == D3DBLEND_SRCALPHASAT) factor = D3DBLEND_ONE;
    }
    if (!destination_alpha) {
        /* An X8R8G8B8 target reads as alpha one, but is stored with alpha. */
        if (factor == D3DBLEND_DESTALPHA) factor = D3DBLEND_ONE;
        else if (factor == D3DBLEND_INVDESTALPHA ||
                 factor == D3DBLEND_SRCALPHASAT) factor = D3DBLEND_ZERO;
    }
    *out = factor;
    return TRUE;
}

static BOOL blend_state(const DWORD *state, D3DDDIFORMAT target,
                        struct osvgpu_draw_blend *blend)
{
    *blend = (struct osvgpu_draw_blend){
        .write_mask = state[D3DDDIRS_COLORWRITEENABLE] & 0xfu,
    };
    if (!state[D3DDDIRS_ALPHABLENDENABLE]) return TRUE;
    const BOOL separate = state[D3DDDIRS_SEPARATEALPHABLENDENABLE] != 0;
    const BOOL destination_alpha = target == D3DDDIFMT_A8R8G8B8;
    blend->enable = 1;
    /* D3DBLENDOP has the Direct3D 10 values too. */
    blend->color_op = state[D3DDDIRS_BLENDOP];
    blend->alpha_op = state[separate ? D3DDDIRS_BLENDOPALPHA : D3DDDIRS_BLENDOP];
    if (!blend_factor(state[D3DDDIRS_SRCBLEND], FALSE, destination_alpha,
                      &blend->color_src) ||
        !blend_factor(state[D3DDDIRS_DESTBLEND], FALSE, destination_alpha,
                      &blend->color_dst) ||
        !blend_factor(state[separate ? D3DDDIRS_SRCBLENDALPHA : D3DDDIRS_SRCBLEND],
                      TRUE, destination_alpha, &blend->alpha_src) ||
        !blend_factor(state[separate ? D3DDDIRS_DESTBLENDALPHA : D3DDDIRS_DESTBLEND],
                      TRUE, destination_alpha, &blend->alpha_dst))
        return FALSE;
    const D3DCOLOR constant = state[D3DDDIRS_BLENDFACTOR];
    const float rgba[4] = {
        ((constant >> 16) & 0xffu) / 255.0f, ((constant >> 8) & 0xffu) / 255.0f,
        (constant & 0xffu) / 255.0f, ((constant >> 24) & 0xffu) / 255.0f,
    };
    memcpy(blend->constant, rgba, sizeof(rgba));
    return osvgpu_blend_valid(blend);
}

static HRESULT APIENTRY set_stream_source(HANDLE handle, const D3DDDIARG_SETSTREAMSOURCE *args)
{
    osvgpu_d3d9_device *device = handle;
    if (!device || !args) return E_INVALIDARG;
    if (args->Stream) /* Only stream 0 is drawn from. */
        return args->hVertexBuffer ? D3DERR_NOTAVAILABLE : S_OK;
    if (args->hVertexBuffer && !find_resource(device, args->hVertexBuffer))
        return E_INVALIDARG;
    device->stream = args->hVertexBuffer;
    device->stream_offset = args->Offset;
    device->stream_stride = args->Stride;
    return S_OK;
}

/* The declaration d3d9.dll builds for XYZRHW | DIFFUSE vertices. */
static BOOL position_and_color(const osvgpu_d3d9_decl *decl, UINT *position, UINT *color)
{
    BOOL have_position = FALSE, have_color = FALSE;
    if (!decl) return FALSE;
    for (UINT i = 0; i < decl->count; ++i) {
        const D3DDDIVERTEXELEMENT *e = &decl->elements[i];
        if (e->Stream || e->UsageIndex) return FALSE;
        if (e->Usage == D3DDECLUSAGE_POSITIONT && e->Type == D3DDECLTYPE_FLOAT4 &&
            !have_position) {
            *position = e->Offset;
            have_position = TRUE;
        } else if (e->Usage == D3DDECLUSAGE_COLOR && e->Type == D3DDECLTYPE_D3DCOLOR &&
                   !have_color) {
            *color = e->Offset;
            have_color = TRUE;
        } else {
            return FALSE;
        }
    }
    return have_position && have_color;
}

/* The vertex the draw's i-th corner uses. */
static UINT vertex_index(const BYTE *indices, UINT index_size, UINT i)
{
    if (!indices) return i;
    if (index_size == sizeof(WORD)) {
        WORD index;
        memcpy(&index, indices + (size_t)i * sizeof(index), sizeof(index));
        return index;
    }
    UINT index;
    memcpy(&index, indices + (size_t)i * sizeof(index), sizeof(index));
    return index;
}

/* vertex_zero is the byte offset in stream 0 of the vertex that index 0, or the
 * first vertex of a draw without indices, names. It may be negative when there
 * are indices. indices points at the draw's first index and is NULL without. */
static HRESULT draw_vertices(osvgpu_d3d9_device *device, D3DPRIMITIVETYPE type,
                             UINT primitives, INT64 vertex_zero,
                             const BYTE *indices, UINT index_size)
{
    if (!primitives) return S_OK;
    if ((type != D3DPT_TRIANGLELIST && type != D3DPT_TRIANGLESTRIP) ||
        primitives > OSVGPU_D3D9_MAX_VERTICES)
        return D3DERR_NOTAVAILABLE;
    const UINT count = type == D3DPT_TRIANGLELIST ? primitives * 3u : primitives + 2u;
    if (count > OSVGPU_D3D9_MAX_VERTICES) return D3DERR_NOTAVAILABLE;

    const DWORD *state = device->states;
    if (state[D3DDDIRS_ALPHATESTENABLE] ||
        state[D3DDDIRS_FOGENABLE] || state[D3DDDIRS_SRGBWRITEENABLE] ||
        state[D3DDDIRS_FILLMODE] != D3DFILL_SOLID ||
        state[D3DDDIRS_SHADEMODE] != D3DSHADE_GOURAUD)
        return D3DERR_NOTAVAILABLE;

    UINT position_offset = 0, color_offset = 0;
    if (!position_and_color(device->decl, &position_offset, &color_offset))
        return D3DERR_NOTAVAILABLE;
    const osvgpu_d3d9_resource *stream = find_resource(device, device->stream);
    const UINT stride = device->stream_stride;
    if (!stream || !stream->buffer || !stream->pixels || !stride ||
        stride < position_offset + 16u || stride < color_offset + 4u)
        return E_INVALIDARG;
    const UINT used = max(position_offset + 16u, color_offset + 4u);
    const INT64 first = (INT64)device->stream_offset + vertex_zero;
    /* Every vertex is checked before anything is written or submitted. */
    for (UINT i = 0; i < count; ++i) {
        const INT64 at = first +
            (INT64)((UINT64)vertex_index(indices, index_size, i) * stride);
        if (at < 0 || (UINT64)at + used > stream->width)
            return E_INVALIDARG;
    }
    osvgpu_d3d9_resource *target = device->render_target;
    if (!target || !target->allocation) return E_INVALIDARG;
    struct osvgpu_draw_blend blend;
    if (!blend_state(state, target->format, &blend)) return D3DERR_NOTAVAILABLE;
    /* Without a bound depth buffer the depth states have no effect. */
    osvgpu_d3d9_resource *depth = NULL;
    if (device->depth_stencil) {
        if (state[D3DDDIRS_STENCILENABLE] || state[D3DDDIRS_ZENABLE] > D3DZB_TRUE)
            return D3DERR_NOTAVAILABLE; /* stencil, or a w-buffer */
        if (state[D3DDDIRS_ZENABLE]) depth = device->depth_stencil;
    }
    if (depth && (depth->width != target->width || depth->height != target->height ||
                  state[D3DDDIRS_ZFUNC] < D3DCMP_NEVER ||
                  state[D3DDDIRS_ZFUNC] > D3DCMP_ALWAYS))
        return D3DERR_NOTAVAILABLE;

    /* Pre-transformed vertices are placed by the viewport only as a clip. */
    LONG left = 0, top = 0, right = target->width, bottom = target->height;
    if (device->viewport.Width && device->viewport.Height) {
        left = max(left, (LONG)device->viewport.X);
        top = max(top, (LONG)device->viewport.Y);
        right = min(right, (LONG)(device->viewport.X + device->viewport.Width));
        bottom = min(bottom, (LONG)(device->viewport.Y + device->viewport.Height));
    }
    if (device->scissor_test) {
        left = max(left, device->scissor.left);
        top = max(top, device->scissor.top);
        right = min(right, device->scissor.right);
        bottom = min(bottom, device->scissor.bottom);
    }
    if (left >= right || top >= bottom) return S_OK;

    HRESULT status = prepare_pipeline(device);
    if (FAILED(status)) return status;
    if (!device->render || !device->lock_allocation || !device->unlock_allocation ||
        !device->command_buffer || device->command_buffer_size < sizeof(struct osvgpu_wddm_draw) ||
        !device->allocation_list || device->allocation_list_size < (depth ? 6u : 4u))
        return D3DERR_NOTAVAILABLE;
    if (depth) {
        status = prepare_tiled_target(device, target);
        if (FAILED(status)) return status;
    }

    /* Locking waits for the draw that read the buffer last. */
    D3DDDICB_LOCK lock = {.hAllocation = device->vertices.allocation};
    lock.Flags.LockEntire = TRUE;
    status = device->lock_allocation(device->runtime_device, &lock);
    if (FAILED(status)) return status;
    if (!lock.pData) {
        status = E_FAIL;
    } else {
        /* Direct3D 9 puts pixel centres on integer coordinates; the hardware
         * samples at the half. */
        const float half_width = target->width * 0.5f, half_height = target->height * 0.5f;
        osvgpu_d3d9_clip_vertex *out = lock.pData;
        for (UINT i = 0; i < count; ++i) {
            const BYTE *in = stream->pixels + (first +
                (INT64)((UINT64)vertex_index(indices, index_size, i) * stride));
            float xyzrhw[4];
            D3DCOLOR color;
            memcpy(xyzrhw, in + position_offset, sizeof(xyzrhw));
            memcpy(&color, in + color_offset, sizeof(color));
            const float w = xyzrhw[3] != 0.0f ? 1.0f / xyzrhw[3] : 1.0f;
            out[i] = (osvgpu_d3d9_clip_vertex){
                .position = {
                    ((xyzrhw[0] + 0.5f) / half_width - 1.0f) * w,
                    (1.0f - (xyzrhw[1] + 0.5f) / half_height) * w,
                    xyzrhw[2] * w, w,
                },
                .color = {
                    ((color >> 16) & 0xffu) / 255.0f, ((color >> 8) & 0xffu) / 255.0f,
                    (color & 0xffu) / 255.0f, ((color >> 24) & 0xffu) / 255.0f,
                },
            };
        }
    }
    D3DDDICB_UNLOCK unlock = {.NumAllocations = 1, .phAllocations = &lock.hAllocation};
    const HRESULT released = device->unlock_allocation(device->runtime_device, &unlock);
    if (FAILED(status)) return status;
    if (FAILED(released)) return released;

    struct osvgpu_wddm_draw command = {
        .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = sizeof(command), .operation = OSVGPU_WDDM_COMMAND_DRAW,
        .target = 0, .vs = 1, .ps = 2,
        .vs_bytes = device->vs.code_bytes, .ps_bytes = device->ps.code_bytes,
        .vs_gprs = device->vs.gprs, .ps_gprs = device->ps.gprs,
        .width = target->width, .height = target->height, .pitch = target->pitch,
        .format = target->wddm_format,
        /* D3DPT_TRIANGLELIST and STRIP have the Direct3D 10 values. */
        .topology = type, .count = count, .instances = 1,
        .buffer_count = 1, .attribute_count = 2,
        .buffers = {{.allocation = 3, .stride = sizeof(osvgpu_d3d9_clip_vertex)}},
        .attributes = {
            {.reg = 0, .offset = 0, .format = DXGI_FORMAT_R32G32B32A32_FLOAT},
            {.reg = 1, .offset = 16, .format = DXGI_FORMAT_R32G32B32A32_FLOAT},
        },
        .blend = blend,
    };
    /* Direct3D 9 names the winding it culls; clockwise is the front here. */
    if (state[D3DDDIRS_CULLMODE] == D3DCULL_CCW) command.flags |= OSVGPU_DRAW_CULL_BACK;
    if (state[D3DDDIRS_CULLMODE] == D3DCULL_CW) command.flags |= OSVGPU_DRAW_CULL_FRONT;
    const float scale[3] = {target->width * 0.5f, -(target->height * 0.5f), 1.0f};
    const float offset[3] = {target->width * 0.5f, target->height * 0.5f, 0.0f};
    const float depth_max = 1.0f;
    memcpy(command.viewport_scale, scale, sizeof(scale));
    memcpy(command.viewport_offset, offset, sizeof(offset));
    memcpy(&command.depth_max, &depth_max, sizeof(depth_max));
    if (left || top || right != (LONG)target->width || bottom != (LONG)target->height) {
        command.flags |= OSVGPU_DRAW_SCISSOR;
        command.scissor[0] = left;
        command.scissor[1] = top;
        command.scissor[2] = right;
        command.scissor[3] = bottom;
    }

    if (!depth) {
        const D3DKMT_HANDLE allocations[4] = {
            target->allocation, device->vs.buffer.allocation,
            device->ps.buffer.allocation, device->vertices.allocation,
        };
        /* Even if the call fails. */
        target->submitted = TRUE;
        device->vs.buffer.submitted = device->ps.buffer.submitted = TRUE;
        device->vertices.submitted = TRUE;
        return submit_packet(device, &command, sizeof(command), allocations, 1u, 4);
    }

    /* D3DCMPFUNC has the Direct3D 10 values the packet takes. The depth buffer
     * is allocation 4, named one-based. */
    command.depth_control = 5u |
        (state[D3DDDIRS_ZFUNC] << OSVGPU_DRAW_DEPTH_COMPARE_SHIFT) |
        (state[D3DDDIRS_ZWRITEENABLE] ? OSVGPU_DRAW_DEPTH_WRITE : 0u);
    command.flags |= OSVGPU_DRAW_BATCHED_BACKING;
    command.pitch = target->tiled_pitch;
    const osvgpu_wddm_color_copy copy = {
        OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION, sizeof(copy),
        OSVGPU_WDDM_COMMAND_COPY_COLOR, left, top, left, top, right - left, bottom - top,
    };
    const D3DKMT_HANDLE copied[2] = {target->allocation, target->tiled.allocation};
    target->submitted = target->tiled.submitted = TRUE;
    status = submit_packet(device, &copy, sizeof(copy), copied, 2u, 2);
    if (FAILED(status)) return status;
    /* The linear target is last: the miniport copies the drawn rectangle to it. */
    const D3DKMT_HANDLE allocations[6] = {
        target->tiled.allocation, device->vs.buffer.allocation,
        device->ps.buffer.allocation, device->vertices.allocation,
        depth->allocation, target->allocation,
    };
    depth->submitted = TRUE;
    device->vs.buffer.submitted = device->ps.buffer.submitted = TRUE;
    device->vertices.submitted = TRUE;
    return submit_packet(device, &command, sizeof(command), allocations,
        (1u << 0) | (1u << 5) | (state[D3DDDIRS_ZWRITEENABLE] ? 1u << 4 : 0u), 6);
}

static HRESULT APIENTRY draw_primitive2(HANDLE handle, const D3DDDIARG_DRAWPRIMITIVE2 *args)
{
    if (!handle || !args) return E_INVALIDARG;
    return draw_vertices(handle, args->PrimitiveType, args->PrimitiveCount,
                         args->FirstVertexOffset, NULL, 0);
}

static HRESULT APIENTRY draw_indexed_primitive2(
    HANDLE handle, const D3DDDIARG_DRAWINDEXEDPRIMITIVE2 *args, UINT index_size,
    const void *indices, const UINT *edge_flags)
{
    (void)edge_flags; /* They only matter to wireframe, which is refused. */
    if (!handle || !args || !indices ||
        (index_size != sizeof(WORD) && index_size != sizeof(UINT)))
        return E_INVALIDARG;
    OSVGPU_D3D9_TRACE("D3D9DrawIndexed2 type base min num", (UINT)args->PrimitiveType,
        (UINT)args->BaseVertexOffset, args->MinIndex, args->NumVertices);
    OSVGPU_D3D9_TRACE("D3D9DrawIndexed2 start prims size", args->StartIndexOffset,
        args->PrimitiveCount, index_size);
    return draw_vertices(handle, args->PrimitiveType, args->PrimitiveCount,
                         args->BaseVertexOffset,
                         (const BYTE *)indices + args->StartIndexOffset, index_size);
}
