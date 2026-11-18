/* MIT. Offline compiler probe; it opens no GPU device and submits no work. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "compiler/glsl_types.h"
#include "compiler/nir/nir.h"
#include "compiler/spirv/nir_spirv.h"
#include "nouveau/headers/nv_device_info.h"
#include "nouveau/compiler/nak.h"
#include "util/ralloc.h"

/* These link-time tables are unused by the colour fixtures, which contain
 * neither sample-location queries nor printf. They are NOT a guest runtime
 * constant-buffer ABI; that ABI must be supplied before supporting such ops. */
const struct nak_constant_offset_info nak_const_offsets_base = {0};
const struct nak_constant_offset_info nak_const_offsets_turing_graphics = {0};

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
    if (argc != 5 || (strcmp(argv[1], "vs") && strcmp(argv[1], "ps"))) {
        fprintf(stderr, "Usage: %s vs|ps input.spv output.code output.sph\n", argv[0]);
        return 2;
    }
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
    const struct spirv_to_nir_options options = {
        .environment = NIR_SPIRV_VULKAN,
    };
    nir_shader *nir = spirv_to_nir(words, (size_t)size / 4, NULL, stage,
        "main", &options, nak_nir_options(nak));
    free(words);
    if (!nir) {
        nak_compiler_destroy(nak); glsl_type_singleton_decref(); return 1;
    }
    nak_preprocess_nir(nir, nak);
    nak_lower_nir_before_linking(nir, nak);
    nir->info.io_lowered = true;
    const struct nak_fs_key key = {0};
    struct nak_shader_bin *bin = nak_compile_shader(nir, true, nak, 0,
        stage == MESA_SHADER_FRAGMENT ? &key : NULL, false);
    int result = 1;
    if (bin && bin->code_size && bin->code_size % 16 == 0 &&
        save(argv[3], bin->code, bin->code_size) == 0 &&
        save(argv[4], bin->info.hdr, sizeof(bin->info.hdr)) == 0) {
        printf("{\"scope\":\"offline native compilation only\",\"sm\":89,"
            "\"stage\":\"%s\",\"code_bytes\":%u,\"gprs\":%u,\"sph_bytes\":%zu}\n",
            argv[1], bin->code_size, bin->info.num_gprs, sizeof(bin->info.hdr));
        if (bin->asm_str) fprintf(stderr, "%s\n", bin->asm_str);
        result = 0;
    }
    if (bin) nak_shader_bin_destroy(bin);
    ralloc_free(nir);
    nak_compiler_destroy(nak);
    glsl_type_singleton_decref();
    return result;
}
