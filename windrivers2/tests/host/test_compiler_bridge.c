/* SPDX-License-Identifier: MIT */
#include "shader-bridge-test.h"

static void colour(const char *name)
{
    bridge api = load_bridge();
    char dxbc[4096], code[4096], sph[4096], error[1024] = "";
    const char *fixtures = getenv("SHADER_NATIVE_FIXTURES");
    if (!fixtures || !*fixtures)
        fixtures = ctest_path("../tools/rounds/tests/fixtures/pt39-shader");
    shader_path(dxbc, fixtures, name, "dxbc");
    shader_path(code, fixtures, name, "code");
    shader_path(sph, fixtures, name, "sph");
    request req;
    read_request(&req, dxbc);
    program out = empty_program();
    for (unsigned flags = 0; flags <= 1; ++flags) {
        req.flags = flags;
        expect_compile(api, &req, &out, 0);
        CHECK(out.code);
        match_file(code, out.code, out.code_bytes);
        match_file(sph, out.sph, sizeof(out.sph));
        if (!flags) {
            void *owned = out.code;
            expect_compile(api, &req, &out, -1);
            CHECK(out.code == owned);
        } else {
            CHECK(out.cb_mask == 0);
        }
        api.release(&out);
        CHECK(!out.code && out.abi == 3);
        api.release(&out);
    }
    req.flags = 0;
    for (req.abi = 1; req.abi <= 2; ++req.abi)
        expect_compile(api, &req, &out, -1);
    ((uint32_t *)req.code)[2] = 0;
    CHECK(api.compile(&req, &out, error, sizeof(error)) == -1 && !out.code);
    destroy_request(&req);
    CHECK(dlclose(api.lib) == 0);
}

static void colour_vs(void) { colour("colour.vs"); }
static void colour_ps(void) { colour("colour.ps"); }

static void centroid(const char *profile)
{
    bridge api = load_bridge();
    request req;
    compile_input(&req, "noperspective-centroid", profile, "ps_main");
    program out = empty_program();
    expect_compile(api, &req, &out, 0);
    CHECK(out.code && !out.local_bytes && (out.sph[6] & 0xff) == 0xff);
    api.release(&out);
    destroy_request(&req);
    CHECK(dlclose(api.lib) == 0);
}
static void centroid_ps_4_0(void) { centroid("ps_4_0"); }
static void centroid_ps_4_1(void) { centroid("ps_4_1"); }

static void constant(void)
{
    bridge api = load_bridge();
    request req;
    compile_input(&req, "constant", "vs_4_0", "vs_main");
    program out = empty_program();
    char error[1024] = "";
    CHECK(api.compile(&req, &out, error, sizeof(error)) == -2 && !out.code && *error);
    req.flags = 1;
    expect_compile(api, &req, &out, 0);
    CHECK(out.code && out.cb_mask == 1 && out.code_bytes &&
          !(out.code_bytes % 16) && out.gprs > 0);
    api.release(&out);
    CHECK(!out.code && !out.cb_mask);
    req.flags = 16;
    expect_compile(api, &req, &out, -1);
    req.flags = 0x80000000;
    expect_compile(api, &req, &out, -1);
    destroy_request(&req);
    CHECK(dlclose(api.lib) == 0);
}

static void cb_mask(const char *name, const char *profile, const char *entry, unsigned mask)
{
    bridge api = load_bridge();
    request req;
    compile_input(&req, name, profile, entry);
    req.flags = 1;
    program out = empty_program();
    expect_compile(api, &req, &out, 0);
    CHECK(out.code && out.cb_mask == mask);
    api.release(&out);
    destroy_request(&req);
    CHECK(dlclose(api.lib) == 0);
}

static void constant_slot(void) { cb_mask("constant-slot", "vs_4_0", "vs_main", 8); }
static void cbuf_draw_vs(void) { cb_mask("cbuf-draw", "vs_4_0", "vs_main", 8); }
static void cbuf_draw_ps(void) { cb_mask("cbuf-draw", "ps_4_0", "ps_main", 2); }

static void frontend_failure_cleanup_repeated(void)
{
    bridge api = load_bridge();
    request req;
    compile_input(&req, "sampled", "ps_4_0", "ps_main");
    req.flags = 1;
    program out = empty_program();
    for (unsigned i = 0; i < 16; ++i) {
        expect_compile(api, &req, &out, -3);
        CHECK(!out.code);
        api.release(&out);
    }
    destroy_request(&req);
    CHECK(dlclose(api.lib) == 0);
}

static void textured_draw(int vertex)
{
    bridge api = load_bridge();
    request req;
    compile_input(&req, "textured-draw", vertex ? "vs_4_0" : "ps_4_0",
                  vertex ? "vs_main" : "ps_main");
    req.flags = 3;
    program out = empty_program();
    for (unsigned i = 0; i < (vertex ? 3u : 1u); ++i) {
        expect_compile(api, &req, &out, 0);
        CHECK(out.code && out.srv_mask[0] == (vertex ? 0u : 8u));
        CHECK(!out.srv_mask[1] && !out.srv_mask[2] && !out.srv_mask[3]);
        CHECK(out.sampler_mask == (vertex ? 0u : 32u));
        if (vertex)
            CHECK(!out.cb_mask);
        else
            CHECK(!memcmp(out.buffer_mask, (uint32_t[4]){0}, sizeof(out.buffer_mask)));
        api.release(&out);
    }
    destroy_request(&req);
    CHECK(dlclose(api.lib) == 0);
}
static void textured_draw_vs(void) { textured_draw(1); }
static void textured_draw_ps(void) { textured_draw(0); }

static void draw_id(const char *name, unsigned repeats)
{
    bridge api = load_bridge();
    request req;
    compile_input(&req, name, "vs_4_0", "vs_main");
    program out = empty_program();
    req.flags = 3;
    for (unsigned i = 0; i < repeats; ++i) {
        expect_compile(api, &req, &out, -2);
        CHECK(!out.code);
        api.release(&out);
    }
    req.flags = 7;
    expect_compile(api, &req, &out, 0);
    CHECK(out.code && !out.local_bytes && !out.cb_mask);
    CHECK(!memcmp(out.srv_mask, (uint32_t[4]){0}, sizeof(out.srv_mask)));
    api.release(&out);
    destroy_request(&req);
    CHECK(dlclose(api.lib) == 0);
}
static void vertex_id(void) { draw_id("vertex-id", 4); }
static void instance_id(void) { draw_id("instance-id", 1); }

static void typed_buffer(const char *name, unsigned flags)
{
    bridge api = load_bridge();
    request req;
    compile_input(&req, name, "ps_4_0", "ps_main");
    program out = empty_program();
    char error[1024] = "";
    req.flags = 3;
    CHECK(api.compile(&req, &out, error, sizeof(error)) < 0 && !out.code);
    req.flags = flags;
    expect_compile(api, &req, &out, 0);
    const uint32_t t3[4] = {8};
    CHECK(out.code && !out.local_bytes && !out.sampler_mask);
    CHECK(!memcmp(out.srv_mask, t3, sizeof(t3)) && !memcmp(out.buffer_mask, t3, sizeof(t3)));
    api.release(&out);
    destroy_request(&req);
    CHECK(dlclose(api.lib) == 0);
}
static void buffer_load(void) { typed_buffer("buffer-load", 11); }
static void buffer_load_uint(void) { typed_buffer("buffer-load-uint", 15); }

static void fragment(const char *name)
{
    bridge api = load_bridge();
    request req;
    compile_input(&req, name, "ps_4_0", "ps_main");
    program out = empty_program();
    expect_compile(api, &req, &out, 0);
    CHECK(out.code && !out.local_bytes);
    api.release(&out);
    destroy_request(&req);
    CHECK(dlclose(api.lib) == 0);
}
static void clip(void) { fragment("clip"); }
static void depth(void) { fragment("depth"); }

int main(int argc, char **argv)
{
    const ctest_case cases[] = {
        CASE(colour_vs), CASE(colour_ps), CASE(centroid_ps_4_0), CASE(centroid_ps_4_1),
        CASE(constant), CASE(constant_slot), CASE(cbuf_draw_vs), CASE(cbuf_draw_ps),
        CASE(frontend_failure_cleanup_repeated), CASE(textured_draw_ps), CASE(textured_draw_vs),
        CASE(vertex_id), CASE(instance_id), CASE(buffer_load), CASE(buffer_load_uint),
        CASE(clip), CASE(depth),
    };
    return ctest_main("check_compiler_bridge", cases, COUNT(cases), argc, argv);
}
