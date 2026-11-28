/* MIT. Offline compiler probe; it opens no GPU device and submits no work. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "compiler/glsl_types.h"
#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "compiler/spirv/nir_spirv.h"
#include "nouveau/headers/nv_device_info.h"
#include "nouveau/compiler/nak.h"
#include "util/ralloc.h"

/* These link-time tables are unused by the colour fixtures, which contain
 * neither sample-location queries nor printf. They are NOT a guest runtime
 * constant-buffer ABI; that ABI must be supplied before supporting such ops. */
const struct nak_constant_offset_info nak_const_offsets_base = {0};
const struct nak_constant_offset_info nak_const_offsets_turing_graphics = {0};

/* Offline contract for the trusted RGBA8 resolve shader: PS TIC slot 128,
 * no sampler, and signed source XY delta at byte 0 of PS CB0. */
enum { RESOLVE_TIC = 128, RESOLVE_DELTA_CB = 0 };

struct resolve_lowering {
    unsigned samples;
    unsigned delta_loads;
    bool invalid;
};

static bool lower_resolve_texture(nir_builder *b, nir_tex_instr *tex,
    struct resolve_lowering *state)
{
    int image = nir_tex_instr_src_index(tex, nir_tex_src_texture_deref);
    int coord = nir_tex_instr_src_index(tex, nir_tex_src_coord);
    int sample = nir_tex_instr_src_index(tex, nir_tex_src_ms_index);
    if (tex->op != nir_texop_txf_ms || tex->sampler_dim != GLSL_SAMPLER_DIM_MS ||
        tex->is_array || tex->is_shadow || tex->is_sparse || tex->num_srcs != 3 ||
        image < 0 || coord < 0 || sample < 0 ||
        tex->coord_components != 2 || tex->dest_type != nir_type_float32 ||
        tex->def.num_components != 4 || tex->def.bit_size != 32 ||
        tex->src[coord].src.ssa->bit_size != 32 ||
        tex->src[sample].src.ssa->bit_size != 32 ||
        !nir_src_is_const(tex->src[sample].src))
        return false;

    nir_deref_instr *deref = nir_src_as_deref(tex->src[image].src);
    if (!deref || deref->deref_type != nir_deref_type_var)
        return false;
    const nir_variable *var = nir_deref_instr_get_variable(deref);
    if (var->data.descriptor_set != 0 || var->data.binding != 0)
        return false;

    unsigned index = nir_src_as_uint(tex->src[sample].src);
    if (index >= 4 || (state->samples & (1u << index)))
        return false;

    state->samples |= 1u << index;
    b->cursor = nir_before_instr(&tex->instr);
    nir_tex_instr_remove_src(tex, image);
    nir_tex_instr_add_src(tex, nir_tex_src_texture_handle, nir_imm_int(b, RESOLVE_TIC));
    return true;
}

static bool lower_resolve_instruction(nir_builder *b, nir_instr *instr, void *data)
{
    struct resolve_lowering *state = data;
    if (instr->type == nir_instr_type_tex) {
        bool lowered = lower_resolve_texture(b, nir_instr_as_tex(instr), state);
        state->invalid |= !lowered;
        return lowered;
    }
    if (instr->type != nir_instr_type_intrinsic)
        return false;

    nir_intrinsic_instr *load = nir_instr_as_intrinsic(instr);
    if (load->intrinsic != nir_intrinsic_load_push_constant)
        return false;
    if (load->def.num_components != 2 || load->def.bit_size != 32 ||
        nir_intrinsic_base(load) != 0 || !nir_src_is_const(load->src[0]) ||
        nir_src_as_uint(load->src[0]) != 0) {
        state->invalid = true;
        return false;
    }

    b->cursor = nir_before_instr(instr);
    nir_def *delta = nir_ldc_nv(b, 2, 32, nir_imm_int(b, RESOLVE_DELTA_CB),
        nir_imm_int(b, 0), .align_mul = 8);
    nir_def_rewrite_uses(&load->def, delta);
    nir_instr_remove(instr);
    ++state->delta_loads;
    return true;
}

static bool lower_resolve(nir_shader *nir)
{
    nir_lower_explicit_io(nir, nir_var_mem_push_const, nir_address_format_32bit_offset);
    nir_opt_constant_folding(nir);
    struct resolve_lowering state = {0};
    nir_shader_instructions_pass(nir, lower_resolve_instruction,
        nir_metadata_control_flow, &state);
    if (state.invalid || state.delta_loads != 1 || state.samples != 0xf)
        return false;

    nir_opt_dce(nir);
    nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
    return BITSET_TEST(nir->info.system_values_read, SYSTEM_VALUE_FRAG_COORD) &&
        !nir->info.fs.uses_sample_shading;
}

static int save(const char *path, const void *data, size_t size)
{
    FILE *file = fopen(path, "wb");
    if (!file) return -1;
    int result = fwrite(data, 1, size, file) == size ? 0 : -1;
    if (fclose(file)) result = -1;
    return result;
}

int main(int argc, char **argv)
{
    if (argc != 5 || (strcmp(argv[1], "vs") && strcmp(argv[1], "ps") &&
                      strcmp(argv[1], "resolve"))) {
        fprintf(stderr, "Usage: %s vs|ps|resolve input.spv output.code output.sph\n", argv[0]);
        return 2;
    }
    const bool resolve = !strcmp(argv[1], "resolve");
    FILE *file = fopen(argv[2], "rb");
    if (!file) return 1;
    if (fseek(file, 0, SEEK_END)) { fclose(file); return 1; }
    long size = ftell(file);
    if (size < 20 || size > 1048576 || size % 4 || fseek(file, 0, SEEK_SET)) {
        fclose(file); return 1;
    }
    uint32_t *words = malloc((size_t)size);
    if (!words) { fclose(file); return 1; }
    if (fread(words, 1, (size_t)size, file) != (size_t)size) {
        free(words); fclose(file); return 1;
    }
    fclose(file);
    const mesa_shader_stage stage = !strcmp(argv[1], "vs") ?
        MESA_SHADER_VERTEX : MESA_SHADER_FRAGMENT;
    /* Ada compiler target. This is a compile-only target specification,
     * not a claim that the binary has executed on G04. */
    const struct nv_device_info dev = {.sm = 89, .max_warps_per_mp = 48,
        .cls_eng3d = 0xc997, .cls_compute = 0xc9c0};
    struct nak_compiler *nak = nak_compiler_create(&dev);
    if (!nak) { free(words); return 1; }
    glsl_type_singleton_init_or_ref();
    struct spirv_to_nir_options options = {
        .environment = NIR_SPIRV_VULKAN,
    };
    if (resolve)
        options.push_const_addr_format = nir_address_format_32bit_offset;
    nir_shader *nir = spirv_to_nir(words, (size_t)size / 4, NULL, stage,
        "main", &options, nak_nir_options(nak));
    free(words);
    if (!nir) {
        nak_compiler_destroy(nak); glsl_type_singleton_decref(); return 1;
    }
    nak_preprocess_nir(nir, nak);
    int result = 1;
    if (resolve && !lower_resolve(nir)) {
        fprintf(stderr, "Unexpected RGBA8 4x resolve resource or sample operands\n");
        goto done;
    }
    nak_lower_nir_before_linking(nir, nak);
    nir->info.io_lowered = true;
    const struct nak_fs_key key = {0};
    struct nak_shader_bin *bin = nak_compile_shader(nir, true, nak, 0,
        stage == MESA_SHADER_FRAGMENT ? &key : NULL, false);
    if (bin && bin->code_size && bin->code_size % 16 == 0 &&
        (!resolve || (bin->info.sm == 89 && bin->info.stage == MESA_SHADER_FRAGMENT &&
                      !bin->info.slm_size && !bin->info.crs_size)) &&
        save(argv[3], bin->code, bin->code_size) == 0 &&
        save(argv[4], bin->info.hdr, sizeof(bin->info.hdr)) == 0) {
        printf("{\"scope\":\"offline native compilation only\",\"sm\":89,"
            "\"stage\":\"%s\",\"code_bytes\":%u,\"gprs\":%u,\"sph_bytes\":%zu}\n",
            argv[1], bin->code_size, bin->info.num_gprs, sizeof(bin->info.hdr));
        if (bin->asm_str) fprintf(stderr, "%s\n", bin->asm_str);
        result = 0;
    }
    if (bin) nak_shader_bin_destroy(bin);
done:
    ralloc_free(nir);
    nak_compiler_destroy(nak);
    glsl_type_singleton_decref();
    return result;
}
