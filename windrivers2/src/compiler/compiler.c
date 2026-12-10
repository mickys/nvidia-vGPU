/* MIT. In-process shader input adapters and native compiler boundary. */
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
/* Mesa applies gcc_struct to a packed enum, where MinGW GCC ignores it. */
#if defined(__MINGW32__) && defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wattributes"
#endif
#include "nouveau/compiler/nak.h"
#if defined(__MINGW32__) && defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
#include "util/mesa-blake3.h"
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

static uint32_t sm50_gradient_operand_length(const uint32_t *operand, uint32_t remaining)
{
    if (!remaining)
        return 0;
    /* FXC encodes float2 constants as four immediate words. Direct r#/v#
     * sources use a four-component swizzle, of which XY are consumed. */
    if (operand[0] == 0x00004002u)
        return remaining >= 5 ? 5 : 0;
    if ((operand[0] & ~0x00001ff0u) == 0x00100006u)
        return remaining >= 2 ? 2 : 0;
    return 0;
}

/* FXC describes the Texture2D dimension and float4 return type in two
 * extended sample tokens. Only ordinary, directly indexed operands are
 * admitted to the existing pixel texture lowering. */
static bool sm50_sample_supported(const uint32_t *insn, uint32_t length, uint32_t opcode)
{
    const bool extended = insn[0] & 0x80000000u;
    if (extended) {
        if (length < 11 || insn[1] != 0x800000c2u || insn[2] != 0x00155543u)
            return false;
    } else if (opcode != 0x45 || length != 9) {
        return false;
    }

    if (opcode == 0x49) { /* sample_d: two independently encoded operands */
        const uint32_t ddx = sm50_gradient_operand_length(insn + 11, length - 11);
        if (!ddx)
            return false;
        const uint32_t ddy = sm50_gradient_operand_length(insn + 11 + ddx, length - 11 - ddx);
        if (!ddy || length != 11 + ddx + ddy)
            return false;
    } else if (opcode == 0x48) {
        if (length != 13)
            return false;
        const uint32_t lod = insn[11];
        /* Scalar immediate or an unmodified component of a direct r#/v#. */
        if (lod != 0x00004001u &&
            (lod & ~0x00001030u) != 0x0010000au)
            return false;
    } else if (extended && length != 11) {
        return false;
    }

    const uint32_t *operands = insn + (extended ? 3 : 1);
    const uint32_t dst = operands[0], coord = operands[2], resource = operands[4];
    const uint32_t dst_type = (dst >> 12) & 0xffu;
    const uint32_t coord_type = (coord >> 12) & 0xffu;
    return (dst & ~0xff0f0u) == 0x00100002u && (dst & 0xf0u) &&
           (dst_type == 0 || dst_type == 2) &&
           (coord & ~0xffff0u) == 0x00100006u && coord_type <= 1 &&
           (resource & ~0xff0u) == 0x00107006u && operands[5] < 128 &&
           operands[6] == 0x00106000u && operands[7] < 16;
}

/* VS/PS arithmetic, conditionals and bound float Texture2D pixel samples. */
static bool sm50_supported(const struct osvgpu_compile_request *in)
{
    const bool bound_pixel_textures = in->stage == OSVGPU_SHADER_PIXEL &&
        (in->flags & OSVGPU_COMPILE_BOUND_TEXTURES);
    for (uint32_t offset = 2; offset < in->dwords;) {
        const uint32_t *insn = in->code + offset;
        const uint32_t token = insn[0];
        const uint32_t length = (token >> 24) & 0x7fu;
        const uint32_t opcode = token & 0x7ffu;
        /* Opcode-specific controls are checked here and, where required,
         * matched against the supported value in the declaration. */
        uint32_t allowed_controls = 0;
        if (opcode == 0x62 || opcode == 0x64)
            allowed_controls = 0x7800u;
        else if (opcode == 0x6a)
            allowed_controls = 0x0800u;
        else if (opcode == 0x36) /* mov_sat */
            allowed_controls = 0x2000u;
        else if (opcode == 0x1f || opcode == 0x0d) /* zero/nonzero test */
            allowed_controls = 0x40000u;
        else if (opcode == 0x58) /* dcl_resource dimension */
            allowed_controls = 0xf800u;
        else if (opcode == 0x45 || opcode == 0x48 || opcode == 0x49) /* sample extension chain */
            allowed_controls = 0x80000000u;
        if (token & (0x80fff800u & ~allowed_controls))
            return false;
        switch (opcode) {
        case 0x00: /* add */
        case 0x01: /* and */
        case 0x0e: /* div */
        case 0x12: /* else */
        case 0x15: /* endif */
        case 0x19: /* exp */
        case 0x1c: /* ftou */
        case 0x1f: /* if */
        case 0x20: /* ieq */
        case 0x26: /* imul */
        case 0x27: /* ine */
        case 0x29: /* ishl */
        case 0x2b: /* itof */
        case 0x2f: /* log */
        case 0x37: /* movc */
        case 0x40: /* round_ne */
        case 0x4b: /* sqrt */
        case 0x4d: /* sincos */
        case 0x4e: /* udiv */
        case 0x0f: /* dp2 */
        case 0x10: /* dp3 */
        case 0x11: /* dp4 */
        case 0x32: /* mad */
        case 0x33: /* min */
        case 0x34: /* max */
        case 0x36: /* mov */
        case 0x38: /* mul */
        case 0x3e: /* ret */
        case 0x68: /* dcl_temps */
            break;
        case 0x31: /* lt */
            if (length < 7) return false;
            break;
        case 0x0d: /* discard on a scalar temporary in a pixel shader */
            if (in->stage != OSVGPU_SHADER_PIXEL || length != 3 ||
                (insn[1] & ~0x30u) != 0x0010000au)
                return false;
            break;
        case 0x45: /* sample */
        case 0x48: /* sample_l */
        case 0x49: /* sample_d */
            if (!bound_pixel_textures ||
                !sm50_sample_supported(insn, length, opcode))
                return false;
            break;
        case 0x59: /* dcl_constantbuffer cb#[N], immediateIndexed */
            if (!(in->flags & OSVGPU_COMPILE_BOUND_CBUFS) || length != 4 ||
                (insn[1] >> 12) != 0x208u || insn[2] >= 14 ||
                (insn[2] >= 4 && insn[1] != 0x00208e46u) || !insn[3] || insn[3] > 4096)
                return false;
            break;
        case 0x58: /* dcl_resource: Texture2D<float4> */
            if (!bound_pixel_textures || token != 0x04001858u ||
                (insn[1] != 0x00107000u && insn[1] != 0x00107001u) || insn[2] >= 128 || insn[3] != 0x5555u)
                return false;
            break;
        case 0x5a: /* dcl_sampler: default mode */
            if (!bound_pixel_textures || token != 0x0300005au ||
                insn[1] != 0x00106000u || insn[2] >= 16)
                return false;
            break;
        case 0x60: /* dcl_input_sgv: SV_VertexID */
            if (in->stage != OSVGPU_SHADER_VERTEX || length != 4 ||
                !(in->flags & OSVGPU_COMPILE_ZERO_BASED_VERTEX_ID) ||
                ((insn[1] >> 12) & 0xffu) != 1u || insn[3] != 6u)
                return false;
            break;
        case 0x61: /* dcl_input_siv */
        case 0x64: /* dcl_input_ps_siv */
            if (length != 4 || insn[3] == 5u) /* ViewportArrayIndex */
                return false;
            /* fall through */
        case 0x5f: /* dcl_input */
        case 0x62: /* dcl_input_ps */
        case 0x65: /* dcl_output */
        case 0x67: /* dcl_output_siv */
            /* Ordinary v# and o# registers only. In particular, coverage
             * and depth variants use special operand encodings. */
            if (length < 3 ||
                ((in->code[offset + 1] >> 12) & 0xffu) !=
                    ((token & 0x7ffu) >= 0x65 ? 2u : 1u))
                return false;
            break;
        case 0x6a: /* dcl_globalFlags: only refactoringAllowed */
            if (token != 0x0100086au)
                return false;
            break;
        default:
            return false;
        }
        offset += length;
    }
    /* Reflection can retain an unused viewport index in the pixel signature.
     * Its executable declaration remains excluded above. */
    for (uint32_t i = 0; i < in->input_count; ++i)
        if (in->inputs[i].system_value > 1u &&
            !(in->stage == OSVGPU_SHADER_PIXEL && in->inputs[i].system_value == 5u) &&
            !(in->stage == OSVGPU_SHADER_VERTEX &&
              (in->flags & OSVGPU_COMPILE_ZERO_BASED_VERTEX_ID) &&
              in->inputs[i].system_value == 6u))
            return false;
    for (uint32_t i = 0; i < in->output_count; ++i)
        if (in->outputs[i].system_value > 1u &&
            !(in->stage == OSVGPU_SHADER_VERTEX && in->outputs[i].system_value == 5u))
            return false;
    return true;
}

/* SM89's pixel header has 32 generic input vectors. */
enum { OSVGPU_PS_GENERIC_INPUTS = 32 };

struct pixel_interpolation {
    uint8_t centroid[OSVGPU_PS_GENERIC_INPUTS];
    uint8_t other[OSVGPU_PS_GENERIC_INPUTS];
    bool has_centroid;
};

/* Capture qualifiers before vkd3d drops the combined mode and can omit
 * Sample on built-ins. The draw ABI cannot request sample-frequency shading. */
static const char *read_pixel_interpolation(const struct osvgpu_compile_request *in,
    struct pixel_interpolation *modes)
{
    for (uint32_t offset = 2; offset < in->dwords;) {
        const uint32_t token = in->code[offset];
        const uint32_t opcode = token & 0x7ffu;
        /* CUSTOMDATA stores the length in the next token. */
        const uint32_t length = opcode == 53u ? in->code[offset + 1] : (token >> 24) & 0x7fu;
        if (opcode >= 0x62u && opcode <= 0x64u) { /* DCL_INPUT_PS[_SGV/_SIV] */
            const uint32_t mode = (token >> 11) & 0xfu;
            if (mode == 6 || mode == 7)
                return "Sample-frequency pixel input interpolation is unsupported";
            if (mode == 5 && opcode != 0x62u)
                return "System-value noperspective centroid interpolation is unsupported";

            if (opcode == 0x62u) {
                /* Four-component mask operand, one immediate v-register index. */
                const uint32_t operand = length == 3 ? in->code[offset + 1] : 0;
                const uint32_t reg = length == 3 ? in->code[offset + 2] : UINT32_MAX;
                const uint32_t mask = (operand >> 4) & 15u;
                if ((operand & ~0xf0u) == 0x101002u && mask && reg < OSVGPU_PS_GENERIC_INPUTS) {
                    if (mode == 5) {
                        modes->centroid[reg] |= mask;
                        modes->has_centroid = true;
                    } else {
                        modes->other[reg] |= mask;
                    }
                } else if (mode == 5) {
                    return "Unsupported noperspective centroid pixel input declaration";
                }
            }
        }
        offset += length;
    }

    for (uint32_t i = 0; i < in->input_count; i++) {
        const struct osvgpu_compiler_signature *sig = &in->inputs[i];
        if (sig->system_value == 10) /* SV_SampleIndex */
            return "Sample-frequency pixel input interpolation is unsupported";
        if (sig->system_value && sig->reg < OSVGPU_PS_GENERIC_INPUTS &&
            (sig->mask & modes->centroid[sig->reg]))
            return "System-value noperspective centroid interpolation is unsupported";
    }
    return NULL;
}

/* vkd3d's generic SPIR-V locations are the original DXBC registers.
 * Restore both qualifiers before NIR lowers the variable to barycentrics.
 * Refuse a declaration if the frontend cannot represent it separately from
 * components with other qualifiers, or if it did not produce a matching input. */
static bool restore_pixel_centroid(nir_shader *nir, const struct pixel_interpolation *modes)
{
    uint8_t remaining[OSVGPU_PS_GENERIC_INPUTS];
    memcpy(remaining, modes->centroid, sizeof(remaining));
    nir_foreach_shader_in_variable(var, nir) {
        const int reg = var->data.location - VARYING_SLOT_VAR0;
        if (reg < 0 || reg >= OSVGPU_PS_GENERIC_INPUTS || !modes->centroid[reg])
            continue;
        if (!glsl_type_is_vector_or_scalar(var->type) ||
            glsl_get_base_type(var->type) != GLSL_TYPE_FLOAT)
            return false;
        const unsigned mask = ((1u << glsl_get_vector_elements(var->type)) - 1u)
                              << var->data.location_frac;
        if (!(mask & modes->centroid[reg]))
            continue;
        if (mask & modes->other[reg])
            return false;
        var->data.interpolation = INTERP_MODE_NOPERSPECTIVE;
        var->data.centroid = true;
        remaining[reg] &= ~mask;
    }
    for (unsigned reg = 0; reg < OSVGPU_PS_GENERIC_INPUTS; reg++) {
        if (remaining[reg])
            return false;
    }
    return true;
}

/* Match the resource-free FXC triangle passthrough instructions, including
 * operand encodings and declaration controls. The SM5 profile has exactly
 * one rasterization stream (m0). The ABI signature describes register masks
 * only, so the token stream must establish the output stream assignment.
 * Token framing has already been validated by osvgpu_shader_validate(). */
static bool geometry_passthrough(const struct osvgpu_compile_request *in, bool sm50)
{
    static const uint32_t sm4_declarations[] = {
        0x05000061, 0x002010f2, 3, 0, 1, /* dcl_input_siv v[3][0].xyzw, position */
        0x0100185d,                      /* dcl_inputprimitive triangle */
        0x0100285c,                      /* dcl_outputtopology trianglestrip */
        0x04000067, 0x001020f2, 0, 1,    /* dcl_output_siv o0.xyzw, position */
        0x0200005e, 3,                   /* dcl_maxout 3 */
    };
    static const uint32_t sm5_declarations[] = {
        0x0100086a,                      /* dcl_globalFlags refactoringAllowed */
        0x05000061, 0x002010f2, 3, 0, 1, /* dcl_input_siv v[3][0].xyzw, position */
        0x0100185d,                      /* dcl_inputprimitive triangle */
        0x0300008f, 0x00110000, 0,       /* dcl_stream m0 */
        0x0100285c,                      /* dcl_outputtopology trianglestrip */
        0x04000067, 0x001020f2, 0, 1,    /* dcl_output_siv o0.xyzw, position */
        0x0200005e, 3,                   /* dcl_maxout 3 */
    };
    static const uint32_t move[] = {
        0x06000036, 0x001020f2, 0, 0x00201e46, /* mov o0.xyzw, v[vertex][0].xyzw */
    };
    static const uint32_t emit_stream[] = {0x03000075, 0x00110000, 0};
    static const uint32_t cut_stream[] = {0x03000076, 0x00110000, 0};
    const uint32_t *declarations = sm50 ? sm5_declarations : sm4_declarations;
    const size_t decl_bytes = sm50 ? sizeof(sm5_declarations) : sizeof(sm4_declarations);
    const uint32_t stream_dwords = sm50 ? 3 : 1;
    const uint32_t body = 2 + decl_bytes / sizeof(*declarations);
    const uint32_t stride = 6 + stream_dwords;
    const uint32_t cut = body + 3 * stride;
    if ((!sm50 && (in->code[0] & 0xffffu) != 0x40) ||
        (in->dwords != cut + 1 && in->dwords != cut + stream_dwords + 1) ||
        in->input_count != 1 || in->output_count != 1 ||
        in->inputs[0].system_value != 1 || in->outputs[0].system_value != 1 ||
        in->inputs[0].reg != 0 || in->outputs[0].reg != 0 ||
        in->inputs[0].mask != 15 || in->outputs[0].mask != 15 ||
        memcmp(in->code + 2, declarations, decl_bytes))
        return false;

    for (uint32_t i = 0; i < 3; ++i) {
        const uint32_t *instruction = in->code + body + i * stride;
        if (memcmp(instruction, move, sizeof(move)) ||
            (sm50 ? instruction[4] != i : instruction[4] >= 3) ||
            instruction[5] != 0 ||
            (sm50 ? memcmp(instruction + 6, emit_stream, sizeof(emit_stream))
                  : instruction[6] != 0x01000013)) /* emit */
            return false;
    }
    if (in->dwords != cut + 1 &&
        (sm50 ? memcmp(in->code + cut, cut_stream, sizeof(cut_stream))
              : in->code[cut] != 0x01000009)) /* cut */
        return false;
    return in->code[in->dwords - 1] == 0x0100003e; /* ret */
}

/* The FL11 viewport GS is the position-only triangle pass-through with
 * one immediate viewport index per output vertex. Check the original
 * instruction stream after removing only that declaration and those moves. */
static bool geometry_viewport_passthrough(const struct osvgpu_compile_request *in,
    bool sm50)
{
    if (!sm50 || in->output_count != 2 || in->outputs[0].system_value != 1 ||
        in->outputs[1].system_value != 5 || in->outputs[1].reg != 1 ||
        in->outputs[1].mask != 1 || in->dwords > 80)
        return false;
    uint32_t code[80] = {in->code[0]};
    uint32_t used = 2, writes = 0, emits = 0;
    bool declared = false, pending = false;
    for (uint32_t at = 2; at < in->dwords;) {
        const uint32_t *insn = in->code + at;
        const uint32_t length = (insn[0] >> 24) & 127u;
        if (!length || length > in->dwords - at)
            return false;
        if (insn[0] == 0x04000067u && insn[1] == 0x00102012u &&
            insn[2] == 1 && insn[3] == 5) {
            if (declared || writes) return false;
            declared = true;
        } else if (insn[0] == 0x05000036u && insn[1] == 0x00102012u &&
            insn[2] == 1 && insn[3] == 0x00004001u && insn[4] < 16) {
            if (!declared || pending) return false;
            pending = true;
            ++writes;
        } else {
            if (insn[0] == 0x03000075u) {
                if (!pending) return false;
                pending = false;
                ++emits;
            }
            memcpy(code + used, insn, length * sizeof(*code));
            used += length;
        }
        at += length;
    }
    if (!declared || pending || writes != 3 || emits != 3)
        return false;
    code[1] = used;
    struct osvgpu_compile_request base = *in;
    base.code = code;
    base.dwords = used;
    base.output_count = 1;
    return geometry_passthrough(&base, sm50);
}

/* This GS profile is limited to the verified InstancingFX11 GSQuadmain
 * instruction stream. The digest covers operand encodings and control flow,
 * including the three-vertex strip and the immediate CB0[9] declaration.
 * Feed the original tokens to vkd3d and NAK for normal compilation. */
static bool geometry_leaf_lighting(const struct osvgpu_compile_request *in)
{
    static const blake3_hash tokens = {
        0xbc, 0xc8, 0x1c, 0x77, 0xe7, 0x56, 0xdb, 0x04,
        0x9b, 0x5f, 0x77, 0xd2, 0xdf, 0x1b, 0x10, 0x84,
        0x85, 0x5c, 0x21, 0x17, 0xe1, 0x91, 0x77, 0x19,
        0xaf, 0xc4, 0xb1, 0x8b, 0x2c, 0xef, 0x62, 0x5d,
    };
    if (!(in->flags & OSVGPU_COMPILE_BOUND_CBUFS) ||
        in->dwords != 259 || in->input_count != 3 || in->output_count != 3)
        return false;
    for (uint32_t reg = 0; reg < 3; ++reg) {
        const uint32_t system_value = reg == 0; /* SV_Position */
        const uint32_t mask = reg == 1 ? 7 : 15; /* TEXCOORD.xyz, COLOR.xyzw */
        const struct osvgpu_compiler_signature *input = &in->inputs[reg];
        const struct osvgpu_compiler_signature *output = &in->outputs[reg];
        if (input->reg != reg || input->system_value != system_value || input->mask != mask ||
            output->reg != reg || output->system_value != system_value || output->mask != mask)
            return false;
    }
    blake3_hash digest;
    _mesa_blake3_compute(in->code, in->dwords * sizeof(*in->code), digest);
    return memcmp(digest, tokens, sizeof(tokens)) == 0;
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

#include "osvgpu_compute_lower.inc"
#include "osvgpu_tessellation.h"

static bool tessellation_nir_io(const nir_shader *nir, bool hull,
    const struct osvgpu_tessellation_pair *pair)
{
    unsigned inputs = 0, outputs = 0, patch_slots = 0;
    nir_foreach_variable_with_modes(var, nir, nir_var_shader_in | nir_var_shader_out) {
        const bool input = var->data.mode == nir_var_shader_in;
        const glsl_type *type = var->type;
        if (var->data.location_frac) return false;
        if (var->data.patch) {
            if (!hull || input || !var->data.compact) return false;
            const bool outer = var->data.location == VARYING_SLOT_TESS_LEVEL_OUTER;
            if ((!outer && var->data.location != VARYING_SLOT_TESS_LEVEL_INNER) ||
                glsl_array_size(type) != (outer ? 4 : 2) ||
                glsl_get_array_element(type) != glsl_float_type() ||
                (patch_slots & (outer ? 1 : 2)))
                return false;
            patch_slots |= outer ? 1 : 2;
            continue;
        }
        if (var->data.location != (input || hull ? VARYING_SLOT_VAR0 : VARYING_SLOT_POS))
            return false;
        if (input || hull) {
            if (glsl_array_size(type) != (hull && input ? pair->input_control_points :
                pair->output_control_points)) return false;
            type = glsl_get_array_element(type);
        }
        if (type != glsl_vec4_type()) return false;
        if (input) ++inputs;
        else ++outputs;
    }
    return inputs == 1 && outputs == 1 && patch_slots == (hull ? (pair->inner_factor_count ? 3 : 1) : 0);
}

static bool tessellation_guard_patch_stores(nir_shader *nir, unsigned factor_count)
{
    nir_function_impl *impl = nir_shader_get_entrypoint(nir);
    nir_instr *stores[6];
    unsigned count = 0;
    nir_foreach_block(block, impl) {
        nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic) continue;
            nir_intrinsic_instr *intrin = nir_instr_as_intrinsic(instr);
            if (intrin->intrinsic != nir_intrinsic_store_deref) continue;
            const nir_variable *var = nir_intrinsic_get_var(intrin, 0);
            if (!var || var->data.mode != nir_var_shader_out || !var->data.patch) continue;
            if (count == ARRAY_SIZE(stores)) return false;
            stores[count++] = instr;
        }
    }
    if (count != factor_count) return false;

    /* vkd3d inlines the constant fork phases into every control invocation.
     * Per-patch slots have one writer. The per-vertex copy stays unconditional. */
    nir_builder b = nir_builder_create(impl);
    b.cursor = nir_before_instr(stores[0]);
    nir_def *first = nir_ieq_imm(&b, nir_load_invocation_id(&b), 0);
    for (unsigned i = 0; i < count; ++i) {
        b.cursor = nir_before_instr(stores[i]);
        nir_if *branch = nir_push_if(&b, first);
        nir_instr_move(b.cursor, stores[i]);
        nir_pop_if(&b, branch);
    }
    nir_metadata_invalidate(nir);
    nir_validate_shader(nir, "tessellation patch writers");
    return true;
}

static bool osvgpu_lower_spirv_draw_ids(nir_builder *b, nir_intrinsic_instr *load, void *data)
{
    const struct osvgpu_spirv_resources *resources = data;
    const bool vertex = load->intrinsic == nir_intrinsic_load_vertex_id;
    uint32_t offset;
    switch (load->intrinsic) {
    case nir_intrinsic_load_vertex_id:
        if (!(resources->draw_ids & OSVGPU_SPIRV_VERTEX_INDEX)) return false;
        offset = 0;
        break;
    case nir_intrinsic_load_first_vertex: offset = 0; break;
    case nir_intrinsic_load_base_instance: offset = 4; break;
    case nir_intrinsic_load_draw_id: offset = 8; break;
    default: return false;
    }

    b->cursor = nir_before_instr(&load->instr);
    nir_def *value = nir_ldc_nv(b, 1, 32, nir_imm_int(b, OSVGPU_SPIRV_DRAW_CBUF),
        nir_imm_int(b, offset), .align_mul = 4, .align_offset = 0);
    if (vertex)
        value = nir_iadd(b, nir_load_vertex_id(b), value);
    nir_def_rewrite_uses(&load->def, value);
    return true;
}

#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
static bool osvgpu_lower_subpass_data(nir_builder *b, nir_intrinsic_instr *load, void *data)
{
    (void)data;
    if (load->intrinsic != nir_intrinsic_image_deref_load ||
        nir_intrinsic_image_dim(load) != GLSL_SAMPLER_DIM_SUBPASS)
        return false;
    b->cursor = nir_before_instr(&load->instr);
    nir_def *pixel = nir_image_deref_input_attachment_load(b, load->def.num_components,
        load->def.bit_size, load->src[0].ssa, load->src[1].ssa, load->src[2].ssa,
        nir_imm_int(b, 0), .image_dim = GLSL_SAMPLER_DIM_SUBPASS,
        .image_array = nir_intrinsic_image_array(load), .access = nir_intrinsic_access(load),
        .dest_type = nir_intrinsic_dest_type(load), .base = 0, .range = 1);
    nir_def_replace(&load->def, pixel);
    return true;
}
#endif

static void compute_shared_type_info(const struct glsl_type *type,
    unsigned *size, unsigned *alignment)
{
    const unsigned component_bytes = glsl_get_bit_size(type) / 8;
    *size = component_bytes * glsl_get_vector_elements(type);
    *alignment = component_bytes;
}
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
/* Private flags used only by the validated SPIR-V graphics request. */
#define OSVGPU_COMPILE_VIEW_SHIFT 24u
static bool osvgpu_specialize_view_index(nir_builder *b, nir_intrinsic_instr *load, void *data)
{
    if (load->intrinsic != nir_intrinsic_load_view_index) return false;
    b->cursor = nir_before_instr(&load->instr);
    nir_def_replace(&load->def, nir_imm_int(b, *(const uint32_t *)data));
    return true;
}
#endif

static int compile_native(const uint32_t *words, size_t word_count, const char *entry,
    uint32_t stage, uint32_t flags, bool leaf, const struct pixel_interpolation *pixel_modes,
    struct osvgpu_compiled_program *out, uint32_t *array_mask, uint32_t *cube_mask, uint32_t *texture_1d_mask,
    const char **lowering_error, struct osvgpu_spirv_compute *compute, bool physical_store,
    const struct osvgpu_spirv_resources *resources,
    struct osvgpu_spirv_sampled_resources *sampled,
    const struct osvgpu_spirv_compute_profile *profile,
    const struct osvgpu_tessellation_pair *tessellation)
{
    const bool image_compute = profile && profile->abi == OSVGPU_SPIRV_COMPUTE_IMAGE_PROFILE_ABI;
    const bool general_compute = image_compute || (profile &&
        profile->abi == OSVGPU_SPIRV_COMPUTE_GENERAL_PROFILE_ABI);
    const bool geometry = stage == OSVGPU_SHADER_GEOMETRY;
    const bool hull = stage == OSVGPU_TESS_HULL;
    const bool domain = stage == OSVGPU_TESS_DOMAIN;
    nir_shader *nir = NULL;
    struct nak_shader_bin *binary = NULL;
    int status;
    const struct nv_device_info dev = {.sm = 89, .max_warps_per_mp = 48,
        .cls_eng3d = 0xc997, .cls_compute = 0xc9c0};
    struct nak_compiler *nak = nak_compiler_create(&dev);
    if (!nak) return OSVGPU_COMPILE_NOMEM;
    glsl_type_singleton_init_or_ref();
    const struct spirv_to_nir_options options = {
        .environment = NIR_SPIRV_VULKAN,
        .ubo_addr_format = nir_address_format_32bit_index_offset,
        .ssbo_addr_format = nir_address_format_32bit_index_offset,
        .phys_ssbo_addr_format = nir_address_format_64bit_global,
        .shared_addr_format = nir_address_format_32bit_offset,
    };
    nir_shader_compiler_options singleton_options = *nak_nir_options(nak);
    singleton_options.lower_device_index_to_zero = true;
    nir = spirv_to_nir(words, word_count, NULL,
        compute ? MESA_SHADER_COMPUTE : geometry ? MESA_SHADER_GEOMETRY :
        hull ? MESA_SHADER_TESS_CTRL : domain ? MESA_SHADER_TESS_EVAL :
        stage == OSVGPU_SHADER_VERTEX ? MESA_SHADER_VERTEX : MESA_SHADER_FRAGMENT,
        entry, &options, &singleton_options);
    if (!nir) { status = OSVGPU_COMPILE_FAILED; goto native_done; }
    unsigned tess_spacing = TESS_SPACING_UNSPECIFIED, nak_spacing = 0, nak_domain = 0;
    if (hull || domain) {
        if (!tessellation) goto native_done;
        const unsigned primitive[] = {TESS_PRIMITIVE_UNSPECIFIED, TESS_PRIMITIVE_ISOLINES,
            TESS_PRIMITIVE_TRIANGLES, TESS_PRIMITIVE_QUADS};
        const unsigned spacing[] = {TESS_SPACING_UNSPECIFIED, TESS_SPACING_EQUAL,
            TESS_SPACING_UNSPECIFIED, TESS_SPACING_FRACTIONAL_ODD, TESS_SPACING_FRACTIONAL_EVEN};
        const unsigned backend_spacing[] = {0, NAK_TS_SPACING_INTEGER, 0,
            NAK_TS_SPACING_FRACT_ODD, NAK_TS_SPACING_FRACT_EVEN};
        tess_spacing = spacing[tessellation->partitioning];
        nak_spacing = backend_spacing[tessellation->partitioning];
        nak_domain = tessellation->tessellator_domain - 1;
        if (!tessellation_nir_io(nir, hull, tessellation) ||
            nir->info.tess._primitive_mode != primitive[tessellation->tessellator_domain] ||
            nir->info.tess.point_mode || nir->info.tess.ccw ||
            (hull && (nir->info.tess.tcs_vertices_out != tessellation->output_control_points ||
                      nir->info.tess.spacing != tess_spacing)) ||
            (domain && nir->info.tess.spacing != tess_spacing &&
                       nir->info.tess.spacing != TESS_SPACING_UNSPECIFIED)) {
            *lowering_error = "Unexpected NIR tessellation linkage or execution modes";
            status = OSVGPU_COMPILE_UNSUPPORTED; goto native_done;
        }
        if (domain) {
            nir->info.tess.spacing = tess_spacing;
            nir->info.tess.tcs_vertices_out = tessellation->output_control_points;
        }
    }
    if (pixel_modes && pixel_modes->has_centroid && !restore_pixel_centroid(nir, pixel_modes)) {
        *lowering_error = "Could not map noperspective centroid to a generic pixel input";
        status = OSVGPU_COMPILE_UNSUPPORTED; goto native_done;
    }
    /* vkd3d can emit SPIR-V helpers such as discard. NAK requires the
     * entrypoint body to contain their lowered instructions, not calls. */
    nir_lower_variable_initializers(nir, nir_var_function_temp);
    nir_lower_returns(nir);
    nir_inline_functions(nir);
    nir_remove_non_cmat_call_entrypoints(nir);
    nir_lower_variable_initializers(nir, ~0);
    if (hull && !tessellation_guard_patch_stores(nir,
            tessellation->outer_factor_count + tessellation->inner_factor_count)) {
        *lowering_error = "Unexpected hull patch stores";
        status = OSVGPU_COMPILE_UNSUPPORTED; goto native_done;
    }
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    if (sampled && stage == OSVGPU_SHADER_PIXEL) {
        const nir_input_attachment_options input_options = {0};
        nir_shader_intrinsics_pass(nir, osvgpu_lower_subpass_data,
            nir_metadata_control_flow, NULL);
        nir_lower_input_attachments(nir, &input_options);
    }
#endif
    /* Resource descriptors need real driver lowering, not a zero binding. */
    nir_foreach_variable_with_modes(var, nir,
        nir_var_uniform | nir_var_mem_ubo | nir_var_mem_ssbo | nir_var_image) {
        if(compute && var->data.mode==nir_var_mem_ssbo)continue;
        if(image_compute && var->data.mode==nir_var_image)continue;
        if(var->data.mode==nir_var_mem_ubo && (resources || (flags&OSVGPU_COMPILE_BOUND_CBUFS)))continue;
        if(var->data.mode==nir_var_uniform && (sampled || (flags&OSVGPU_COMPILE_BOUND_TEXTURES)))continue;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
        if (sampled && var->data.mode == nir_var_image &&
            glsl_get_sampler_dim(var->type) == GLSL_SAMPLER_DIM_SUBPASS) continue;
#endif
        status = OSVGPU_COMPILE_UNSUPPORTED; goto native_done;
    }
    nak_preprocess_nir(nir, nak);
    if (general_compute) {
        nir_lower_vars_to_explicit_types(nir, nir_var_mem_shared, compute_shared_type_info);
        nir_lower_explicit_io(nir, nir_var_mem_shared, nir_address_format_32bit_offset);
    }
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
    uint32_t view = flags >> OSVGPU_COMPILE_VIEW_SHIFT;
    if (view) {
        --view;
        nir_shader_intrinsics_pass(nir, osvgpu_specialize_view_index,
            nir_metadata_control_flow, &view);
        nir_opt_dce(nir);
    }
#endif
    uint32_t cb_mask=0;
    if (compute) {
        const bool lowered = physical_store ?
            lower_physical_store_shader(nir) : profile ?
            osvgpu_lower_profile_storage(nir, profile) : osvgpu_lower_compute_storage(nir, compute);
        if (!lowered) {
            *lowering_error = "Could not lower the validated compute storage store";
            status = OSVGPU_COMPILE_UNSUPPORTED; goto native_done;
        }
        if (!profile || profile->storage_count || profile->reads_num_workgroups ||
            profile->abi == OSVGPU_SPIRV_COMPUTE_TILED_PROFILE_ABI)
            cb_mask = 1u << compute->address_cb;
    }
    if (resources || (flags & OSVGPU_COMPILE_BOUND_CBUFS)) {
        uint32_t uniform_mask;
        if (!osvgpu_lower_ubos(nir, &uniform_mask, resources)) {
            status = OSVGPU_COMPILE_UNSUPPORTED; goto native_done;
        }
        cb_mask |= uniform_mask;
    }
    if (resources && resources->draw_ids) {
        nir_shader_intrinsics_pass(nir, osvgpu_lower_spirv_draw_ids, nir_metadata_control_flow,
            (void *)resources);
        nir_opt_dce(nir);
        cb_mask |= 1u << (OSVGPU_SPIRV_DRAW_CBUF);
    }
    struct osvgpu_texture_usage textures={0};
    if ((sampled || (flags & OSVGPU_COMPILE_BOUND_TEXTURES)) &&
        !osvgpu_lower_textures(nir, &textures, flags, sampled)) {
        *lowering_error = "Could not map texture and sampler slots";
        status=OSVGPU_COMPILE_UNSUPPORTED;goto native_done;
    }
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    if (sampled && stage == OSVGPU_SHADER_PIXEL) nir_opt_dce(nir);
#endif
    if(stage==OSVGPU_SHADER_VERTEX && (flags&OSVGPU_COMPILE_ZERO_BASED_VERTEX_ID)){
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
    if ((stage == OSVGPU_SHADER_PIXEL && nir->info.fs.uses_sample_shading) ||
        BITSET_TEST(nir->info.system_values_read, SYSTEM_VALUE_SAMPLE_ID) ||
        BITSET_TEST(nir->info.system_values_read, SYSTEM_VALUE_SAMPLE_POS) ||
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
    /* SM89 SPH encodes shader type, patch slot count and hull threads. */
    if ((hull || domain) &&
        (binary->info.stage != (hull ? MESA_SHADER_TESS_CTRL : MESA_SHADER_TESS_EVAL) ||
         binary->info.sm != 89 || binary->info.slm_size || binary->info.crs_size ||
         binary->info.ts.spacing != nak_spacing ||
         binary->info.ts.point_mode || binary->info.ts.ccw ||
         (domain && binary->info.ts.domain != nak_domain) ||
         ((binary->info.hdr[0] >> 10) & 15) != (hull ? 2 : 3) ||
         (hull && ((binary->info.hdr[1] >> 24) != 6 ||
                   (binary->info.hdr[2] >> 24) != tessellation->output_control_points)))) {
        *lowering_error = "Unexpected native tessellation metadata";
        status = OSVGPU_COMPILE_UNSUPPORTED; goto native_done;
    }
    if (leaf && (cb_mask != 1 || binary->info.slm_size || textures.samplers ||
                 memcmp(textures.resources, (const uint32_t[4]){0}, sizeof(textures.resources)))) {
        *lowering_error = "Leaf geometry shader requires CB0 with no textures or local memory";
        status = OSVGPU_COMPILE_UNSUPPORTED;
        goto native_done;
    }
    if (compute) {
        const struct nak_shader_info *info = &binary->info;
        if (info->stage != MESA_SHADER_COMPUTE || info->sm != 89 ||
            info->cs.local_size[0] != (profile ? compute->local_size[0] : 1) ||
            info->cs.local_size[1] != (profile ? compute->local_size[1] : 1) ||
            info->cs.local_size[2] != (profile ? compute->local_size[2] : 1) ||
            info->crs_size || info->slm_size ||
            (!general_compute && (info->cs.smem_size || info->num_control_barriers)) ||
            (general_compute && (info->cs.smem_size > 48u * 1024u || info->num_control_barriers > 16 ||
                                 binary->code_size > 2048u || cb_mask & ~1u))) {
            *lowering_error = "Native compute metadata is outside the supported dispatch profile";
            status = OSVGPU_COMPILE_UNSUPPORTED; goto native_done;
        }
        for (unsigned i = 0; i < 3; ++i)
            compute->local_size[i] = info->cs.local_size[i];
        compute->shared_bytes = info->cs.smem_size;
        compute->call_stack_bytes_per_warp = info->crs_size;
        compute->control_barriers = info->num_control_barriers;
    }
    out->code = malloc(binary->code_size);
    if (!out->code) { status = OSVGPU_COMPILE_NOMEM; goto native_done; }
    memcpy(out->code, binary->code, binary->code_size);
    if (!compute) memcpy(out->sph, binary->info.hdr, sizeof(out->sph));
    out->stage = stage; out->sm = 89; out->code_bytes = binary->code_size;
    out->gprs = binary->info.num_gprs; out->local_bytes = binary->info.slm_size; out->cb_mask=cb_mask;
    memcpy(out->srv_mask,textures.resources,sizeof(out->srv_mask));
    out->sampler_mask=textures.samplers;
    memcpy(out->buffer_mask,textures.buffers,sizeof(out->buffer_mask));
    if (array_mask) memcpy(array_mask, textures.arrays, sizeof(textures.arrays));
    if (cube_mask) memcpy(cube_mask, textures.cubes, sizeof(textures.cubes));
    if (texture_1d_mask) memcpy(texture_1d_mask, textures.textures_1d, sizeof(textures.textures_1d));
    status = 0;
native_done:
    if (binary) nak_shader_bin_destroy(binary);
    if (nir) ralloc_free(nir);
    glsl_type_singleton_decref();
    nak_compiler_destroy(nak);
    return status;
}

#include "osvgpu_tessellation.inc"
#include "osvgpu_spirv.inc"
#include "osvgpu_spirv_compute.inc"
#include "osvgpu_d3d11_compute.inc"

static int osvgpu_compile(const struct osvgpu_compile_request *in,
    struct osvgpu_compiled_program *out, char *error, uint32_t error_bytes, uint32_t *array_mask, uint32_t *cube_mask,
    uint32_t *texture_1d_mask)
{
    uint32_t stage, count;
    if (!in || !out || in->size != sizeof(*in) || in->abi != OSVGPU_COMPILER_ABI ||
        out->size != sizeof(*out) || out->abi != OSVGPU_COMPILER_ABI ||
        out->code != NULL || (in->flags & ~(OSVGPU_COMPILE_BOUND_CBUFS|OSVGPU_COMPILE_BOUND_TEXTURES|OSVGPU_COMPILE_ZERO_BASED_VERTEX_ID|OSVGPU_COMPILE_BUFFER_LOADS|OSVGPU_COMPILE_ARRAY_SAMPLE|OSVGPU_COMPILE_CUBE_SAMPLE|OSVGPU_COMPILE_SCENE_PAIRS|OSVGPU_COMPILE_NULL_MULTISAMPLE|OSVGPU_COMPILE_NULL_VOLUME|OSVGPU_COMPILE_ZERO_1D|OSVGPU_COMPILE_SAMPLE_1D)) ||
        ((in->flags & OSVGPU_COMPILE_SAMPLE_1D) &&
         (!texture_1d_mask || in->stage != OSVGPU_SHADER_PIXEL ||
          !(in->flags & OSVGPU_COMPILE_BOUND_TEXTURES) ||
          (in->flags & (OSVGPU_COMPILE_ZERO_1D | OSVGPU_COMPILE_ARRAY_SAMPLE)))) ||
        ((in->flags & OSVGPU_COMPILE_CUBE_SAMPLE) &&
         (!cube_mask || !(in->flags & OSVGPU_COMPILE_BOUND_TEXTURES) ||
          (in->flags & OSVGPU_COMPILE_ARRAY_SAMPLE))) ||
        ((in->flags & OSVGPU_COMPILE_SCENE_PAIRS) &&
         (!array_mask || !(in->flags & OSVGPU_COMPILE_ARRAY_SAMPLE))) ||
        ((in->flags&OSVGPU_COMPILE_ARRAY_SAMPLE) && !(in->flags&OSVGPU_COMPILE_BOUND_TEXTURES)) || in->sm != 89 ||
        in->input_count > 128 || in->output_count > 128 ||
        (in->input_count && !in->inputs) || (in->output_count && !in->outputs) ||
        osvgpu_shader_validate(in->code, in->dwords, &stage, &count) ||
        count != in->dwords || stage != in->stage)
        return fail(error, error_bytes, OSVGPU_COMPILE_INVALID, "Invalid compiler request or output ownership");
    memset(out, 0, sizeof(*out)); out->size = sizeof(*out); out->abi = OSVGPU_COMPILER_ABI;
    const bool sm50 = (in->code[0] & 0xffffu) == 0x50u;
    const bool geometry = stage == OSVGPU_SHADER_GEOMETRY;
    if (sm50 && !geometry && !sm50_supported(in))
        return fail(error, error_bytes, OSVGPU_COMPILE_UNSUPPORTED,
            "Shader is outside the supported SM5.0 vertex/pixel subset");
    struct pixel_interpolation pixel_modes = {0};
    if (stage == OSVGPU_SHADER_PIXEL) {
        const char *reason = read_pixel_interpolation(in, &pixel_modes);
        if (reason)
            return fail(error, error_bytes, OSVGPU_COMPILE_UNSUPPORTED, reason);
    }
    const bool leaf = geometry && !sm50 && geometry_leaf_lighting(in);
    if (geometry && !leaf && !geometry_passthrough(in, sm50) &&
        !geometry_viewport_passthrough(in, sm50))
        return fail(error, error_bytes, OSVGPU_COMPILE_UNSUPPORTED,
            "Geometry shader is outside the supported triangle profiles");
    struct vkd3d_shader_code input_sig = {0}, output_sig = {0}, dxbc = {0}, spirv = {0};
    char *messages = NULL;
    const char *lowering_error = NULL;
    int dxbc_owned = 0, spirv_owned = 0;
    int status = signature_blob(in->inputs, in->input_count, stage, 0, &input_sig);
    if (status) goto done;
    status = signature_blob(in->outputs, in->output_count, stage, 1, &output_sig);
    if (status) goto done;
    const struct vkd3d_shader_dxbc_section_desc sections[] = {
        {sm50 ? 0x58454853u : 0x52444853u, {in->code, count * 4u}}, /* SHEX / SHDR */
        {0x4e475349u, input_sig}, {0x4e47534fu, output_sig},
    };
    status = vkd3d_shader_serialize_dxbc(3, sections, &dxbc, &messages);
    if (status < 0) { status = OSVGPU_COMPILE_FAILED; goto done; }
    dxbc_owned = 1;
    vkd3d_shader_free_messages(messages); messages = NULL;
    struct vkd3d_shader_resource_binding cb_bindings[158]={0};
    for(uint32_t i=0;i<(leaf ? 1u : 14u);i++){
        cb_bindings[i].type=VKD3D_SHADER_DESCRIPTOR_TYPE_CBV;
        cb_bindings[i].register_index=i;
        cb_bindings[i].shader_visibility=leaf ? VKD3D_SHADER_VISIBILITY_GEOMETRY :
            stage==1?VKD3D_SHADER_VISIBILITY_VERTEX:VKD3D_SHADER_VISIBILITY_PIXEL;
        cb_bindings[i].flags=VKD3D_SHADER_BINDING_FLAG_BUFFER;
        cb_bindings[i].binding=(struct vkd3d_shader_descriptor_binding){0,i,1};
    }
    if(!geometry && (in->flags&OSVGPU_COMPILE_BOUND_TEXTURES))for(uint32_t i=0;i<144;i++){
        uint32_t n=14+i,slot=i<128?i:i-128;
        cb_bindings[n].type=i<128?VKD3D_SHADER_DESCRIPTOR_TYPE_SRV:VKD3D_SHADER_DESCRIPTOR_TYPE_SAMPLER;
        cb_bindings[n].register_index=slot;
        cb_bindings[n].shader_visibility=stage==1?VKD3D_SHADER_VISIBILITY_VERTEX:VKD3D_SHADER_VISIBILITY_PIXEL;
        cb_bindings[n].flags=VKD3D_SHADER_BINDING_FLAG_IMAGE;
        if(i<128 && (in->flags&OSVGPU_COMPILE_BUFFER_LOADS))
            cb_bindings[n].flags|=VKD3D_SHADER_BINDING_FLAG_BUFFER;
        cb_bindings[n].binding=(struct vkd3d_shader_descriptor_binding){i<128?1:2,slot,1};
    }
    bool viewport_output = false;
    for (uint32_t i = 0; i < in->output_count; ++i)
        viewport_output |= in->outputs[i].system_value == 5u;
    static const enum vkd3d_shader_spirv_extension viewport_extension =
        VKD3D_SHADER_SPIRV_EXTENSION_EXT_VIEWPORT_INDEX_LAYER;
    const struct vkd3d_shader_spirv_target_info target_info = {
        .type = VKD3D_SHADER_STRUCTURE_TYPE_SPIRV_TARGET_INFO,
        .environment = VKD3D_SHADER_SPIRV_ENVIRONMENT_VULKAN_1_0,
        .extensions = &viewport_extension,
        .extension_count = 1,
    };
    const struct vkd3d_shader_interface_info cb_interface={
        .type=VKD3D_SHADER_STRUCTURE_TYPE_INTERFACE_INFO,
        .next=viewport_output ? &target_info : NULL,
        .bindings=cb_bindings,.binding_count=leaf ? 1u : (in->flags&OSVGPU_COMPILE_BOUND_TEXTURES)?158:14,
    };
    const struct vkd3d_shader_compile_info info = {
        .type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO, .source = dxbc,
        .next=(leaf || (in->flags && !geometry)) ? (const void *)&cb_interface :
            viewport_output ? (const void *)&target_info : NULL,
        .source_type = VKD3D_SHADER_SOURCE_DXBC_TPF,
        .target_type = VKD3D_SHADER_TARGET_SPIRV_BINARY,
        .log_level = VKD3D_SHADER_LOG_ERROR,
    };
    status = vkd3d_shader_compile(&info, &spirv, &messages);
    if (status < 0) { status = OSVGPU_COMPILE_FAILED; goto done; }
    spirv_owned = 1;
    status = compile_native(spirv.code, spirv.size / 4, "main", stage, in->flags,
        leaf, &pixel_modes, out, array_mask, cube_mask, texture_1d_mask,
        &lowering_error, NULL, false, NULL, NULL, NULL, NULL);
done:
    if (status) fail(error, error_bytes, status, lowering_error ? lowering_error :
        messages ? messages : "Shader lowering unsupported or compilation failed");
    else if (error && error_bytes) error[0] = 0;
    vkd3d_shader_free_messages(messages);
    /* A failed vkd3d compile can free generated SPIR-V without clearing its
     * output pointer. Ownership transfers only on success. */
    if (spirv_owned) vkd3d_shader_free_shader_code(&spirv);
    if (dxbc_owned) vkd3d_shader_free_shader_code(&dxbc);
    free((void *)input_sig.code); free((void *)output_sig.code);
    return status;
}

OSVGPU_COMPILER_API int osvgpu_compiler_compile(const struct osvgpu_compile_request *in,
    struct osvgpu_compiled_program *out, char *error, uint32_t error_bytes)
{
    return osvgpu_compile(in, out, error, error_bytes, NULL, NULL, NULL);
}

OSVGPU_COMPILER_API int osvgpu_compiler_compile_array(const struct osvgpu_compile_request *in,
    struct osvgpu_compiled_program *out, char *error, uint32_t error_bytes, uint32_t array_mask[4])
{
    if (!array_mask || !in || !(in->flags & OSVGPU_COMPILE_ARRAY_SAMPLE))
        return fail(error, error_bytes, OSVGPU_COMPILE_INVALID, "Array opt-in and output mask required");
    return osvgpu_compile(in, out, error, error_bytes, array_mask, NULL, NULL);
}

OSVGPU_COMPILER_API int osvgpu_compiler_compile_1d(const struct osvgpu_compile_request *in,
    struct osvgpu_compiled_program *out, char *error, uint32_t error_bytes, uint32_t texture_1d_mask[4])
{
    if (!texture_1d_mask || !in || !(in->flags & OSVGPU_COMPILE_SAMPLE_1D))
        return fail(error, error_bytes, OSVGPU_COMPILE_INVALID, "Texture1D opt-in and output mask required");
    return osvgpu_compile(in, out, error, error_bytes, NULL, NULL, texture_1d_mask);
}

OSVGPU_COMPILER_API int osvgpu_compiler_compile_cube(const struct osvgpu_compile_request *in,
    struct osvgpu_compiled_program *out, char *error, uint32_t error_bytes, uint32_t cube_mask[4])
{
    if (!cube_mask || !in || !(in->flags & OSVGPU_COMPILE_CUBE_SAMPLE))
        return fail(error, error_bytes, OSVGPU_COMPILE_INVALID, "Cube opt-in and output mask required");
    return osvgpu_compile(in, out, error, error_bytes, NULL, cube_mask, NULL);
}
