/* SPDX-License-Identifier: MIT */
#include "shader-compiler-test.h"
#include "osvgpu/shader.h"

static void frontend(const char *name, unsigned expected_stage, int native)
{
    char dir[4096], dxbc[4096], spv[4096], profile[8], entry[8];
    scratch(dir);
    shader_path(dxbc, dir, name, "dxbc");
    shader_path(spv, dir, name, "spv");
    snprintf(profile, sizeof(profile), "%s_4_0", name);
    snprintf(entry, sizeof(entry), "%s_main", name);
    host_hlsl("colour", profile, entry, dxbc);
    shader_blob blob = read_dxbc(dxbc);
    shader_blob tokens = find_section(blob, "SHDR", "SHEX");
    CHECK(tokens.bytes % 4 == 0);
    uint32_t *words = malloc(tokens.bytes);
    CHECK(words);
    for (size_t i = 0; i < tokens.bytes / 4; ++i)
        words[i] = shader_word(tokens.data + 4 * i);
    uint32_t stage, count;
    CHECK(osvgpu_shader_validate(words, tokens.bytes / 4, &stage, &count) == 0);
    CHECK(stage == expected_stage && count == tokens.bytes / 4);
    free(words);
    free(blob.data);
    const char *convert[] = {required_env("SHADER_VKD3D"), "-x", "dxbc-tpf",
                            "-b", "spirv-binary", dxbc, "-o", spv, NULL};
    CHECK(command(convert, -1) == 0);
    const char *validator = getenv("SHADER_SPIRV_VAL");
    const char *validate[] = {validator ? validator : "spirv-val",
                             "--target-env", "vulkan1.0", spv, NULL};
    CHECK(command(validate, -1) == 0);
    if (native) {
        char code[4096], sph[4096], report[4096];
        shader_path(code, dir, name, "code");
        shader_path(sph, dir, name, "sph");
        shader_path(report, dir, name, "json");
        const char *probe[] = {required_env("SHADER_NAK_PROBE"), name, spv, code, sph, NULL};
        int fd = open(report, O_CREAT | O_WRONLY | O_EXCL, 0600);
        CHECK(fd >= 0);
        CHECK(command(probe, fd) == 0);
        CHECK(close(fd) == 0);
        char *info = ctest_read_file(report, NULL);
        /* The native probe emits a flat object with these scalar fields. */
        const char *sm = strstr(info, "\"sm\""), *tag = strstr(info, "\"stage\""),
                   *cb = strstr(info, "\"code_bytes\""), *sb = strstr(info, "\"sph_bytes\"");
        unsigned target, code_bytes, sph_bytes;
        char stage_name[3];
        int stage_end = 0;
        CHECK(sm && tag && cb && sb);
        CHECK(sscanf(sm, "\"sm\" : %u", &target) == 1 && target == 89);
        CHECK(sscanf(tag, "\"stage\" : \"%2[a-z]\"%n", stage_name, &stage_end) == 1 && stage_end &&
              !strcmp(stage_name, name));
        CHECK(sscanf(cb, "\"code_bytes\" : %u", &code_bytes) == 1);
        CHECK(sscanf(sb, "\"sph_bytes\" : %u", &sph_bytes) == 1);
        size_t bytes;
        free(ctest_read_file(code, &bytes));
        CHECK(bytes && !(bytes % 16) && bytes == code_bytes);
        free(ctest_read_file(sph, &bytes));
        CHECK(bytes == 128 && bytes == sph_bytes);
        free(info);
        CHECK(unlink(code) == 0 && unlink(sph) == 0 && unlink(report) == 0);
    }
    CHECK(unlink(dxbc) == 0 && unlink(spv) == 0 && rmdir(dir) == 0);
}

static void colour_vs(void) { frontend("vs", 1, 0); }
static void colour_ps(void) { frontend("ps", 0, 0); }
static void colour_vs_native(void) { frontend("vs", 1, 1); }
static void colour_ps_native(void) { frontend("ps", 0, 1); }

int main(int argc, char **argv)
{
    const ctest_case cases[] = {CASE(colour_vs), CASE(colour_ps),
                                CASE(colour_vs_native), CASE(colour_ps_native)};
    return ctest_main("check_shader_frontend", cases,
                      getenv("SHADER_NAK_PROBE") ? COUNT(cases) : 2, argc, argv);
}
