/* SPDX-License-Identifier: MIT */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <regex.h>

#include "ctest.h"
#include "test_umd_sweep_cases.h"

#define NAME(binary) #binary,
static const char *const binaries[] = { UMD_PLAIN(NAME) UMD_SPECIAL(NAME) };
#undef NAME
#define MODE(id, mode, kind) mode,
static const char *const modes[] = { UMD_MODES(MODE) };
#undef MODE

#define COUNT(array) (sizeof(array) / sizeof((array)[0]))

static size_t lookup(const char *text, size_t length, const char *const *names, size_t count)
{
    size_t i = 0;
    while (i < count && (strlen(names[i]) != length || memcmp(names[i], text, length)))
        ++i;
    return i;
}

static void scan(const char *file, const regex_t *pattern, const char *const *names,
                 size_t count, int *seen, const char *description)
{
    char *data = ctest_read_file(ctest_path(file), NULL);
    const char *cursor = data;
    regmatch_t match[2];
    int result;

    while ((result = regexec(pattern, cursor, COUNT(match), match, 0)) == 0) {
        size_t length = (size_t)(match[1].rm_eo - match[1].rm_so);
        const char *name = cursor + match[1].rm_so;
        size_t index = lookup(name, length, names, count);
        CHECKF(index < count, "%s %.*s is not in the sweep", description, (int)length, name);
        seen[index] = 1;
        cursor += match[0].rm_eo;
    }
    CHECK(result == REG_NOMATCH);
    free(data);
}

static void scan_rules(const char *directory, const regex_t *pattern, int *seen)
{
    DIR *dir = opendir(ctest_path(directory));
    CHECKF(dir, "cannot open %s: %s", directory, strerror(errno));
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            CHECK(errno == 0);
            break;
        }
        size_t length = strlen(entry->d_name);
        if (length <= 3 || strcmp(entry->d_name + length - 3, ".mk"))
            continue;
        char path[512];
        int written = snprintf(path, sizeof(path), "%s/%s", directory, entry->d_name);
        CHECK(written >= 0 && (size_t)written < sizeof(path));
        scan(path, pattern, binaries, COUNT(binaries), seen, "test binary");
    }
    CHECK(closedir(dir) == 0);
}

static void test_binaries(void)
{
    regex_t pattern;
    int seen[COUNT(binaries)] = {0};
    CHECK(regcomp(&pattern, "\\$\\(BUILD\\)/(test_umd_[a-z0-9_]+)\\.exe", REG_EXTENDED) == 0);
    scan("Makefile", &pattern, binaries, COUNT(binaries), seen, "test binary");
    scan_rules("tests/gl_rules", &pattern, seen);
    scan_rules("mk/tests", &pattern, seen);
    regfree(&pattern);
    for (size_t i = 0; i < COUNT(binaries); ++i)
        CHECKF(seen[i], "sweep lists %s, which no rule builds", binaries[i]);
}

static void test_sources(void)
{
    DIR *dir = opendir(ctest_path("tests"));
    CHECK(dir);
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            CHECK(errno == 0);
            break;
        }
        const char *name = entry->d_name;
        const char *suffix = strrchr(name, '.');
        if (strncmp(name, "test_umd_", 9) || !strstr(name, ".c"))
            continue;
        size_t length = (size_t)(suffix - name);
        CHECKF(lookup(name, length, binaries, COUNT(binaries)) < COUNT(binaries),
               "test source %.*s is not in the sweep", (int)length, name);
    }
    CHECK(closedir(dir) == 0);
}

static void test_draw_modes(void)
{
    regex_t pattern;
    int seen[COUNT(modes)] = {0};
    CHECK(regcomp(&pattern, "strcmp\\(argv\\[1\\], \"(--[a-z0-9.-]+)\"\\)", REG_EXTENDED) == 0);
    scan("tests/test_umd_draw.c", &pattern, modes, COUNT(modes), seen, "test_umd_draw mode");
    regfree(&pattern);
    for (size_t i = 0; i < COUNT(modes); ++i)
        CHECKF(seen[i], "sweep lists %s, which test_umd_draw does not take", modes[i]);
}

int main(int argc, char **argv)
{
    const ctest_case cases[] = {
        { "test_binaries", test_binaries, 10 },
        { "test_sources", test_sources, 10 },
        { "test_draw_modes", test_draw_modes, 10 },
    };
    return ctest_main("run_umd_sweep", cases, COUNT(cases), argc, argv);
}
