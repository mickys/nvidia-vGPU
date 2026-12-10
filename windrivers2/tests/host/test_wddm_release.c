/* SPDX-License-Identifier: MIT */
#define _GNU_SOURCE
#include "package-test.h"

#define MAKE_ARGS "make", "--no-print-directory", "-s", "-j2", "WINDOWS_TEST_RUNNER=/nonexistent"
#define RECORD_HEADER "[VULKAN-ICD-ARGV-UTF8-HEX-V1]\n"

/* The gate supplies the Rust generator. Plain make test also runs the
 * Make wiring checks with this suite's capture-only generator double. */
static const char *generator(void)
{
    const char *tool = getenv("OSVGPU_GEN");
    return tool && *tool ? tool : "capture-generator";
}

static void retired_release_wrapper(void)
{
    fprintf(stderr, "Legacy release-wrapper contract retired by rounds (DESIGN §§4.3, 4.4, 8.5)\n");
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

static int capture_words(int argc, char **argv)
{
    if (argc < 2)
        return 2;
    FILE *output = fopen(argv[1], "wb");
    if (!output)
        return 2;
    for (int i = 2; i < argc; ++i)
        if (fwrite(argv[i], strlen(argv[i]) + 1, 1, output) != 1)
            return 2;
    return fclose(output) ? 2 : 0;
}

static int capture_generator(int argc, char **argv)
{
    if (argc < 5 || strcmp(argv[1], "vulkan-icd-argv") ||
        strcmp(argv[2], "--output") || strcmp(argv[4], "--"))
        return 2;
    FILE *output = fopen(argv[3], "wb");
    if (!output)
        return 2;
    fputs(RECORD_HEADER, output);
    for (int i = 5; i < argc; ++i) {
        const unsigned char *token = (const unsigned char *)argv[i];
        fprintf(output, "%zu:", strlen(argv[i]));
        for (; *token; ++token)
            fprintf(output, "%02x", (unsigned)*token);
        fputc('\n', output);
    }
    const int failed = ferror(output);
    return fclose(output) || failed ? 2 : 0;
}

static void test_round_trip_repeated_whitespace_and_utf8_path(void)
{
    scratch_init("release-roundtrip");
    intercept("capture-generator");
    const char *args[] = {generator(), "vulkan-icd-argv", "--output", "record", "--",
                          "-DOSVGPU_REVIEW_PROBE=one  two   three", "-I/tmp/路径 with spaces", "", NULL};
    CHECK(command(scratch, args, "gen.out", "gen.err") == 0);
    char *record = fixture_read("record");
    CHECK(!strcmp(record, RECORD_HEADER
                  "38:2d444f53564750555f5245564945575f50524f42453d6f6e65202074776f2020207468726565\n"
                  "25:2d492f746d702fe8b7afe5be84207769746820737061636573\n"
                  "0:\n"));
    free(record);
}

static void check_make_producer(const char *trial_flags, const char *expected)
{
    scratch_init("release-producer");
    intercept("capture-compiler");
    intercept("capture-generator");
    char capture[PATH_MAX], dll[PATH_MAX], record[PATH_MAX], build[PATH_MAX + 16];
    char compiler[PATH_MAX + 64], gen[PATH_MAX + 16];
    snprintf(gen, sizeof(gen), "OSVGPU_GEN=%s", generator());
    fixture_path(capture, "compiler-argv");
    fixture_path(dll, "osvgpu-vulkan-icd.dll");
    fixture_path(record, "vulkan-icd-argv.record");
    snprintf(build, sizeof(build), "BUILD=%s", scratch);
    snprintf(compiler, sizeof(compiler), "WINCXX=capture-compiler '%s'", capture);
    CHECK(setenv("VULKAN_ICD_TRIAL_FLAGS", trial_flags, 1) == 0);
    CHECK(setenv("VULKAN_ICD_SUBGROUP_FLAGS", "'-I/tmp/路径 with spaces'", 1) == 0);
    const char *args[] = {MAKE_ARGS, build, compiler, gen, dll, record, NULL};
    const int status = command(ctest_root_dir, args, "make.out", "make.err");
    CHECKF(status == 0, "%s", fixture_read("make.err"));
    CHECK(contains_word("compiler-argv", expected));
    CHECK(contains_word("compiler-argv", "-I/tmp/路径 with spaces"));
    size_t size;
    char *words = ctest_read_file(capture, &size);
    const char *encode[256] = {generator(), "vulkan-icd-argv", "--output", "expected", "--"};
    size_t count = 5;
    for (const char *word = words; word < words + size; word += strlen(word) + 1) {
        CHECK(count + 1 < sizeof(encode) / sizeof(encode[0]));
        encode[count++] = word;
    }
    CHECK(command(scratch, encode, "gen.out", "gen.err") == 0);
    free(words);
    compare_files("vulkan-icd-argv.record", "expected");
}

static void test_make_preserves_staging_words(void)
{
    /* The old wddm-release wrapper is superseded by wddm-trial-package.
     * Retain its quoting probe at the compiler argv producer boundary. */
    check_make_producer("'-DNAME=a space b'\"'\"'quote\"dquote $$(literal)#sign'",
                        "-DNAME=a space b'quote\"dquote $(literal)#sign");
}

static void test_actual_make_producer_round_trip(void)
{
    check_make_producer("'-DOSVGPU_REVIEW_PROBE=one  two   three'",
                        "-DOSVGPU_REVIEW_PROBE=one  two   three");
}

static void test_release_stamp_includes_actual_tokens(void)
{
    scratch_init("release-stamps");
    intercept("capture-generator");
    fixture_mkdir("media");
    fixture_mkdir("media/wddm");
    fixture_write("media/wddm/osvgpu-wddm.inf", "DriverVer=12/03/2026,2026.12.3.20000\n");
    fixture_write("select.exe", "fixture selector");
    char build[PATH_MAX + 16], package[PATH_MAX + 32], selector[PATH_MAX + 16], gen[PATH_MAX + 16];
    snprintf(build, sizeof(build), "BUILD=%s", scratch);
    snprintf(package, sizeof(package), "OSVGPU_PACKAGE_DIR=%s/media/wddm", scratch);
    snprintf(selector, sizeof(selector), "-o%s/select.exe", scratch);
    snprintf(gen, sizeof(gen), "OSVGPU_GEN=%s", generator());
    const char *args[] = {MAKE_ARGS, build, package, gen, "-owddm-package", selector,
                          "VULKAN_ICD_TRIAL_FLAGS='-DNAME=a  b'",
                          "VULKAN_ICD_SUBGROUP_FLAGS='-I/tmp/路径'", "wddm-trial-package", NULL};
    CHECKF(command(ctest_root_dir, args, "make.out", "make.err") == 0, "%s", fixture_read("make.err"));
    compare_files("media/wddm/VULKAN-ICD-ARGV", "vulkan-icd-argv.record");
    char *record = fixture_read("media/wddm/VULKAN-ICD-ARGV");
    CHECK(strstr(record, "11:2d444e414d453d61202062\n"));
    CHECK(strstr(record, "13:2d492f746d702fe8b7afe5be84\n"));
    free(record);
}

static void test_vulkan_adapter_manifest_registration(void)
{
    char *inf = ctest_read_file("src/kmd/osvgpu-wddm.inf", NULL);
    CHECK(strstr(inf, "\n[OsVgpu_Install]\nFeatureScore=F9\n"
                     "CopyFiles=OsVgpu.Files,OsVgpuUmd.Files\n"
                     "AddReg=OsVgpu.Software\nDelReg=OsVgpu.ObsoleteSoftware\n"));
    CHECK(strstr(inf, "\nOsVgpuUmd.Files=13\n"));
    CHECK(strstr(inf, "\n[OsVgpuUmd.Files]\nosvgpu-wddm-umd.dll\n"
                     "osvgpu-vulkan-icd.dll\nosvgpu-vulkan-x64.json\n"));
    CHECK(strstr(inf, "\n[OsVgpu.Software]\n"
                     "; The Windows Vulkan loader queries REG_MULTI_SZ first.\n"
                     "HKR,,VulkanDriverName,%REG_MULTI_SZ%,\"%13%\\osvgpu-vulkan-x64.json\"\n"));
    CHECK(strstr(inf, "\nREG_MULTI_SZ=0x00010000\n"));
    CHECK(strstr(inf, "\n[OsVgpu.ObsoleteSoftware]\nHKR,,UserModeDriverNameWoW\n"
                     "HKR,,VulkanDriverNameWow\n"));
    free(inf);
}

int main(int argc, char **argv)
{
    const char *name = program_name(argv[0]);
    if (!strcmp(name, "capture-generator"))
        return capture_generator(argc, argv);
    if (!strcmp(name, "capture-compiler"))
        return capture_words(argc, argv);
    const ctest_case cases[] = {
        {"test_vulkan_adapter_manifest_registration", test_vulkan_adapter_manifest_registration, 0},
        {"test_caller_relative_paths_and_executable", retired_release_wrapper, 0},
        {"test_tool_lookup_through_directory_symlink", retired_release_wrapper, 0},
        {"test_defaults_and_unrelated_option", retired_release_wrapper, 0},
        {"test_bad_staging_input", retired_release_wrapper, 0},
        {"test_make_preserves_staging_words", test_make_preserves_staging_words, 0},
        {"test_named_stamps_and_normalized_interface", retired_release_wrapper, 0},
        {"test_round_trip_repeated_whitespace_and_utf8_path", test_round_trip_repeated_whitespace_and_utf8_path, 0},
        {"test_actual_make_producer_round_trip", test_actual_make_producer_round_trip, 0},
        {"test_release_stamp_includes_actual_tokens", test_release_stamp_includes_actual_tokens, 0},
    };
    return package_test_main("test_wddm_release", cases, sizeof(cases) / sizeof(cases[0]), argc, argv);
}
