/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_PACKAGE_TEST_H
#define OSVGPU_PACKAGE_TEST_H

#include <ftw.h>
#include <limits.h>
#include <sys/stat.h>

#include "ctest.h"

static char scratch[PATH_MAX];
static char scratch_root[PATH_MAX];

static inline int scratch_remove_entry(const char *path, const struct stat *info,
                                       int type, struct FTW *walk)
{
    (void)info;
    (void)type;
    (void)walk;
    return remove(path);
}

static inline int package_test_main(const char *suite, const ctest_case *cases,
                                    size_t count, int argc, char **argv)
{
    const char *parent = getenv("TMPDIR");
    if (parent && parent[0] == '/') {
        int size = snprintf(scratch_root, sizeof(scratch_root), "%s/%s.XXXXXX", parent, suite);
        CHECK(size >= 0 && (size_t)size < sizeof(scratch_root));
        CHECKF(mkdtemp(scratch_root), "mkdtemp: %s", strerror(errno));
    }

    int result = ctest_main(suite, cases, count, argc, argv);
    if (result == 2 && scratch_root[0] && rmdir(scratch_root) == 0)
        return result;
    if (result != 0 && scratch_root[0]) {
        fprintf(stderr, "%s: kept scratch directory %s\n", suite, scratch_root);
        return result;
    }
    /* After the cases pass, remove their scratch files without following symlinks. */
    if (scratch_root[0] && nftw(scratch_root, scratch_remove_entry, 16, FTW_DEPTH | FTW_PHYS) != 0) {
        fprintf(stderr, "cannot remove scratch directory %s: %s\n", scratch_root, strerror(errno));
        return 1;
    }
    return result;
}

static inline void scratch_init(const char *suite)
{
    /* The isolated gate provides a private temporary directory. */
    CHECKF(scratch_root[0], "TMPDIR must be an absolute directory");
    int size = snprintf(scratch, sizeof(scratch), "%s/%s.XXXXXX", scratch_root, suite);
    CHECK(size >= 0 && (size_t)size < sizeof(scratch));
    CHECKF(mkdtemp(scratch), "mkdtemp: %s", strerror(errno));
}

static inline void fixture_path(char dest[PATH_MAX], const char *name)
{
    int size = snprintf(dest, PATH_MAX, "%s/%s", scratch, name);
    CHECK(size >= 0 && size < PATH_MAX);
}

static inline void fixture_write(const char *name, const char *data)
{
    char path[PATH_MAX];
    fixture_path(path, name);
    FILE *file = fopen(path, "wb");
    CHECKF(file, "%.180s: %s", path, strerror(errno));
    CHECK(fputs(data, file) >= 0 && fclose(file) == 0);
}

static inline char *fixture_read(const char *name)
{
    char path[PATH_MAX];
    fixture_path(path, name);
    return ctest_read_file(path, NULL);
}

static inline void fixture_mkdir(const char *name)
{
    char path[PATH_MAX];
    fixture_path(path, name);
    CHECK(mkdir(path, 0700) == 0);
}

static inline int command(const char *cwd, const char *const argv[],
                          const char *output, const char *error)
{
    char stdout_path[PATH_MAX], stderr_path[PATH_MAX];
    fixture_path(stdout_path, output);
    fixture_path(stderr_path, error);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        const int out = open(stdout_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        const int err = open(stderr_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (out < 0 || err < 0 || dup2(out, STDOUT_FILENO) < 0 ||
            dup2(err, STDERR_FILENO) < 0 || chdir(cwd) != 0)
            _exit(125);
        close(out);
        close(err);
        if (setenv("PYTHONDONTWRITEBYTECODE", "1", 1) != 0)
            _exit(125);
        unsetenv("MAKEFLAGS");
        unsetenv("MFLAGS");
        unsetenv("MAKEOVERRIDES");
        execvp(argv[0], (char *const *)argv);
        perror(argv[0]);
        _exit(127);
    }
    int status;
    pid_t result;
    do {
        result = waitpid(pid, &status, 0);
    } while (result < 0 && errno == EINTR);
    CHECK(result == pid && WIFEXITED(status));
    CHECKF(WEXITSTATUS(status) < 125, "%s failed to run (%d)", argv[0], WEXITSTATUS(status));
    return WEXITSTATUS(status);
}

static inline void intercept(const char *name)
{
    char path[PATH_MAX], bin_path[PATH_MAX];
    fixture_path(path, name);
    char self[PATH_MAX];
    ssize_t length = readlink("/proc/self/exe", self, sizeof(self) - 1);
    CHECK(length > 0 && (size_t)length < sizeof(self) - 1);
    self[length] = 0;
    CHECK(symlink(self, path) == 0);
    const char *previous = getenv("PATH");
    int size = snprintf(bin_path, sizeof(bin_path), "%s:%s", scratch, previous ? previous : "");
    CHECK(size >= 0 && (size_t)size < sizeof(bin_path));
    CHECK(setenv("PATH", bin_path, 1) == 0);
}

static inline const char *program_name(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

#endif
