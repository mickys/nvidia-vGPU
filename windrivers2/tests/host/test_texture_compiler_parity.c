/* SPDX-License-Identifier: MIT */
#include "shader-bridge-test.h"
#include "shader-windows-test.h"

static void textured_draw(const char *stage, const char *profile, const char *entry,
                          const char *option)
{
    char dir[4096], input[4096], code[4096], sph[4096];
    scratch(dir);
    shader_path(input, dir, stage, "dxbc");
    shader_path(code, dir, stage, "code");
    shader_path(sph, dir, stage, "sph");
    host_hlsl("textured-draw", profile, entry, input);
    request req;
    read_request(&req, input);
    bridge api = load_bridge();
    req.flags = 3;
    program out = empty_program();
    expect_compile(api, &req, &out, 0);
    CHECK(out.code);
    probe_windows(required_env("SHADER_WINDOWS_LIBRARY"), input, code, sph, option);
    match_file(code, out.code, out.code_bytes);
    match_file(sph, out.sph, sizeof(out.sph));
    api.release(&out);
    destroy_request(&req);
    CHECK(dlclose(api.lib) == 0);
    CHECK(unlink(input) == 0 && unlink(code) == 0 && unlink(sph) == 0 && rmdir(dir) == 0);
}
static void textured_draw_ps(void) { textured_draw("ps", "ps_4_0", "ps_main", "--texture-t3-s5"); }
static void textured_draw_vs(void) { textured_draw("vs", "vs_4_0", "vs_main", "--cb-mask=0"); }

static void vertex_id_rejection(void)
{
    char dir[4096], input[4096], code[4096], sph[4096];
    scratch(dir);
    shader_path(input, dir, "vertex-id", "dxbc");
    shader_path(code, dir, "unsupported", "code");
    shader_path(sph, dir, "unsupported", "sph");
    host_hlsl("vertex-id", "vs_4_0", "vs_main", input);
    probe_windows(required_env("SHADER_WINDOWS_LIBRARY"), input, code, sph, "--expect-unsupported");
    CHECK(access(code, F_OK) == -1 && errno == ENOENT);
    CHECK(access(sph, F_OK) == -1 && errno == ENOENT);
    CHECK(unlink(input) == 0 && rmdir(dir) == 0);
}

int main(int argc, char **argv)
{
    const ctest_case cases[] = {CASE(textured_draw_ps), CASE(textured_draw_vs),
                                CASE(vertex_id_rejection)};
    return windows_suite("check_texture_compiler_windows", cases, COUNT(cases), argc, argv);
}
