/* The DDI supplies standard stage signatures separately from its bytecode. */
static void osvgpu_d3d12_save_signature(struct osvgpu_compiler_signature *out,
    const D3D12DDIARG_SIGNATURE_ENTRY_0012 *in, UINT count)
{
    for (UINT i = 0; i < count; ++i)
        out[i] = (struct osvgpu_compiler_signature){in[i].SystemValue, in[i].Register, in[i].Mask};
}

/* Extract SM4/5 tokens when the runtime provided a DXBC container. */
static const UINT *osvgpu_d3d12_tokens(const struct osvgpu_d3d12_shader *s, UINT *words)
{
    const UINT *tokens = (const UINT *)s->code;
    if (s->bytes < 8 || s->bytes % 4) return NULL;
    *words = (UINT)(s->bytes / 4);
    if (tokens[0] != 0x43425844u) return tokens;
    if (*words < 8 || tokens[7] > *words - 8) return NULL;
    for (UINT i = 0; i < tokens[7]; ++i) {
        UINT offset = tokens[8 + i];
        if (offset % 4 || offset > s->bytes - 8) return NULL;
        const UINT *part = tokens + offset / 4;
        if (part[0] != 0x58454853u && part[0] != 0x52444853u) continue; /* SHEX, SHDR */
        if (part[1] % 4 || part[1] > s->bytes - offset - 8) return NULL;
        *words = part[1] / 4;
        return part + 2;
    }
    return NULL;
}

struct osvgpu_d3d12_program {
    struct osvgpu_d3d12_heap_backing *image;
    UINT bytes, registers, cb_mask, srv_mask, sampler_mask;
};

static HRESULT osvgpu_d3d12_compile_program(struct osvgpu_d3d12_device *device,
    const struct osvgpu_d3d12_shader *s, UINT stage, osvgpu_compiler_compile_fn compile,
    osvgpu_compiler_free_fn release, struct osvgpu_d3d12_program *out)
{
    UINT words, actual_stage, parsed;
    const UINT *tokens = osvgpu_d3d12_tokens(s, &words);
    if (!tokens || osvgpu_shader_validate(tokens, words, &actual_stage, &parsed) ||
        actual_stage != stage || !s->signatures_valid)
        return DXGI_ERROR_UNSUPPORTED;
    const struct osvgpu_compile_request request = {
        .size = sizeof(request), .abi = OSVGPU_COMPILER_ABI, .stage = stage, .sm = 89,
        .flags = OSVGPU_COMPILE_BOUND_CBUFS | OSVGPU_COMPILE_BOUND_TEXTURES,
        .code = tokens, .dwords = parsed, .inputs = s->inputs, .input_count = s->input_count,
        .outputs = s->outputs, .output_count = s->output_count,
    };
    struct osvgpu_compiled_program program = {.size = sizeof(program), .abi = OSVGPU_COMPILER_ABI};
    char error[256] = {0};
    if (compile(&request, &program, error, sizeof(error)))
        return DXGI_ERROR_UNSUPPORTED;
    size_t bytes, used;
    HRESULT hr = DXGI_ERROR_UNSUPPORTED;
    if (!program.local_bytes && !(program.cb_mask & ~15u) &&
        !(program.sampler_mask & ~(stage == OSVGPU_SHADER_PIXEL ? 15u : 0u)) &&
        !(program.srv_mask[0] & ~(stage == OSVGPU_SHADER_PIXEL ? 255u : 0u)) && !program.srv_mask[1] && !program.srv_mask[2] && !program.srv_mask[3] &&
        !osvgpu_shader_image_size(program.code_bytes, OSVGPU_RESOURCE_MAX_BYTES, &bytes)) {
        const D3D12DDIARG_CREATEHEAP_0001 props = {.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK};
        hr = osvgpu_d3d12_new_backing(device, &props, bytes, &out->image);
        if (SUCCEEDED(hr)) {
            if (osvgpu_shader_image_pack(program.sph, program.code, program.code_bytes,
                    out->image->memory, out->image->bytes, &used))
                hr = E_INVALIDARG;
            else {
                out->bytes = (UINT)used;
                out->registers = program.gprs;
                out->cb_mask = program.cb_mask;
                out->srv_mask = program.srv_mask[0];
                out->sampler_mask = program.sampler_mask;
            }
        }
    }
    release(&program);
    return hr;
}

static HRESULT osvgpu_d3d12_compile_pair(struct osvgpu_d3d12_device *device,
    const struct osvgpu_d3d12_shader *vs, const struct osvgpu_d3d12_shader *ps,
    struct osvgpu_d3d12_program *vertex, struct osvgpu_d3d12_program *pixel)
{
    HMODULE module = NULL;
    HRESULT hr = osvgpu_open_compiler(&module);
    if (FAILED(hr)) return hr;
    osvgpu_compiler_compile_fn compile;
    osvgpu_compiler_free_fn release;
    FARPROC proc = GetProcAddress(module, "osvgpu_compiler_compile");
    memcpy(&compile, &proc, sizeof(compile));
    proc = GetProcAddress(module, "osvgpu_compiler_free");
    memcpy(&release, &proc, sizeof(release));
    if (compile && release) {
        HMODULE pinned;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            (LPCWSTR)(ULONG_PTR)compile, &pinned);
        osvgpu_redirect_compiler_scratch(module);
        hr = osvgpu_d3d12_compile_program(device, vs, OSVGPU_SHADER_VERTEX, compile, release, vertex);
        if (SUCCEEDED(hr))
            hr = osvgpu_d3d12_compile_program(device, ps, OSVGPU_SHADER_PIXEL, compile, release, pixel);
    } else hr = HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    FreeLibrary(module);
    return hr;
}
