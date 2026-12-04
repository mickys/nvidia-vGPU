/* SPDX-License-Identifier: MIT */
#ifndef SHADER_WINDOWS_TEST_H
#define SHADER_WINDOWS_TEST_H
#include "shader-compiler-test.h"

/* The recipe passes runner arguments as separate words after --runner. */
static char **runner_args;
static size_t runner_count;

static inline int windows_suite(const char *suite, const ctest_case *cases, size_t count,
                                int argc, char **argv)
{
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--runner"))
            continue;
        CHECK(i + 1 < argc);
        runner_args = argv + i + 1;
        runner_count = (size_t)(argc - i - 1);
        argc = i;
        break;
    }
    return ctest_main(suite, cases, count, argc, argv);
}

static inline int windows_command(const char *const args[])
{
    char *prefix_path = realpath(required_env("WINEPREFIX"), NULL);
    char *temp_path = realpath(required_env("TMPDIR"), NULL);
    CHECK(prefix_path && temp_path);
    char *last_slash = strrchr(temp_path, '/');
    CHECK(last_slash && last_slash != temp_path);
    size_t run_length = (size_t)(last_slash - temp_path);
    CHECKF(!strncmp(prefix_path, temp_path, run_length) && prefix_path[run_length] == '/',
           "WINEPREFIX and TMPDIR must be inside the same private run directory");
    free(prefix_path);
    free(temp_path);
    size_t count = 0;
    while (args[count])
        ++count;
    size_t prefix = runner_count ? runner_count : 1;
    const char **command_args = calloc(prefix + count + 1, sizeof(*command_args));
    CHECK(command_args);
    if (runner_count) {
        for (size_t i = 0; i < runner_count; ++i)
            command_args[i] = runner_args[i];
    } else {
        command_args[0] = required_env("WINDOWS_TEST_RUNNER");
    }
    memcpy(command_args + prefix, args, count * sizeof(*args));
    int status = command(command_args, -1);
    free(command_args);
    return status;
}

static inline void windows_path(char output[4096], const char *path)
{
    char *absolute = realpath(path, NULL);
    if (!absolute) {
        /* Wine's Z: drive maps the host root, including output paths. */
        CHECK(path[0] == '/');
        absolute = strdup(path);
        CHECK(absolute);
    }
    CHECK(snprintf(output, 4096, "Z:%s", absolute) < 4096);
    free(absolute);
    for (char *p = output; *p; ++p)
        if (*p == '/')
            *p = '\\';
}

static inline void probe_windows(const char *dll, const char *input,
                                 const char *code, const char *sph, const char *option)
{
    char win_dll[4096], win_input[4096], win_code[4096], win_sph[4096];
    windows_path(win_dll, dll);
    windows_path(win_input, input);
    windows_path(win_code, code);
    windows_path(win_sph, sph);
    const char *args[] = {required_env("SHADER_ABI_PROBE"),
                          win_dll, win_input, win_code, win_sph, option, NULL};
    CHECKF(windows_command(args) == 0, "%s %s", input, option);
}
#endif
