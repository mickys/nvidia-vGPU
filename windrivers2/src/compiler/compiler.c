/* MIT. In-process SM4 adapter and native compiler boundary. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "osvgpu/compiler.h"
#include "osvgpu/shader.h"
#include "vkd3d_shader.h"
#include "compiler/glsl_types.h"
#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "compiler/nir/nir_deref.h"
#include "compiler/spirv/nir_spirv.h"
#include "nouveau/headers/nv_device_info.h"
#include "nouveau/compiler/nak.h"
#include "util/ralloc.h"

/* Not yet a runtime CB ABI: programs needing these tables are rejected. */
const struct nak_constant_offset_info nak_const_offsets_base = {0};
const struct nak_constant_offset_info nak_const_offsets_turing_graphics = {0};

#include "osvgpu_ubo.inc"
#include "osvgpu_tex.inc"

/* Explicit caller contract: hardware vertex IDs have already had the draw
 * start removed. Remove the Vulkan BaseVertex correction introduced by
 * vkd3d. Instance starts are applied to the fetch address and the hardware
 * global base instance stays zero, so the Vulkan BaseInstance term is zero. */
static bool osvgpu_lower_zero_based_draw_ids(nir_builder *b,
    nir_intrinsic_instr *load,void *data)
{
    (void)data;
    if(load->intrinsic!=nir_intrinsic_load_first_vertex &&
       load->intrinsic!=nir_intrinsic_load_base_instance)return false;
    b->cursor=nir_before_instr(&load->instr);
    nir_def_rewrite_uses(&load->def,nir_imm_int(b,0));
    return true;
}


static int fail(char *error, uint32_t bytes, int status, const char *message)
{
    if (error && bytes) snprintf(error, bytes, "%s", message);
    return status;
}

/* Check validated DXBC declarations before vkd3d lowers their qualifiers.
 * The backend loses noperspective centroid and may omit Sample on built-ins.
 * The draw ABI cannot carry the sample-frequency requirement. */
static const char *unsupported_pixel_interpolation(const uint32_t *code, uint32_t count)
{
    for (uint32_t offset = 2; offset < count;) {
        const uint32_t token = code[offset];
        const uint32_t opcode = token & 0x7ffu;
        /* Only DCL_INPUT_PS and DCL_INPUT_PS_SIV encode interpolation. */
        if (opcode == 0x62u || opcode == 0x64u) {
            const uint32_t interpolation = (token >> 11) & 0xfu;
            if (interpolation == 5) /* LINEAR_NOPERSPECTIVE_CENTROID */
                return "Pixel input noperspective centroid interpolation is unsupported";
            if (interpolation == 6 || interpolation == 7) /* SM4.1 sample modes */
                return "Sample-frequency pixel input interpolation is unsupported";
        }
        /* CUSTOMDATA stores the length in the next token. */
        offset += opcode == 53u ? code[offset + 1] : (token >> 24) & 0x7fu;
    }
    return NULL;
}

/* Admit only the resource-free SM4 triangle passthrough form until the
 * bridge validates more GS operands and provides their runtime contracts.
 * Match complete DXBC instructions, including operand encodings. Token
 * framing has already been validated by osvgpu_shader_validate(). */
static bool geometry_passthrough(const struct osvgpu_compile_request *in)
{
    static const uint32_t declarations[] = {
        0x05000061, 0x002010f2, 3, 0, 1, /* dcl_input_siv v[3][0].xyzw, position */
        0x0100185d,                      /* dcl_inputprimitive triangle */
        0x0100285c,                      /* dcl_outputtopology trianglestrip */
        0x04000067, 0x001020f2, 0, 1,    /* dcl_output_siv o0.xyzw, position */
        0x0200005e, 3,                   /* dcl_maxout 3 */
    };
    static const uint32_t move[] = {
        0x06000036, 0x001020f2, 0, 0x00201e46, /* mov o0.xyzw, v[vertex][0].xyzw */
    };
    const uint32_t body = 2 + sizeof(declarations) / sizeof(*declarations);
    const uint32_t ret = body + 3 * 7;
    if ((in->code[0] & 0xffffu) != 0x40 ||
        (in->dwords != ret + 1 && in->dwords != ret + 2) ||
        in->input_count != 1 || in->output_count != 1 ||
        in->inputs[0].system_value != 1 || in->outputs[0].system_value != 1 ||
        in->inputs[0].reg != 0 || in->outputs[0].reg != 0 ||
        in->inputs[0].mask != 15 || in->outputs[0].mask != 15 ||
        memcmp(in->code + 2, declarations, sizeof(declarations)))
        return false;

    for (uint32_t i = 0; i < 3; ++i) {
        const uint32_t *instruction = in->code + body + i * 7;
        if (memcmp(instruction, move, sizeof(move)) ||
            instruction[4] >= 3 || instruction[5] != 0 ||
            instruction[6] != 0x01000013) /* emit */
            return false;
    }
    if (in->dwords == ret + 2 && in->code[ret] != 0x01000009) /* cut */
        return false;
    return in->code[in->dwords - 1] == 0x0100003e; /* ret */
}

static int signature_blob(const struct osvgpu_compiler_signature *sig,
    uint32_t count, uint32_t stage, int output, struct vkd3d_shader_code *blob)
{
    static const char *names[] = {"TEXCOORD", "SV_Position", "SV_ClipDistance",
        "SV_CullDistance", "SV_RenderTargetArrayIndex", "SV_ViewportArrayIndex",
        "SV_VertexID", "SV_PrimitiveID", "SV_InstanceID", "SV_IsFrontFace", "SV_SampleIndex"};
    size_t capacity = 8 + count * (24 + 32);
    uint32_t *data = calloc(1, capacity);
    if (!data) return OSVGPU_COMPILE_NOMEM;
    data[0] = count; data[1] = 8;
    size_t offset = 8 + count * 24;
    for (uint32_t i = 0; i < count; ++i) {
        /* SM4 uses a dedicated scalar output register for SV_Depth.
         * Microsoft DXBC represents it with register index UINT32_MAX. */
        const bool depth = stage == OSVGPU_SHADER_PIXEL && output &&
            sig[i].system_value == 0 && sig[i].reg == UINT32_MAX &&
            sig[i].mask == 1;
        if (sig[i].system_value >= sizeof(names) / sizeof(names[0]) ||
            (!depth && sig[i].reg >= 128) || !sig[i].mask ||
            (sig[i].mask & ~15u)) {
            free(data); return OSVGPU_COMPILE_UNSUPPORTED;
        }
        const char *name = names[sig[i].system_value];
        if (stage == OSVGPU_SHADER_PIXEL && output && !sig[i].system_value)
            name = depth ? "SV_Depth" : "SV_Target";
        uint32_t *entry = data + 2 + 6 * i;
        entry[0] = (uint32_t)offset;
        entry[1] = (depth || sig[i].system_value) ? 0 : sig[i].reg;
        entry[2] = sig[i].system_value;
        /* DDI registers are typeless; typed operations remain in the program.
         * System-generated integer inputs have an explicit integer signature. */
        entry[3] = sig[i].system_value >= 4 ? 1 : 3;
        entry[4] = sig[i].reg;
        entry[5] = sig[i].mask | ((output ? (~sig[i].mask & 15u) : sig[i].mask) << 8);
        size_t length = strlen(name) + 1;
        memcpy((char *)data + offset, name, length);
        offset += length;
    }
    blob->code = data; blob->size = offset;
    return 0;
}

OSVGPU_COMPILER_API void osvgpu_compiler_free(struct osvgpu_compiled_program *out)
{
    if (!out || out->size != sizeof(*out) || out->abi != OSVGPU_COMPILER_ABI) return;
    free(out->code);
    memset(out, 0, sizeof(*out));
    out->size = sizeof(*out); out->abi = OSVGPU_COMPILER_ABI;
}

OSVGPU_COMPILER_API int osvgpu_compiler_compile(const struct osvgpu_compile_request *in,
    struct osvgpu_compiled_program *out, char *error, uint32_t error_bytes)
{
    uint32_t stage, count;
    if (!in || !out || in->size != sizeof(*in) || in->abi != OSVGPU_COMPILER_ABI ||
        out->size != sizeof(*out) || out->abi != OSVGPU_COMPILER_ABI ||
        out->code != NULL || (in->flags & ~(OSVGPU_COMPILE_BOUND_CBUFS|OSVGPU_COMPILE_BOUND_TEXTURES|OSVGPU_COMPILE_ZERO_BASED_VERTEX_ID|OSVGPU_COMPILE_BUFFER_LOADS)) || in->sm != 89 ||
        in->input_count > 128 || in->output_count > 128 ||
        (in->input_count && !in->inputs) || (in->output_count && !in->outputs) ||
        osvgpu_shader_validate(in->code, in->dwords, &stage, &count) ||
        count != in->dwords || stage != in->stage)
        return fail(error, error_bytes, OSVGPU_COMPILE_INVALID, "Invalid compiler request or output ownership");
    memset(out, 0, sizeof(*out)); out->size = sizeof(*out); out->abi = OSVGPU_COMPILER_ABI;
    if (stage == OSVGPU_SHADER_PIXEL) {
        const char *reason = unsupported_pixel_interpolation(in->code, count);
        if (reason)
            return fail(error, error_bytes, OSVGPU_COMPILE_UNSUPPORTED, reason);
    }
    const bool geometry = stage == OSVGPU_SHADER_GEOMETRY;
    if (geometry && !geometry_passthrough(in))
        return fail(error, error_bytes, OSVGPU_COMPILE_UNSUPPORTED,
            "Only resource-free SM4 triangle position passthrough geometry shaders are supported");
    struct vkd3d_shader_code input_sig = {0}, output_sig = {0}, dxbc = {0}, spirv = {0};
    struct nak_compiler *nak = NULL;
    nir_shader *nir = NULL;
    struct nak_shader_bin *binary = NULL;
    char *messages = NULL;
    int dxbc_owned = 0, spirv_owned = 0;
    int status = signature_blob(in->inputs, in->input_count, stage, 0, &input_sig);
    if (status) goto done;
    status = signature_blob(in->outputs, in->output_count, stage, 1, &output_sig);
    if (status) goto done;
    const struct vkd3d_shader_dxbc_section_desc sections[] = {
        {0x52444853u, {in->code, count * 4u}}, /* SHDR */
        {0x4e475349u, input_sig}, {0x4e47534fu, output_sig},
    };
    status = vkd3d_shader_serialize_dxbc(3, sections, &dxbc, &messages);
    if (status < 0) { status = OSVGPU_COMPILE_FAILED; goto done; }
    dxbc_owned = 1;
    vkd3d_shader_free_messages(messages); messages = NULL;
    struct vkd3d_shader_resource_binding cb_bindings[158]={0};
    for(uint32_t i=0;i<14;i++){
        cb_bindings[i].type=VKD3D_SHADER_DESCRIPTOR_TYPE_CBV;
        cb_bindings[i].register_index=i;
        cb_bindings[i].shader_visibility=stage==1?VKD3D_SHADER_VISIBILITY_VERTEX:VKD3D_SHADER_VISIBILITY_PIXEL;
        cb_bindings[i].flags=VKD3D_SHADER_BINDING_FLAG_BUFFER;
        cb_bindings[i].binding=(struct vkd3d_shader_descriptor_binding){0,i,1};
    }
    if(in->flags&OSVGPU_COMPILE_BOUND_TEXTURES)for(uint32_t i=0;i<144;i++){
        uint32_t n=14+i,slot=i<128?i:i-128;
        cb_bindings[n].type=i<128?VKD3D_SHADER_DESCRIPTOR_TYPE_SRV:VKD3D_SHADER_DESCRIPTOR_TYPE_SAMPLER;
        cb_bindings[n].register_index=slot;
        cb_bindings[n].shader_visibility=stage==1?VKD3D_SHADER_VISIBILITY_VERTEX:VKD3D_SHADER_VISIBILITY_PIXEL;
        cb_bindings[n].flags=VKD3D_SHADER_BINDING_FLAG_IMAGE;
        if(i<128 && (in->flags&OSVGPU_COMPILE_BUFFER_LOADS))
            cb_bindings[n].flags|=VKD3D_SHADER_BINDING_FLAG_BUFFER;
        cb_bindings[n].binding=(struct vkd3d_shader_descriptor_binding){i<128?1:2,slot,1};
    }
    const struct vkd3d_shader_interface_info cb_interface={
        .type=VKD3D_SHADER_STRUCTURE_TYPE_INTERFACE_INFO,
        .bindings=cb_bindings,.binding_count=(in->flags&OSVGPU_COMPILE_BOUND_TEXTURES)?158:14,
    };
    const struct vkd3d_shader_compile_info info = {
        .type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO, .source = dxbc,
        .next=in->flags && !geometry ? &cb_interface : NULL,
        .source_type = VKD3D_SHADER_SOURCE_DXBC_TPF,
        .target_type = VKD3D_SHADER_TARGET_SPIRV_BINARY,
        .log_level = VKD3D_SHADER_LOG_ERROR,
    };
    status = vkd3d_shader_compile(&info, &spirv, &messages);
    if (status < 0) { status = OSVGPU_COMPILE_FAILED; goto done; }
    spirv_owned = 1;
    const struct nv_device_info dev = {.sm = 89, .max_warps_per_mp = 48,
        .cls_eng3d = 0xc997, .cls_compute = 0xc9c0};
    nak = nak_compiler_create(&dev);
    if (!nak) { status = OSVGPU_COMPILE_NOMEM; goto done; }
    glsl_type_singleton_init_or_ref();
    const struct spirv_to_nir_options options = {
        .environment = NIR_SPIRV_VULKAN,
        .ubo_addr_format = nir_address_format_32bit_index_offset,
        .ssbo_addr_format = nir_address_format_32bit_index_offset,
        .phys_ssbo_addr_format = nir_address_format_64bit_global,
        .shared_addr_format = nir_address_format_32bit_offset,
    };
    nir = spirv_to_nir(spirv.code, spirv.size / 4, NULL,
        geometry ? MESA_SHADER_GEOMETRY :
        stage == OSVGPU_SHADER_VERTEX ? MESA_SHADER_VERTEX : MESA_SHADER_FRAGMENT,
        "main", &options, nak_nir_options(nak));
    if (!nir) { status = OSVGPU_COMPILE_FAILED; goto native_done; }
    /* vkd3d can emit SPIR-V helpers such as discard. NAK requires the
     * entrypoint body to contain their lowered instructions, not calls. */
    nir_lower_variable_initializers(nir, nir_var_function_temp);
    nir_lower_returns(nir);
    nir_inline_functions(nir);
    nir_remove_non_cmat_call_entrypoints(nir);
    nir_lower_variable_initializers(nir, ~0);
    /* Resource descriptors need real driver lowering, not a zero binding. */
    nir_foreach_variable_with_modes(var, nir,
        nir_var_uniform | nir_var_mem_ubo | nir_var_mem_ssbo | nir_var_image) {
        if(var->data.mode==nir_var_mem_ubo && (in->flags&OSVGPU_COMPILE_BOUND_CBUFS))continue;
        if(var->data.mode==nir_var_uniform && (in->flags&OSVGPU_COMPILE_BOUND_TEXTURES))continue;
        status = OSVGPU_COMPILE_UNSUPPORTED; goto native_done;
    }
    nak_preprocess_nir(nir, nak);
    uint32_t cb_mask=0;
    if((in->flags&OSVGPU_COMPILE_BOUND_CBUFS) && !osvgpu_lower_ubos(nir,&cb_mask)){
        status=OSVGPU_COMPILE_UNSUPPORTED;goto native_done;
    }
    struct osvgpu_texture_usage textures={0};
    if((in->flags&OSVGPU_COMPILE_BOUND_TEXTURES) && !osvgpu_lower_textures(nir,&textures,(in->flags&OSVGPU_COMPILE_BUFFER_LOADS)!=0)){
        status=OSVGPU_COMPILE_UNSUPPORTED;goto native_done;
    }
    if(stage==OSVGPU_SHADER_VERTEX && (in->flags&OSVGPU_COMPILE_ZERO_BASED_VERTEX_ID)){
        nir_shader_intrinsics_pass(nir,osvgpu_lower_zero_based_draw_ids,nir_metadata_control_flow,NULL);
        nir_opt_dce(nir);
    }
    nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
    /* Draw-parameter intrinsics require a driver root table. Do not let them
     * reach NAK's fatal unsupported-intrinsic path or substitute fake zeros. */
    if (BITSET_TEST(nir->info.system_values_read, SYSTEM_VALUE_FIRST_VERTEX) ||
        BITSET_TEST(nir->info.system_values_read, SYSTEM_VALUE_BASE_VERTEX) ||
        BITSET_TEST(nir->info.system_values_read, SYSTEM_VALUE_IS_INDEXED_DRAW) ||
        BITSET_TEST(nir->info.system_values_read, SYSTEM_VALUE_BASE_INSTANCE) ||
        BITSET_TEST(nir->info.system_values_read, SYSTEM_VALUE_DRAW_ID)) {
        status = OSVGPU_COMPILE_UNSUPPORTED; goto native_done;
    }
    if (BITSET_TEST(nir->info.system_values_read, SYSTEM_VALUE_SAMPLE_POS) ||
        BITSET_TEST(nir->info.system_values_read, SYSTEM_VALUE_SAMPLE_POS_OR_CENTER)) {
        status = OSVGPU_COMPILE_UNSUPPORTED; goto native_done;
    }
    /* Small SM4 indexable temporaries can stay in registers. Bound expansion
     * to 32 elements; larger arrays still require unsupported local memory. */
    nir_lower_indirect_derefs_to_if_else_trees(nir,nir_var_function_temp,32);
    nak_lower_nir_before_linking(nir, nak); nir->info.io_lowered = true;
    const struct nak_fs_key key = {0};
    binary = nak_compile_shader(nir, false, nak, 0, stage == 0 ? &key : NULL, false);
    if (!binary || !binary->code_size || binary->code_size % 16) {
        status = OSVGPU_COMPILE_FAILED; goto native_done;
    }
    out->code = malloc(binary->code_size);
    if (!out->code) { status = OSVGPU_COMPILE_NOMEM; goto native_done; }
    memcpy(out->code, binary->code, binary->code_size);
    memcpy(out->sph, binary->info.hdr, sizeof(out->sph));
    out->stage = stage; out->sm = in->sm; out->code_bytes = binary->code_size;
    out->gprs = binary->info.num_gprs; out->local_bytes = binary->info.slm_size; out->cb_mask=cb_mask;
    memcpy(out->srv_mask,textures.resources,sizeof(out->srv_mask));
    out->sampler_mask=textures.samplers;
    memcpy(out->buffer_mask,textures.buffers,sizeof(out->buffer_mask));
    status = 0;
native_done:
    if (binary) nak_shader_bin_destroy(binary);
    if (nir) ralloc_free(nir);
    glsl_type_singleton_decref();
done:
    if (nak) nak_compiler_destroy(nak);
    if (status) fail(error, error_bytes, status, messages ? messages : "Shader lowering unsupported or compilation failed");
    else if (error && error_bytes) error[0] = 0;
    vkd3d_shader_free_messages(messages);
    /* A failed vkd3d compile can free generated SPIR-V without clearing its
     * output pointer. Ownership transfers only on success. */
    if (spirv_owned) vkd3d_shader_free_shader_code(&spirv);
    if (dxbc_owned) vkd3d_shader_free_shader_code(&dxbc);
    free((void *)input_sig.code); free((void *)output_sig.code);
    return status;
}
