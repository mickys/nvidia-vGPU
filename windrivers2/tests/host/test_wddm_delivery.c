/* SPDX-License-Identifier: MIT */
#define _GNU_SOURCE
#include <dirent.h>
#include <stddef.h>

#include "package-test.h"

#define MAKE_ARGS "make", "--no-print-directory", "-s", "-j2", "WINDOWS_TEST_RUNNER=/nonexistent"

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
int main(int argc, char **argv)
{
    const ctest_case cases[] = {
        {"test_trial_rejects_unsafe_paths_before_prerequisites", test_trial_rejects_unsafe_paths_before_prerequisites, 0},
        {"test_trial_receipt_uses_selected_package", test_trial_receipt_uses_selected_package, 0},
        {"test_trial_recipe_copies_and_checksums_record", test_trial_recipe_copies_and_checksums_record, 0},
    };
    return package_test_main("test_wddm_delivery", cases, sizeof(cases) / sizeof(cases[0]), argc, argv);
}
