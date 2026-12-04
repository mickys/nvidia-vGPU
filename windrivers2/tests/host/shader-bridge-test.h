/* SPDX-License-Identifier: MIT */
#ifndef SHADER_BRIDGE_TEST_H
#define SHADER_BRIDGE_TEST_H
#include "shader-compiler-test.h"
#include <dlfcn.h>

typedef struct {
    void *lib;
    int (*compile)(const request *, program *, char *, uint32_t);
    void (*release)(program *);
} bridge;

static inline bridge load_bridge(void)
{
    bridge api;
    api.lib = dlopen(required_env("SHADER_HOST_LIBRARY"), RTLD_NOW | RTLD_LOCAL);
    CHECKF(api.lib, "%s", dlerror());
    api.compile = dlsym(api.lib, "osvgpu_compiler_compile");
    api.release = dlsym(api.lib, "osvgpu_compiler_free");
    CHECK(api.compile && api.release);
    return api;
}

static inline void read_request(request *req, const char *path)
{
    shader_blob blob = read_dxbc(path);
    shader_blob tokens = find_section(blob, "SHDR", "SHEX");
    CHECK(tokens.bytes >= 8 && tokens.bytes % 4 == 0);
    uint32_t *words = malloc(tokens.bytes);
    CHECK(words);
    for (size_t i = 0; i < tokens.bytes / 4; ++i)
        words[i] = shader_word(tokens.data + 4 * i);
    signature *rows[2];
    uint32_t counts[2];
    for (size_t s = 0; s < 2; ++s) {
        shader_blob part = find_section(blob, s ? "OSGN" : "ISGN", NULL);
        CHECK(part.bytes >= 8);
        counts[s] = shader_word(part.data);
        CHECK(counts[s] <= (part.bytes - 8) / 24);
        rows[s] = calloc(counts[s] ? counts[s] : 1, sizeof(signature));
        CHECK(rows[s]);
        for (size_t i = 0; i < counts[s]; ++i) {
            const unsigned char *p = part.data + 8 + 24 * i;
            rows[s][i] = (signature){shader_word(p + 8), shader_word(p + 16),
                                     shader_word(p + 20) & 15};
        }
    }
    *req = (request){sizeof(*req), 3, words[0] >> 16, 89,
                     tokens.bytes / 4, counts[0], counts[1], 0, words, rows[0], rows[1]};
    free(blob.data);
}

static inline void destroy_request(request *req)
{
    free((void *)req->code);
    free((void *)req->inputs);
    free((void *)req->outputs);
}

static inline void compile_input(request *req, const char *name,
                                 const char *profile, const char *entry)
{
    char dir[4096], dxbc[4096];
    scratch(dir);
    shader_path(dxbc, dir, name, "dxbc");
    host_hlsl(name, profile, entry, dxbc);
    read_request(req, dxbc);
    CHECK(unlink(dxbc) == 0 && rmdir(dir) == 0);
}

static inline program empty_program(void)
{
    return (program){.size = sizeof(program), .abi = 3};
}

static inline void expect_compile(bridge api, request *req, program *out, int expected)
{
    char error[1024] = "";
    int status = api.compile(req, out, error, sizeof(error));
    CHECKF(status == expected, "compiler returned %d, expected %d: %.220s", status, expected, error);
    if (expected == OSVGPU_COMPILE_FAILED)
        CHECK(*error);
}
#endif
