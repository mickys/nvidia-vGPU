/* SPDX-License-Identifier: MIT */
#define _GNU_SOURCE
#include "package-test.h"

#define STAGE "OSVGPU_COMPILER_STAGE_ARGS"
#define MAKE_ARGS "make", "--no-print-directory", "-s", "-j4", "WINDOWS_TEST_RUNNER=/nonexistent"
#define RECORD_HEADER "[VULKAN-ICD-ARGV-UTF8-HEX-V1]\n"

/* Call existing production functions that do not have a CLI. The adapter
 * marshals argv and values only. All fixtures and verdicts are in C. */
static const char release_api[] =
    "import os, shlex, sys\n"
    "from pathlib import Path\n"
    "sys.path.insert(0, sys.argv[1])\n"
    "import package_wddm_release as release\n"
    "def words(tokens):\n"
    "    sys.stdout.buffer.write(b''.join(os.fsencode(t) + b'\\0' for t in tokens))\n"
    "op, *args = sys.argv[2:]\n"
    "try:\n"
    "    if op == 'option':\n"
    "        print(release.release_build_option(args[0]), end='')\n"
    "    elif op == 'option-words':\n"
    "        option = release.release_build_option(args[0]).partition('=')[2]\n"
    "        words(shlex.split(option.replace('$$', '$')))\n"
    "    elif op == 'encode':\n"
    "        sys.stdout.buffer.write(release.encode_flag_tokens(args))\n"
    "    elif op == 'read':\n"
    "        words(release.read_flag_tokens(Path(args[0])))\n"
    "    elif op == 'flags':\n"
    "        release.write_build_flags(Path(args[0]), Path(args[1]))\n"
    "    else:\n"
    "        sys.exit(2)\n"
    "except ValueError as error:\n"
    "    print(error, file=sys.stderr)\n"
    "    sys.exit(3)\n";

static int api(const char *op, const char *one, const char *two, const char *three)
{
    char tools[PATH_MAX];
    CHECK(realpath(ctest_path("tools"), tools));
    const char *args[] = {"python3", "-B", "-c", release_api, tools, op, one, two, three, NULL};
    return command(scratch, args, "api.out", "api.err");
}

static void api_success(const char *op, const char *one, const char *two, const char *three)
{
    const int status = api(op, one, two, three);
    CHECKF(status == 0, "API %s: %s", op, fixture_read("api.err"));
}

static void compare_files(const char *left, const char *right)
{
    char left_path[PATH_MAX], right_path[PATH_MAX];
    fixture_path(left_path, left);
    fixture_path(right_path, right);
    size_t left_size, right_size;
    char *a = ctest_read_file(left_path, &left_size), *b = ctest_read_file(right_path, &right_size);
    CHECKF(left_size == right_size && !memcmp(a, b, left_size), "%s differs from %s", left, right);
    free(a);
    free(b);
}

static void compare_words(const char *file, const char *const *expected, size_t count)
{
    char path[PATH_MAX];
    fixture_path(path, file);
    size_t size;
    char *words = ctest_read_file(path, &size);
    const char *next = words, *end = words + size;
    for (size_t i = 0; i < count; ++i) {
        const size_t length = strlen(expected[i]) + 1;
        CHECKF((size_t)(end - next) >= length && !memcmp(next, expected[i], length),
               "word %zu: expected %s", i, expected[i]);
        next += length;
    }
    CHECK(next == end);
    free(words);
}

static int contains_word(const char *file, const char *word)
{
    char path[PATH_MAX];
    fixture_path(path, file);
    size_t size;
    char *words = ctest_read_file(path, &size);
    int found = 0;
    for (const char *next = words; next < words + size; next += strlen(next) + 1)
        if (!strcmp(next, word)) {
            found = 1;
            break;
        }
    free(words);
    return found;
}

static void test_caller_relative_paths_and_executable(void)
{
    scratch_init("release-relative");
    const char *paths[] = {"compiler build", "frontend's source", "frontend.dll", "gcc$runtime.dll"};
    char resolved[4][PATH_MAX], objdump[PATH_MAX + 32];
    snprintf(objdump, sizeof(objdump), "--objdump=%s/./bin/obj dump", scratch);
    const char *expected[] = {objdump, "--standalone", resolved[0], resolved[1], resolved[2], resolved[3]};
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); ++i)
        fixture_path(resolved[i], paths[i]);
    api_success("option-words", STAGE "='--objdump=./bin/obj dump' --standalone 'compiler build' "
                          "\"frontend's source\" frontend.dll 'gcc$runtime.dll'", NULL, NULL);
    compare_words("api.out", expected, sizeof(expected) / sizeof(expected[0]));
}

static void test_tool_lookup_through_directory_symlink(void)
{
    scratch_init("release-symlink");
    fixture_mkdir("real");
    fixture_mkdir("real/sub");
    fixture_write("real/objdump", "");
    char alias[PATH_MAX], tool[PATH_MAX], expected[PATH_MAX], actual[PATH_MAX];
    fixture_path(alias, "alias");
    fixture_path(tool, "real/objdump");
    CHECK(symlink("real/sub", alias) == 0);
    api_success("option-words", STAGE "=--objdump=alias/../objdump", NULL, NULL);
    char *word = fixture_read("api.out");
    const char prefix[] = "--objdump=";
    CHECK(!strncmp(word, prefix, sizeof(prefix) - 1));
    CHECK(realpath(tool, expected) && realpath(word + sizeof(prefix) - 1, actual));
    CHECK(!strcmp(actual, expected));
    free(word);
}

static void test_defaults_and_unrelated_option(void)
{
    scratch_init("release-defaults");
    const char *options[] = {STAGE "=", "SDK_SHARED=/sdk shared", STAGE "=--objdump=tool-name"};
    for (size_t i = 0; i < sizeof(options) / sizeof(options[0]); ++i) {
        api_success("option", options[i], NULL, NULL);
        char *value = fixture_read("api.out");
        CHECK(!strcmp(value, options[i]));
        free(value);
    }
}

static void test_bad_staging_input(void)
{
    scratch_init("release-invalid");
    const char *options[] = {STAGE "=--standalone one two three",
                             STAGE "=--destination elsewhere", STAGE "='unterminated"};
    for (size_t i = 0; i < sizeof(options) / sizeof(options[0]); ++i)
        CHECK(api("option", options[i], NULL, NULL) == 3);
}

static int capture_words(int argc, char **argv, int compiler)
{
    if (argc < 2)
        return 2;
    FILE *output = compiler ? fopen(argv[1], "wb") : stdout;
    if (!output)
        return 2;
    for (int i = compiler ? 2 : 1; i < argc; ++i)
        if (fwrite(argv[i], strlen(argv[i]) + 1, 1, output) != 1)
            return 2;
    return fclose(output) ? 2 : 0;
}

static void test_make_preserves_staging_words(void)
{
    scratch_init("release-argv");
    intercept("python3");
    const char words[] = STAGE "=--standalone 'a space' 'b'\"'\"'quote' 'c\"dquote' 'd$(literal)#sign'";
    const char escaped[] = STAGE "=--standalone 'a space' 'b'\"'\"'quote' 'c\"dquote' 'd$$(literal)#sign'";
    char build[PATH_MAX + 16], release_dir[PATH_MAX + 32];
    snprintf(build, sizeof(build), "BUILD=%s", scratch);
    snprintf(release_dir, sizeof(release_dir), "OSVGPU_RELEASE_DIR=%s/release", scratch);
    const char *args[] = {MAKE_ARGS, "wddm-release", escaped, build, release_dir, NULL};
    CHECK(command(ctest_root_dir, args, "make.out", "make.err") == 0);
    char *capture = fixture_read("make.out");
    CHECK(!strcmp(capture, "tools/package_wddm_release.py"));
    free(capture);
    CHECK(contains_word("make.out", words));
}

static void release_flags(const char *switches[], size_t count)
{
    char build[PATH_MAX + 16];
    snprintf(build, sizeof(build), "BUILD=%s", scratch);
    const char *args[20] = {MAKE_ARGS, "release-build-flags", build, "OSVGPU_KMD_SYMBOLS=0"};
    const size_t offset = sizeof((const char *[]){MAKE_ARGS, "release-build-flags", build,
                                                  "OSVGPU_KMD_SYMBOLS=0"}) / sizeof(args[0]);
    CHECK(offset + count < sizeof(args) / sizeof(args[0]));
    for (size_t i = 0; i < count; ++i)
        args[offset + i] = switches[i];
    const int status = command(ctest_root_dir, args, "make.out", "make.err");
    CHECKF(status == 0, "%s", fixture_read("make.err"));
}

static void check_flag(const char *section, const char *flag)
{
    char *text = fixture_read("BUILD-FLAGS");
    const char *begin = strstr(text, section);
    CHECK(begin);
    const char *end = strstr(begin + 1, "\n[");
    const char *value = strstr(begin, flag);
    CHECKF(value && (!end || value < end), "%s missing in %s", flag, section);
    free(text);
}

static char *replace_once(const char *input, const char *from, const char *to)
{
    const char *position = strstr(input, from);
    CHECK(position);
    const size_t prefix = (size_t)(position - input);
    const size_t size = strlen(input) + strlen(to) + 1;
    char *output = malloc(size);
    CHECK(output);
    memcpy(output, input, prefix);
    snprintf(output + prefix, size - prefix, "%s%s", to, position + strlen(from));
    return output;
}

static void test_named_stamps_and_normalized_interface(void)
{
    scratch_init("release-flags");
    const char *switches[] = {"OSVGPU_D3D_UMD_INTERFACE_VERSION=45059", "OSVGPU_EXPERIMENTAL_D3D10_1=1",
                              "OSVGPU_DDI_TRACE=1", "OSVGPU_INTERNAL_ALPHA_COVERAGE_1X=0"};
    release_flags(switches, sizeof(switches) / sizeof(switches[0]));
    char *original = fixture_read("umd-trace.config");
    api_success("flags", ".", "BUILD-FLAGS", NULL);
    check_flag("[SYS]\n", "\nOSVGPU_KMD_SYMBOLS=0\n");
    check_flag("[UMD]\n", "\nOSVGPU_D3D_UMD_INTERFACE_VERSION=0xB003\n");
    check_flag("[UMD]\n", "\nOSVGPU_EXPERIMENTAL_D3D10_1=1\n");
    const struct { const char *from, *to; } invalid[] = {
        {"OSVGPU_DDI_TRACE=1\n", "OSVGPU_DDI_TRACE=1\nOSVGPU_DDI_TRACE=1\n"},
        {"OSVGPU_DDI_TRACE=1\n", "OSVGPU_DDI_TRACE=secret\n"},
        {"45059", "4294967296"},
        {"OSVGPU_DDI_TRACE=1\n", ""},
        {"OSVGPU_INTERNAL_ALPHA_COVERAGE_1X=0\n", ""},
        {"OSVGPU_INTERNAL_ALPHA_COVERAGE_1X=0\n", "OSVGPU_INTERNAL_ALPHA_COVERAGE_1X=1\n"},
        {"OSVGPU_DDI_TRACE=1\n", "OSVGPU_DDI_TRACE=1\nOSVGPU_UNKNOWN=0\n"},
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        char *edited = replace_once(original, invalid[i].from, invalid[i].to);
        fixture_write("umd-trace.config", edited);
        free(edited);
        CHECK(api("flags", ".", "BUILD-FLAGS", NULL) == 3);
    }
    free(original);
}

static void test_round_trip_repeated_whitespace_and_utf8_path(void)
{
    scratch_init("release-roundtrip");
    const char *tokens[] = {"-DOSVGPU_REVIEW_PROBE=one  two   three", "-I/tmp/路径 with spaces", ""};
    api_success("encode", tokens[0], tokens[1], tokens[2]);
    char *encoded = fixture_read("api.out");
    CHECK(!strncmp(encoded, RECORD_HEADER, strlen(RECORD_HEADER)));
    fixture_write("record", encoded);
    free(encoded);
    api_success("read", "record", NULL, NULL);
    compare_words("api.out", tokens, sizeof(tokens) / sizeof(tokens[0]));
}

static void test_actual_make_producer_round_trip(void)
{
    scratch_init("release-producer");
    intercept("capture-compiler");
    char capture[PATH_MAX], dll[PATH_MAX], record[PATH_MAX], build[PATH_MAX + 16];
    char compiler[PATH_MAX + 64];
    fixture_path(capture, "compiler-argv");
    fixture_path(dll, "osvgpu-vulkan-icd.dll");
    fixture_path(record, "vulkan-icd-argv.record");
    snprintf(build, sizeof(build), "BUILD=%s", scratch);
    snprintf(compiler, sizeof(compiler), "WINCXX=capture-compiler '%s'", capture);
    CHECK(setenv("VULKAN_ICD_TRIAL_FLAGS",
                 "'-DOSVGPU_REVIEW_PROBE=one  two   three'", 1) == 0);
    CHECK(setenv("VULKAN_ICD_SUBGROUP_FLAGS", "'-I/tmp/路径 with spaces'", 1) == 0);
    const char *args[] = {MAKE_ARGS, build, compiler, dll, record, NULL};
    const int status = command(ctest_root_dir, args, "make.out", "make.err");
    CHECKF(status == 0, "%s", fixture_read("make.err"));
    CHECK(contains_word("compiler-argv", "-DOSVGPU_REVIEW_PROBE=one  two   three"));
    CHECK(contains_word("compiler-argv", "-I/tmp/路径 with spaces"));
    api_success("read", "vulkan-icd-argv.record", NULL, NULL);
    compare_files("compiler-argv", "api.out");
}

static void test_release_stamp_includes_actual_tokens(void)
{
    scratch_init("release-stamps");
    const char *switches[] = {"VULKAN_ICD_TRIAL_FLAGS='-DNAME=a  b'",
                              "VULKAN_ICD_SUBGROUP_FLAGS='-I/tmp/路径'"};
    release_flags(switches, sizeof(switches) / sizeof(switches[0]));
    api_success("flags", ".", "BUILD-FLAGS", NULL);
    char *flags = fixture_read("BUILD-FLAGS"), *record = fixture_read("VULKAN-ICD-ARGV");
    CHECK(strstr(flags, "[UMD]") && strstr(record, "2d444e414d453d61202062"));
    free(flags);
    free(record);
    compare_files("VULKAN-ICD-ARGV", "vulkan-icd-argv.record");
    api_success("read", "VULKAN-ICD-ARGV", NULL, NULL);
    CHECK(contains_word("api.out", "-DNAME=a  b") && contains_word("api.out", "-I/tmp/路径"));
}

int main(int argc, char **argv)
{
    const char *name = program_name(argv[0]);
    if (!strcmp(name, "python3") || !strcmp(name, "capture-compiler"))
        return capture_words(argc, argv, !strcmp(name, "capture-compiler"));
    const ctest_case cases[] = {
        {"test_caller_relative_paths_and_executable", test_caller_relative_paths_and_executable, 0},
        {"test_tool_lookup_through_directory_symlink", test_tool_lookup_through_directory_symlink, 0},
        {"test_defaults_and_unrelated_option", test_defaults_and_unrelated_option, 0},
        {"test_bad_staging_input", test_bad_staging_input, 0},
        {"test_make_preserves_staging_words", test_make_preserves_staging_words, 0},
        {"test_named_stamps_and_normalized_interface", test_named_stamps_and_normalized_interface, 0},
        {"test_round_trip_repeated_whitespace_and_utf8_path", test_round_trip_repeated_whitespace_and_utf8_path, 0},
        {"test_actual_make_producer_round_trip", test_actual_make_producer_round_trip, 0},
        {"test_release_stamp_includes_actual_tokens", test_release_stamp_includes_actual_tokens, 0},
    };
    return package_test_main("test_wddm_release", cases, sizeof(cases) / sizeof(cases[0]), argc, argv);
}
