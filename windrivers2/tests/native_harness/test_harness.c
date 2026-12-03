// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L
#include "harness.h"

#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(condition) do { \
    if (!(condition)) \
        return #condition; \
} while (0)

#define PARSE(argv, handler, data, options) \
    probe_parse(sizeof(argv) / sizeof((argv)[0]), argv, handler, data, options)

static int parse_size(int argc, char *const argv[], void *data)
{
    if (argc < 2 || strcmp(argv[0], "--size") || strcmp(argv[1], "64"))
        return 0;
    *(unsigned *)data = 64;
    return 2;
}

static int parse_too_many(int argc, char *const argv[], void *data)
{
    (void)argv;
    (void)data;
    return argc + 1;
}

static const char *test_args(void)
{
    struct probe_options options;
    unsigned size = 0;
    char *defaults[] = {"test"};
    char *warp[] = {"test", "--size", "64", "--reference", "warp"};
    char *basic[] = {"test", "--reference", "basic-render", "--size", "64"};
    char *missing[] = {"test", "--reference"};
    char *duplicate[] = {"test", "--reference", "warp", "--reference", "basic-render"};
    char *unknown_kind[] = {"test", "--reference", "wine"};
    char *unknown_arg[] = {"test", "--warp"};
    char *trailing[] = {"test", "--reference", "warp", "extra"};

    CHECK(setenv("ROUNDS_OUT_DIR", "capture output", 1) == 0);
    CHECK(setenv("ROUNDS_REFERENCE_DIR", "reference input", 1) == 0);
    CHECK(PARSE(defaults, NULL, NULL, &options));
    CHECK(options.adapter == PROBE_OURS);
    CHECK(options.out_dir && strcmp(options.out_dir, "capture output") == 0);
    CHECK(options.reference_dir && strcmp(options.reference_dir, "reference input") == 0);
    CHECK(PARSE(warp, parse_size, &size, &options));
    CHECK(options.adapter == PROBE_WARP && size == 64);
    size = 0;
    CHECK(PARSE(basic, parse_size, &size, &options));
    CHECK(options.adapter == PROBE_BASIC_RENDER && size == 64);
    CHECK(!PARSE(missing, NULL, NULL, &options));
    CHECK(!PARSE(duplicate, NULL, NULL, &options));
    CHECK(!PARSE(unknown_kind, NULL, NULL, &options));
    CHECK(!PARSE(unknown_arg, NULL, NULL, &options));
    CHECK(!PARSE(trailing, NULL, NULL, &options));
    CHECK(!PARSE(unknown_arg, parse_too_many, NULL, &options));

    const struct probe_options before = {PROBE_BASIC_RENDER, "existing output", "existing reference"};
    options = before;
    CHECK(!PARSE(trailing, NULL, NULL, &options));
    CHECK(options.adapter == before.adapter);
    CHECK(options.out_dir == before.out_dir);
    CHECK(options.reference_dir == before.reference_dir);

    CHECK(setenv("ROUNDS_OUT_DIR", "", 1) == 0);
    CHECK(setenv("ROUNDS_REFERENCE_DIR", "", 1) == 0);
    CHECK(PARSE(defaults, NULL, NULL, &options));
    CHECK(options.out_dir == NULL);
    CHECK(options.reference_dir == NULL);
    return NULL;
}

static const char *test_identity(void)
{
    const wchar_t *ours = L"Open Source vGPU WDDM Miniport (experimental)";
    const wchar_t *basic = L"Microsoft Basic Render Driver";
    CHECK(probe_adapter_matches(PROBE_OURS, ours, 0x10de, 0x26b1, false));
    CHECK(!probe_adapter_matches(PROBE_OURS, L"NVIDIA", 0x10de, 0x26b1, false));
    CHECK(!probe_adapter_matches(PROBE_OURS, ours, 0x1414, 0x26b1, false));
    CHECK(!probe_adapter_matches(PROBE_OURS, ours, 0x10de, 0x26b2, false));
    CHECK(!probe_adapter_matches(PROBE_OURS, ours, 0x10de, 0x26b1, true));
    CHECK(probe_adapter_matches(PROBE_BASIC_RENDER, basic, 0x1414, 0x008c, true));
    CHECK(probe_adapter_matches(PROBE_WARP, basic, 0x1414, 0x008c, true));
    CHECK(!probe_adapter_matches(PROBE_BASIC_RENDER, basic, 0x1414, 0x008c, false));
    CHECK(!probe_adapter_matches(PROBE_WARP, basic, 0x1414, 0x008e, true));
    CHECK(!probe_adapter_matches(PROBE_WARP, basic, 0x10de, 0x008c, true));
    const wchar_t *superset = L"Microsoft Basic Render Driver (Wine)";
    CHECK(!probe_adapter_matches(PROBE_WARP, superset, 0x1414, 0x008c, true));
    CHECK(!probe_adapter_matches(PROBE_BASIC_RENDER, superset, 0x1414, 0x008c, true));
    CHECK(!probe_adapter_matches(PROBE_WARP, L"Microsoft Basic Display Adapter", 0x1414, 0x008c, true));
    return NULL;
}

static const char *test_output(void)
{
    const char expected[] = "RESULT creation PASS\nRESULT pixels FAIL\nEXIT 2\n";
    char captured[sizeof(expected)];
    FILE *out = tmpfile();
    CHECK(out);
    probe_result(out, "creation", true);
    probe_result(out, "pixels", false);
    CHECK(probe_finish(out, 2) == 2);
    struct stat status;
    CHECK(fstat(fileno(out), &status) == 0);
    CHECK(status.st_size == sizeof(expected) - 1);
    rewind(out);
    CHECK(fread(captured, 1, sizeof(captured), out) == sizeof(expected) - 1);
    CHECK(memcmp(captured, expected, sizeof(expected) - 1) == 0);
    CHECK(feof(out) && !ferror(out));
    fclose(out);
    return NULL;
}

static const char *test_killed_child_output(void)
{
    const char expected[] = "RESULT creation PASS\n";
    int output[2];
    CHECK(pipe(output) == 0);
    pid_t child = fork();
    CHECK(child >= 0);
    if (child == 0) {
        close(output[0]);
        FILE *out = fdopen(output[1], "w");
        char buffer[BUFSIZ];
        if (!out || setvbuf(out, buffer, _IOFBF, sizeof(buffer)) != 0)
            _exit(1);
        probe_result(out, "creation", true);
        // Stop after the result and before probe_finish or normal exit can flush.
        raise(SIGSTOP);
        _exit(1);
    }

    close(output[1]);
    int status;
    CHECK(waitpid(child, &status, WUNTRACED) == child);
    CHECK(WIFSTOPPED(status) && WSTOPSIG(status) == SIGSTOP);
    CHECK(kill(child, SIGKILL) == 0);
    CHECK(waitpid(child, &status, 0) == child);
    CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);

    FILE *out = fdopen(output[0], "r");
    CHECK(out);
    char captured[sizeof(expected)];
    CHECK(fread(captured, 1, sizeof(captured), out) == sizeof(expected) - 1);
    CHECK(memcmp(captured, expected, sizeof(expected) - 1) == 0);
    CHECK(feof(out) && !ferror(out));
    fclose(out);
    return NULL;
}

static const char *test_pixels(void)
{
    uint8_t actual[3][16] = {{0}};
    uint8_t expected[3][12] = {{0}};
    uint8_t edges[9] = {0};
    struct probe_pixel_diff diff;
    actual[0][1] = 4;
    actual[0][2] = 8; // Two channels differ on the same pixel.
    actual[0][12] = 255; // Row padding is ignored.
    actual[1][7] = 3; // Interior alpha difference exactly at tolerance.
    expected[1][11] = 1;

    CHECK(probe_compare_rgba8(actual, 16, expected, 12, 3, 3, NULL, 3, &diff));
    CHECK(diff.edge.pixels == 8 && diff.edge.mismatches == 1 && diff.edge.max_delta == 8);
    CHECK(diff.interior.pixels == 1 && diff.interior.mismatches == 0 && diff.interior.max_delta == 3);

    edges[4] = 1;
    CHECK(probe_compare_rgba8(actual, 16, expected, 12, 3, 3, edges, 2, &diff));
    CHECK(diff.edge.pixels == 1 && diff.edge.mismatches == 1 && diff.edge.max_delta == 3);
    CHECK(diff.interior.pixels == 8 && diff.interior.mismatches == 1 && diff.interior.max_delta == 8);

    // Pixels brighter in the reference count in both regions.
    expected[1][4] = 200;
    expected[2][8] = 255;
    CHECK(probe_compare_rgba8(actual, 16, expected, 12, 3, 3, NULL, 5, &diff));
    CHECK(diff.edge.mismatches == 2 && diff.edge.max_delta == 255);
    CHECK(diff.interior.mismatches == 1 && diff.interior.max_delta == 200);

    // A non-square mask marks (2,1) in row-major order.
    uint8_t wide_actual[3][16] = {{0}};
    uint8_t wide_expected[3][16] = {{0}};
    uint8_t wide_edges[3][4] = {{0}};
    wide_actual[1][8] = 9;
    wide_edges[1][2] = 1;
    CHECK(probe_compare_rgba8(wide_actual, 16, wide_expected, 16, 4, 3,
                             &wide_edges[0][0], 0, &diff));
    CHECK(diff.edge.pixels == 1 && diff.edge.mismatches == 1 && diff.edge.max_delta == 9);
    CHECK(diff.interior.pixels == 11 && diff.interior.mismatches == 0);

    CHECK(!probe_compare_rgba8(actual, 11, expected, 12, 3, 3, NULL, 0, &diff));
    CHECK(!probe_compare_rgba8(actual, 16, expected, 12, 0, 3, NULL, 0, &diff));
    CHECK(!probe_compare_rgba8(actual, 16, expected, 12, 3, 0, NULL, 0, &diff));
    CHECK(!probe_compare_rgba8(actual, 16, expected, 12, SIZE_MAX, 3, NULL, 0, &diff));
    CHECK(!probe_compare_rgba8(actual, SIZE_MAX, expected, 12, 3, 3, NULL, 0, &diff));
    return NULL;
}

int main(void)
{
    const struct {
        const char *name;
        const char *(*run)(void);
    } cases[] = {
        {"test_args", test_args},
        {"test_identity", test_identity},
        {"test_output", test_output},
        {"test_killed_child_output", test_killed_child_output},
        {"test_pixels", test_pixels},
    };
    const size_t total = sizeof(cases) / sizeof(cases[0]);
    size_t failed = 0;
    for (size_t i = 0; i < total; ++i) {
        const char *failure = cases[i].run();
        if (failure) {
            printf("CASE %s FAIL %s\n", cases[i].name, failure);
            ++failed;
        } else {
            printf("CASE %s PASS\n", cases[i].name);
        }
    }
    printf("SUITE test_native_harness total=%zu passed=%zu failed=%zu\n",
           total, total - failed, failed);
    return failed != 0;
}
