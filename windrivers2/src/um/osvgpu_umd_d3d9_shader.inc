/* Lower the single-texture SM2/SM3 programs the existing draw packet can
 * express. Each accepted instruction has a corresponding operation in the
 * vertex upload or the compiled textured GPU program. */
typedef struct shader_reader {
    const UINT *code;
    UINT words;
} shader_reader;

static BOOL shader_instruction(shader_reader *reader, UINT token,
                               const UINT *operands, UINT count)
{
    while (reader->words && (reader->code[0] & 0xffffu) == D3DSIO_COMMENT) {
        UINT skip = 1u + ((reader->code[0] >> 16) & 0x7fffu);
        if (skip > reader->words) return FALSE;
        reader->code += skip;
        reader->words -= skip;
    }
    if (reader->words <= count || reader->code[0] != token ||
        (count && memcmp(reader->code + 1, operands, count * sizeof(UINT))))
        return FALSE;
    reader->code += count + 1;
    reader->words -= count + 1;
    return TRUE;
}

#define SHADER_OP(op, ...) shader_instruction(r, (op) | \
    ((UINT)ARRAYSIZE(((UINT[]){__VA_ARGS__})) << 24), \
    (const UINT[]){__VA_ARGS__}, (UINT)ARRAYSIZE(((UINT[]){__VA_ARGS__})))

/* Match a componentwise multiply by an unmodified float constant register.
 * Register numbers vary independently between programs. */
static BOOL shader_mul(shader_reader *r, UINT dst, UINT src, UINT limit, INT *constant)
{
    shader_reader probe = *r;
    while (probe.words && (probe.code[0] & 0xffffu) == D3DSIO_COMMENT) {
        UINT skip = 1u + ((probe.code[0] >> 16) & 0x7fffu);
        if (skip > probe.words) return FALSE;
        probe.words -= skip;
        probe.code += skip;
    }
    if (probe.words < 4) return FALSE;
    UINT reg = probe.code[3] & D3DSP_REGNUM_MASK;
    if (reg >= limit || !SHADER_OP(D3DSIO_MUL, dst, src, 0xa0e40000u | reg)) return FALSE;
    *constant = (INT)reg;
    return TRUE;
}

static BOOL lower_vertex_shader(shader_reader *r, BOOL sm3, INT *scale)
{
    /* dcl_position v0, dcl_texcoord v1 */
    if (!SHADER_OP(D3DSIO_DCL, 0x80000000u, 0x900f0000u) ||
        !SHADER_OP(D3DSIO_DCL, 0x80000005u, 0x900f0001u))
        return FALSE;
    if (sm3 && (!SHADER_OP(D3DSIO_DCL, 0x80000000u, 0xe00f0000u) ||
                !SHADER_OP(D3DSIO_DCL, 0x80000005u, 0xe0030001u)))
        return FALSE;
    /* mov oPos, v0 (or mul oPos, v0, cN), mov oT0.xy, v1 */
    const UINT position = sm3 ? 0xe00f0000u : 0xc00f0000u;
    return (SHADER_OP(D3DSIO_MOV, position, 0x90e40000u) ||
            shader_mul(r, position, 0x90e40000u, 256, scale)) &&
        SHADER_OP(D3DSIO_MOV, sm3 ? 0xe0030001u : 0xe0030000u, 0x90e40001u);
}

static BOOL lower_pixel_shader(shader_reader *r, BOOL sm3, INT *tint)
{
    /* dcl t0.xy (or dcl_texcoord v0.xy), dcl_2d s0,
     * texld r0, t0/v0, s0; mov oC0, r0 (or mul oC0, r0, cN). */
    return SHADER_OP(D3DSIO_DCL, sm3 ? 0x80000005u : 0x80000000u,
                     sm3 ? 0x90030000u : 0xb0030000u) &&
        SHADER_OP(D3DSIO_DCL, 0x90000000u, 0xa00f0800u) &&
        SHADER_OP(D3DSIO_TEX, 0x800f0000u, sm3 ? 0x90e40000u : 0xb0e40000u,
                  0xa0e40800u) &&
        (SHADER_OP(D3DSIO_MOV, 0x800f0800u, 0x80e40000u) ||
         shader_mul(r, 0x800f0800u, 0x80e40000u, sm3 ? 224 : 32, tint));
}
#undef SHADER_OP

static HRESULT create_shader(osvgpu_d3d9_device *device, BOOL pixel, UINT bytes,
                             const UINT *code, HANDLE *out)
{
    if (!device || !code || !out || bytes < 8 || bytes % 4) return E_INVALIDARG;
    const UINT version = pixel ? D3DPS_VERSION(0, 0) : D3DVS_VERSION(0, 0);
    const BOOL sm3 = code[0] == (version | 0x0300u);
    if (!sm3 && code[0] != (version | 0x0200u)) return D3DERR_NOTAVAILABLE;
    shader_reader reader = {code + 1, bytes / 4 - 1};
    INT constant = -1;
    BOOL fast = (pixel ? lower_pixel_shader(&reader, sm3, &constant) :
                  lower_vertex_shader(&reader, sm3, &constant)) &&
        shader_instruction(&reader, D3DSIO_END, NULL, 0) && !reader.words;
    if (bytes > 65536) return D3DERR_NOTAVAILABLE;
    d9_translation t = {.pixel = pixel, .capacity = 512u * 1024u};
    t.text = HeapAlloc(GetProcessHeap(), 0, t.capacity);
    if (!t.text) return E_OUTOFMEMORY;
    BOOL ok = translate_shader(&t, device, code, bytes/4);
    HeapFree(GetProcessHeap(), 0, t.text);
    if (!ok) return D3DERR_NOTAVAILABLE;
    osvgpu_d3d9_shader *shader = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*shader) + bytes);
    if (!shader) return E_OUTOFMEMORY;
    shader->next = device->shaders;
    shader->pixel = pixel;
    shader->constant = constant;
    shader->translated = !fast;
    shader->samples = t.sampled;
    shader->cube = t.cube;
    shader->sample_mask=t.sample_mask;
    shader->cube_mask=t.cube_mask;
    shader->volume_mask=t.volume_mask;
    shader->targets = t.targets;
    shader->input_slots = t.input_slots;
    shader->words = bytes/4;
    memcpy(shader->code, code, bytes);
    device->shaders = shader;
    *out = shader;
    return S_OK;
}

static HRESULT APIENTRY create_vs(HANDLE dev, D3DDDIARG_CREATEVERTEXSHADERFUNC *args,
                                  const UINT *code)
{
    return args ? create_shader(dev, FALSE, args->Size, code, &args->ShaderHandle) : E_INVALIDARG;
}
static HRESULT APIENTRY create_ps(HANDLE dev, D3DDDIARG_CREATEPIXELSHADER *args, const UINT *code)
{
    return args ? create_shader(dev, TRUE, args->CodeSize, code, &args->ShaderHandle) : E_INVALIDARG;
}

static HRESULT select_shader(osvgpu_d3d9_device *dev, HANDLE handle, BOOL pixel, BOOL remove)
{
    if (!dev) return E_INVALIDARG;
    osvgpu_d3d9_shader **bound = pixel ? &dev->pixel_shader : &dev->vertex_shader;
    if (!handle && !remove) {
        *bound = NULL;
        return S_OK;
    }
    for (osvgpu_d3d9_shader **slot = &dev->shaders; *slot; slot = &(*slot)->next) {
        osvgpu_d3d9_shader *shader = *slot;
        if (shader != handle || shader->pixel != pixel) continue;
        if (remove) {
            forget_block_binding(dev,shader);
            if (*bound == shader) *bound = NULL;
            *slot = shader->next;
            release_internal(dev, &shader->native.buffer);
            HeapFree(GetProcessHeap(), 0, shader);
        } else {
            *bound = shader;
        }
        return S_OK;
    }
    return E_INVALIDARG;
}
static HRESULT APIENTRY set_vs(HANDLE dev, HANDLE shader) { return select_shader(dev, shader, FALSE, FALSE); }
static HRESULT APIENTRY set_ps(HANDLE dev, HANDLE shader) { return select_shader(dev, shader, TRUE, FALSE); }
static HRESULT APIENTRY delete_vs(HANDLE dev, HANDLE shader) { return select_shader(dev, shader, FALSE, TRUE); }
static HRESULT APIENTRY delete_ps(HANDLE dev, HANDLE shader) { return select_shader(dev, shader, TRUE, TRUE); }

static HRESULT copy_constants(void *file, UINT stride, UINT limit, UINT start, UINT count,
                              const void *values, UINT64 *generation)
{
    if (start > limit || count > limit - start || (count && !values)) return E_INVALIDARG;
    BYTE *to = (BYTE *)file + start * stride;
    if (count && memcmp(to, values, count * stride)) {
        memcpy(to, values, count * stride);
        ++*generation;
    }
    return S_OK;
}
static HRESULT APIENTRY vs_const(HANDLE handle, const D3DDDIARG_SETVERTEXSHADERCONST *args,
                                 const void *values)
{
    osvgpu_d3d9_device *dev = handle;
    return dev && args ? copy_constants(dev->vs_constants, 16, ARRAYSIZE(dev->vs_constants),
        args->Register, args->Count, values, &dev->shader_generation[0]) : E_INVALIDARG;
}
static HRESULT APIENTRY ps_const(HANDLE handle, const D3DDDIARG_SETPIXELSHADERCONST *args,
                                 const float *values)
{
    osvgpu_d3d9_device *dev = handle;
    return dev && args ? copy_constants(dev->ps_constants, 16, ARRAYSIZE(dev->ps_constants),
        args->Register, args->Count, values, &dev->shader_generation[1]) : E_INVALIDARG;
}

static HRESULT APIENTRY set_z_range(HANDLE handle, const D3DDDIARG_ZRANGE *range)
{
    osvgpu_d3d9_device *dev = handle;
    if (!dev || !range) return E_INVALIDARG;
    dev->z_range = *range;
    return S_OK;
}

static HRESULT APIENTRY vs_const_i(HANDLE handle, const D3DDDIARG_SETVERTEXSHADERCONSTI *args,
                                 const INT *values)
{
    osvgpu_d3d9_device *dev = handle;
    return dev && args ? copy_constants(dev->int_constants[0], 16, 16, args->Register,
        args->Count, values, &dev->shader_generation[0]) : E_INVALIDARG;
}

static HRESULT APIENTRY vs_const_b(HANDLE handle, const D3DDDIARG_SETVERTEXSHADERCONSTB *args,
                                 const BOOL *values)
{
    osvgpu_d3d9_device *dev = handle;
    return dev && args ? copy_constants(dev->bool_constants[0], 4, 16, args->Register,
        args->Count, values, &dev->shader_generation[0]) : E_INVALIDARG;
}

static HRESULT APIENTRY ps_const_i(HANDLE handle, const D3DDDIARG_SETPIXELSHADERCONSTI *args,
                                 const INT *values)
{
    osvgpu_d3d9_device *dev = handle;
    return dev && args ? copy_constants(dev->int_constants[1], 16, 16, args->Register,
        args->Count, values, &dev->shader_generation[1]) : E_INVALIDARG;
}

static HRESULT APIENTRY ps_const_b(HANDLE handle, const D3DDDIARG_SETPIXELSHADERCONSTB *args,
                                 const BOOL *values)
{
    osvgpu_d3d9_device *dev = handle;
    return dev && args ? copy_constants(dev->bool_constants[1], 4, 16, args->Register,
        args->Count, values, &dev->shader_generation[1]) : E_INVALIDARG;
}
