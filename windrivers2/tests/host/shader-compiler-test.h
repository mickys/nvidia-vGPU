/* SPDX-License-Identifier: MIT */
#ifndef SHADER_COMPILER_TEST_H
#define SHADER_COMPILER_TEST_H
#include "ctest.h"
#include "osvgpu/compiler.h"

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define CASE(fn) { #fn, fn, 0 }

typedef struct osvgpu_compile_request request;
typedef struct osvgpu_compiled_program program;
typedef struct osvgpu_compiler_signature signature;

_Static_assert(sizeof(request) == 56 && sizeof(program) == 208, "64-bit compiler ABI");

static inline const char *required_env(const char *name)
{
    const char *value = getenv(name);
    CHECKF(value && *value, "set %s", name);
    return value;
}

static inline void scratch(char path[4096])
{
    CHECK(snprintf(path, 4096, "%s/shader-test-XXXXXX", required_env("TMPDIR")) < 4096);
    CHECK(mkdtemp(path));
}

static inline void shader_path(char path[4096], const char *dir, const char *name,
                               const char *extension)
{
    CHECK(snprintf(path, 4096, "%s/%s.%s", dir, name, extension) < 4096);
}

static inline int command(const char *const args[], int output)
{
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        if (output >= 0 && dup2(output, STDOUT_FILENO) < 0)
            _exit(126);
        execvp(args[0], (char *const *)args);
        perror(args[0]);
        _exit(127);
    }
    int status;
    pid_t done;
    do {
        done = waitpid(pid, &status, 0);
    } while (done < 0 && errno == EINTR);
    CHECK(done == pid);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
}

static inline void match_file(const char *path, const void *expected, size_t size)
{
    size_t bytes;
    char *data = ctest_read_file(path, &bytes);
    CHECKF(bytes == size && !memcmp(data, expected, size), "%s differs", path);
    free(data);
}

static inline void match_files(const char *left, const char *right)
{
    size_t bytes;
    char *data = ctest_read_file(left, &bytes);
    CHECK(bytes > 0);
    match_file(right, data, bytes);
    free(data);
}

static inline uint32_t shader_word(const void *p)
{
    const unsigned char *b = p;
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 |
           (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

typedef struct {
    unsigned char *data;
    size_t bytes;
} shader_blob;

static inline shader_blob read_dxbc(const char *path)
{
    shader_blob blob;
    blob.data = (unsigned char *)ctest_read_file(path, &blob.bytes);
    CHECK(blob.bytes >= 32 && !memcmp(blob.data, "DXBC", 4));
    CHECK(shader_word(blob.data + 24) == blob.bytes);
    CHECK(shader_word(blob.data + 28) <= (blob.bytes - 32) / 4);
    return blob;
}

static inline shader_blob find_section(shader_blob blob, const char *tag, const char *other)
{
    for (uint32_t i = 0; i < shader_word(blob.data + 28); ++i) {
        const uint32_t offset = shader_word(blob.data + 32 + 4 * i);
        CHECK(offset <= blob.bytes - 8);
        const uint32_t size = shader_word(blob.data + offset + 4);
        CHECK(size <= blob.bytes - offset - 8);
        if (!memcmp(blob.data + offset, tag, 4) ||
            (other && !memcmp(blob.data + offset, other, 4)))
            return (shader_blob){blob.data + offset + 8, size};
    }
    ctest_fail("missing DXBC section %s", tag);
}

static inline void host_hlsl(const char *name, const char *profile, const char *entry,
                             const char *output)
{
    char source[4096];
    shader_path(source, ctest_path("tests/shaders"), name, "hlsl");
    const char *args[] = {required_env("SHADER_VKD3D"), "-x", "hlsl", "-b",
                          "dxbc-tpf", "-p", profile, "-e", entry, source, "-o", output, NULL};
    CHECKF(command(args, -1) == 0, "%s %s", name, profile);
}

static inline void save_blob(const char *path, const void *data, size_t bytes)
{
    FILE *file = fopen(path, "wb");
    CHECKF(file, "%s", path);
    CHECK(fwrite(data, 1, bytes, file) == bytes);
    CHECK(fclose(file) == 0);
}

#endif
