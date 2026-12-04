/* SPDX-License-Identifier: MIT */
#define _GNU_SOURCE
#include <dirent.h>
#include <stddef.h>

#include "package-test.h"

#define REMOTE "C:\\\\ProgramData\\\\osvgpu"
#define MAKE_ARGS "make", "--no-print-directory", "-s", "-j4", "WINDOWS_TEST_RUNNER=/nonexistent"

static const char *const flat_files[] = {
    "osvgpu-install-wddm.exe", "osvgpu-wddm.cat", "osvgpu-wddm.inf", "osvgpu-wddm.sys", NULL,
};
static const char *const nested_files[] = {
    "osvgpu-install-wddm.exe", "osvgpu-wddm.cat", "osvgpu-wddm.inf", "osvgpu-wddm.sys",
    "wow64/umd32.dll", NULL,
};

static void hash_manifest(const char *directory, const char *const names[], const char *output)
{
    const char *argv[16] = {"sha256sum", "--"};
    size_t i = 0;
    for (; names[i]; ++i) {
        CHECK(i < sizeof(argv) / sizeof(argv[0]) - 3);
        argv[i + 2] = names[i];
    }
    CHECK(command(directory, argv, output, "hash.err") == 0);
}

static void test_trial_rejects_unsafe_paths_before_prerequisites(void)
{
    scratch_init("delivery-preflight");
    fixture_write("prerequisite.mk", "wddm-trial-package: trial-preflight-probe\n"
                  "trial-preflight-probe:\n\ttouch \"$(PT38_PROBE)\"\n");
    char fixture[PATH_MAX], marker_arg[PATH_MAX + 32];
    fixture_path(fixture, "prerequisite.mk");
    CHECK(snprintf(marker_arg, sizeof(marker_arg), "PT38_PROBE=%s/staging-started", scratch) > 0);
    const struct { const char *build, *package, *bad; } scenarios[] = {
        {"build", "trial media/osvgpu-wddm", "OSVGPU_PACKAGE_DIR"},
        {"trial build", "media/osvgpu-wddm", "BUILD"},
        {"build", "trial\"media/osvgpu-wddm", "OSVGPU_PACKAGE_DIR"},
    };
    for (size_t i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); ++i) {
        char build[PATH_MAX + 32], package[PATH_MAX + 32], expected[128];
        snprintf(build, sizeof(build), "BUILD=%s/%s", scratch, scenarios[i].build);
        snprintf(package, sizeof(package), "OSVGPU_PACKAGE_DIR=%s/%s", scratch, scenarios[i].package);
        snprintf(expected, sizeof(expected), "%s must be a nonempty path", scenarios[i].bad);
        const char *args[] = {MAKE_ARGS, "-f", fixture, "-f", "Makefile",
                              "wddm-trial-package", build, package, marker_arg, NULL};
        CHECK(command(ctest_root_dir, args, "make.out", "make.err") != 0);
        char *out = fixture_read("make.out"), *err = fixture_read("make.err");
        CHECKF(!*out && strstr(err, expected), "%s", err);
        free(out);
        free(err);
        DIR *dir = opendir(scratch);
        CHECK(dir);
        struct dirent *entry;
        while ((entry = readdir(dir))) {
            const char *name = entry->d_name;
            CHECKF(!strcmp(name, ".") || !strcmp(name, "..") || !strcmp(name, "prerequisite.mk") ||
                   !strcmp(name, "make.out") || !strcmp(name, "make.err"), "unexpected output %s", name);
        }
        CHECK(closedir(dir) == 0);
    }
}

static void test_trial_receipt_uses_selected_package(void)
{
    scratch_init("delivery-receipt");
    fixture_mkdir("osvgpu-wddm");
    fixture_mkdir("wddm");
    fixture_mkdir("build");
    fixture_write("osvgpu-wddm/osvgpu-wddm.inf", "DriverVer=11/27/2026,2026.11.27.9032\n");
    fixture_write("osvgpu-wddm/osvgpu-wddm.sys", "matched SYS");
    fixture_write("osvgpu-wddm/osvgpu-wddm.cat", "catalog");
    fixture_write("wddm/osvgpu-wddm.inf", "DriverVer=11/27/2026,2026.11.27.9031\n");
    fixture_write("wddm/osvgpu-wddm.sys", "stale SYS");
    fixture_write("build/select.exe", "selector");
    char selector[PATH_MAX], build[PATH_MAX + 32], package[PATH_MAX + 32];
    fixture_path(selector, "build/select.exe");
    snprintf(build, sizeof(build), "BUILD=%s/build", scratch);
    snprintf(package, sizeof(package), "OSVGPU_PACKAGE_DIR=%s/osvgpu-wddm", scratch);
    const char *args[] = {MAKE_ARGS, "-o", "wddm-package", "-o", selector,
                          "wddm-trial-package", build, package, NULL};
    const int status = command(ctest_root_dir, args, "make.out", "make.err");
    CHECKF(status == 0, "%s", fixture_read("make.err"));
    char *version = fixture_read("DRIVER-VER");
    CHECK(!strcmp(version, "11/27/2026,2026.11.27.9032\n"));
    free(version);
    const char *names[] = {"DRIVER-VER", "select.exe", "osvgpu-wddm/VULKAN-ICD-ARGV",
        "osvgpu-wddm/osvgpu-wddm.cat", "osvgpu-wddm/osvgpu-wddm.inf", "osvgpu-wddm/osvgpu-wddm.sys", NULL};
    hash_manifest(scratch, names, "expected");
    char *got = fixture_read("SHA256SUMS"), *expected = fixture_read("expected");
    CHECK(!strcmp(got, expected));
    free(got);
    free(expected);
}

static void test_trial_recipe_copies_and_checksums_record(void)
{
    char *makefile = ctest_read_file(ctest_path("Makefile"), NULL);
    char *target = strstr(makefile, "\nwddm-trial-package:");
    CHECK(target);
    char *recipe = strchr(target + 1, '\n');
    CHECK(recipe);
    *recipe = 0;
    CHECK(strstr(target, "$(BUILD)/vulkan-icd-argv.record"));
    char *next = strstr(recipe + 1, "\n$(BUILD)/select.exe:");
    CHECK(next);
    *next = 0;
    CHECK(strstr(recipe + 1, "VULKAN-ICD-ARGV"));
    CHECK(strstr(recipe + 1, "sha256sum DRIVER-VER select.exe \"$$package\"/*"));
    free(makefile);
}

/* This binary also acts as the only SSH executable visible to the guest CLI.
 * Stub QGA at the process boundary so the tested CLI still builds its real
 * commands and payloads, with no network access from the stub. */
static int fake_ssh(int argc, char **argv)
{
    const char *log_path = getenv("PT38_QGA_LOG");
    if (argc != 7 || !log_path || strcmp(argv[5], "edi") ||
        !strstr(argv[6], "--domain pt38-offline"))
        return 2;
    const char *request = argv[6];
    FILE *log = fopen(log_path, "a");
    if (!log || fprintf(log, "%s\n", request) < 0 || fclose(log))
        return 2;
    if (strstr(request, "\"execute\": \"guest-exec-status\"")) {
        const int fail = getenv("PT38_QGA_FAIL") != NULL;
        printf("{\"return\":{\"exited\":true,\"exitcode\":%d}}\n", fail);
    } else if (strstr(request, "\"execute\": \"guest-exec\"")) {
        puts("{\"return\":{\"pid\":1}}");
    } else if (strstr(request, "\"execute\": \"guest-file-open\"")) {
        puts("{\"return\":1}");
    } else if (strstr(request, "\"execute\": \"guest-file-write\"")) {
        const char key[] = "\"buf-b64\": \"";
        const char *start = strstr(request, key);
        if (!start)
            return 2;
        start += sizeof(key) - 1;
        const char *end = strchr(start, '"');
        if (!end || end == start || (end - start) % 4)
            return 2;
        const ptrdiff_t bytes = (end - start) / 4 * 3 - (end[-1] == '=') - (end[-2] == '=');
        printf("{\"return\":{\"count\":%td}}\n", bytes);
    } else if (strstr(request, "\"execute\": \"guest-file-close\"")) {
        puts("{\"return\":{}}");
    } else {
        return 2;
    }
    return 0;
}

static void manifest(void)
{
    char media[PATH_MAX];
    fixture_path(media, "media");
    hash_manifest(media, nested_files, "media/SHA256SUMS");
}

static void media(int nested, int with_manifest)
{
    scratch_init("delivery-media");
    fixture_mkdir("media");
    fixture_write("media/osvgpu-install-wddm.exe", flat_files[0]);
    fixture_write("media/osvgpu-wddm.cat", flat_files[1]);
    fixture_write("media/osvgpu-wddm.sys", flat_files[3]);
    fixture_write("media/osvgpu-wddm.inf", nested
                  ? "[Version]\nCatalogFile=osvgpu-wddm.cat\n[SourceDisksFiles]\nosvgpu-wddm.sys=1\numd32.dll=1,wow64\n"
                  : "[Version]\nCatalogFile=osvgpu-wddm.cat\n[SourceDisksFiles]\nosvgpu-wddm.sys=1\n");
    if (nested) {
        fixture_mkdir("media/wow64");
        fixture_write("media/wow64/umd32.dll", "x86");
    }
    if (with_manifest) {
        if (nested)
            manifest();
        else {
            char path[PATH_MAX];
            fixture_path(path, "media");
            hash_manifest(path, flat_files, "media/SHA256SUMS");
        }
    }

    /* Every invocation resolves ssh to the fixture before it can enter the CLI. */
    intercept("ssh");
    char path[PATH_MAX];
    fixture_path(path, "qga.log");
    CHECK(setenv("PT38_QGA_LOG", path, 1) == 0);
}

static int guest(const char *operation)
{
    char path[PATH_MAX];
    fixture_write("qga.log", "");
    fixture_path(path, "media");
    /* Start Python via the caller's toolchain, then give the guest CLI a
     * PATH containing just the fake ssh. A missing stub fails closed. */
    const char *args[] = {"python3", "-B", "-c",
        "import os, runpy, sys; os.environ['PATH'] = sys.argv.pop(1); "
        "sys.argv.pop(0); sys.path.insert(0, 'tools'); runpy.run_path(sys.argv[0], run_name='__main__')",
        scratch, "tools/w11_guest.py", operation, "pt38-offline", path, NULL};
    return command(ctest_root_dir, args, "guest.out", "guest.err");
}

static unsigned count(const char *text, const char *word)
{
    unsigned total = 0;
    for (; (text = strstr(text, word)); text += strlen(word))
        ++total;
    return total;
}

static void test_nested_paths_and_received_hashes(void)
{
    media(1, 1);
    char inf[PATH_MAX];
    fixture_path(inf, "media/osvgpu-wddm.inf");
    const char *args[] = {"python3", "-B", "tools/check_wddm_media.py", inf, NULL};
    CHECK(command(ctest_root_dir, args, "media.out", "media.err") == 0);
    char *media_result = fixture_read("media.out");
    CHECK(!strcmp(media_result, "Verified media for 4 INF and catalog files\n"));
    free(media_result);
    CHECKF(guest("push") == 0, "%s", fixture_read("guest.err"));
    char *log = fixture_read("qga.log");
    CHECK(strstr(log, REMOTE "\\\\wow64") && strstr(log, REMOTE "\\\\wow64\\\\umd32.dll"));
    CHECK(strstr(log, "wow64/umd32.dll") && strstr(log, "Get-FileHash"));
    char *hashes = fixture_read("media/SHA256SUMS");
    char *line = strstr(hashes, "  wow64/umd32.dll\n");
    CHECK(line && line - hashes >= 64);
    *line = 0;
    CHECK(strstr(log, line - 64));
    CHECK(count(log, "\"execute\": \"guest-exec\"") == 2);
    free(hashes);
    free(log);
}

static void test_flat_media_without_manifest(void)
{
    media(0, 0);
    CHECK(guest("push") == 0);
    char *log = fixture_read("qga.log");
    CHECK(count(log, "\"execute\": \"guest-file-open\"") == 4);
    CHECK(count(log, "\"execute\": \"guest-exec\"") == 1);
    free(log);
}

static void test_received_hash_failure_prevents_install(void)
{
    media(1, 1);
    CHECK(setenv("PT38_QGA_FAIL", "1", 1) == 0);
    CHECK(guest("install") != 0);
    char *log = fixture_read("qga.log"), *error = fixture_read("guest.err");
    CHECK(strstr(error, "staging verification failed"));
    CHECK(count(log, "\"execute\": \"guest-exec\"") == 1);
    CHECK(!strstr(log, REMOTE "\\\\osvgpu-install-wddm.exe"));
    free(log);
    free(error);
}

static void test_install_checks_hashes_first(void)
{
    media(1, 1);
    CHECK(guest("install") == 0);
    char *log = fixture_read("qga.log");
    char *hash = strstr(log, "Get-FileHash");
    CHECK(hash && strstr(hash, REMOTE "\\\\osvgpu-install-wddm.exe"));
    CHECK(count(log, "\"execute\": \"guest-exec\"") == 2);
    free(log);
}

static void reject(const char *message)
{
    CHECK(guest("push") != 0);
    char *log = fixture_read("qga.log"), *error = fixture_read("guest.err");
    CHECKF(!*log && strstr(error, message), "%s", error);
    free(log);
    free(error);
}

static void test_matched_markers_require_inf_before_transfer(void)
{
    for (int scenario = 0; scenario < 3; ++scenario) {
        media(scenario != 2, scenario != 1);
        char path[PATH_MAX];
        fixture_path(path, "media/osvgpu-wddm.inf");
        CHECK(unlink(path) == 0);
        reject("matched media requires a regular osvgpu-wddm.inf");
    }
}

static void test_nested_requires_manifest(void)
{
    media(1, 0);
    reject("expected a regular SHA256SUMS");
}

static void test_nested_hash_mismatch(void)
{
    media(1, 1);
    fixture_write("media/wow64/umd32.dll", "corrupt");
    reject("SHA-256 mismatch: wow64/umd32.dll");
}

static void test_flattened_nested_file(void)
{
    media(1, 1);
    char nested[PATH_MAX], flat[PATH_MAX];
    fixture_path(nested, "media/wow64/umd32.dll");
    fixture_path(flat, "media/umd32.dll");
    CHECK(rename(nested, flat) == 0);
    reject("media layout mismatch");
}

static void test_unexpected_nested_file_even_when_listed(void)
{
    media(1, 1);
    fixture_write("media/wow64/extra.dll", "");
    char path[PATH_MAX];
    fixture_path(path, "media");
    const char *files[] = {flat_files[0], flat_files[1], flat_files[2], flat_files[3],
                           "wow64/extra.dll", "wow64/umd32.dll", NULL};
    hash_manifest(path, files, "media/SHA256SUMS");
    reject("unexpected=['wow64/extra.dll']");
}

static void test_unlisted_top_level_file(void)
{
    media(1, 1);
    fixture_write("media/extra.dll", "");
    reject("unexpected=['extra.dll']");
}

static void test_disk_case_collision(void)
{
    media(1, 1);
    fixture_write("media/wow64/UMD32.DLL", "");
    reject("case-insensitive media collision");
}

static void append_manifest(const char *valid, const char *name)
{
    char path[PATH_MAX];
    fixture_path(path, "media/SHA256SUMS");
    FILE *file = fopen(path, "w");
    CHECK(file && fprintf(file, "%s%064d  %s\n", valid, 0, name) > 0 && fclose(file) == 0);
}

static void test_manifest_case_collision(void)
{
    media(1, 1);
    char *valid = fixture_read("media/SHA256SUMS");
    append_manifest(valid, "wow64/UMD32.DLL");
    free(valid);
    reject("case-insensitive media collision");
}

static void test_path_aliases_and_traversal(void)
{
    media(1, 1);
    const char *aliases[] = {"../bad", "wow64/../bad", "/bad", "wow64\\bad", "bad:ads", "bad."};
    char *valid = fixture_read("media/SHA256SUMS");
    for (size_t i = 0; i < sizeof(aliases) / sizeof(aliases[0]); ++i) {
        append_manifest(valid, aliases[i]);
        reject("invalid media");
    }
    free(valid);
}

static void test_symlink_payload(void)
{
    media(1, 1);
    char path[PATH_MAX];
    fixture_path(path, "media/wow64/umd32.dll");
    CHECK(unlink(path) == 0 && symlink("../osvgpu-wddm.sys", path) == 0);
    reject("expected a regular media file");
}

int main(int argc, char **argv)
{
    if (!strcmp(program_name(argv[0]), "ssh"))
        return fake_ssh(argc, argv);
    const ctest_case cases[] = {
        {"test_trial_rejects_unsafe_paths_before_prerequisites", test_trial_rejects_unsafe_paths_before_prerequisites, 0},
        {"test_trial_receipt_uses_selected_package", test_trial_receipt_uses_selected_package, 0},
        {"test_nested_paths_and_received_hashes", test_nested_paths_and_received_hashes, 0},
        {"test_flat_media_without_manifest", test_flat_media_without_manifest, 0},
        {"test_received_hash_failure_prevents_install", test_received_hash_failure_prevents_install, 0},
        {"test_install_checks_hashes_first", test_install_checks_hashes_first, 0},
        {"test_matched_markers_require_inf_before_transfer", test_matched_markers_require_inf_before_transfer, 0},
        {"test_nested_requires_manifest", test_nested_requires_manifest, 0},
        {"test_nested_hash_mismatch", test_nested_hash_mismatch, 0},
        {"test_flattened_nested_file", test_flattened_nested_file, 0},
        {"test_unexpected_nested_file_even_when_listed", test_unexpected_nested_file_even_when_listed, 0},
        {"test_unlisted_top_level_file", test_unlisted_top_level_file, 0},
        {"test_disk_case_collision", test_disk_case_collision, 0},
        {"test_manifest_case_collision", test_manifest_case_collision, 0},
        {"test_path_aliases_and_traversal", test_path_aliases_and_traversal, 0},
        {"test_symlink_payload", test_symlink_payload, 0},
        {"test_trial_recipe_copies_and_checksums_record", test_trial_recipe_copies_and_checksums_record, 0},
    };
    return package_test_main("test_wddm_delivery", cases, sizeof(cases) / sizeof(cases[0]), argc, argv);
}
