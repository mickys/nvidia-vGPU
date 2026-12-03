/* SPDX-License-Identifier: MIT */
/* A minimal case runner for host tests (card PT-37). It prints the result
 * format the gate reads (DESIGN §6.4, results = "rounds-ctest"):
 *
 *     CASE <name> PASS
 *     CASE <name> FAIL <one-line reason>
 *     SUITE <suite> total=<n> passed=<n> failed=<n>
 *
 * Each case runs in its own forked process, so a crash, an abort, a fake
 * kernel bug-check (fake_fatal) or a timeout fails that case alone and no
 * state carries from one case to the next. The process exits 0 only when every
 * selected case passed.
 *
 * Options: --list prints the case names; --case NAME runs only that case
 * (repeatable); --root DIR is where ctest_path() resolves repository paths
 * (default: the current directory, which make sets to windrivers2).
 *
 * Header-only: include it in exactly one translation unit per binary. */
#ifndef OSVGPU_CTEST_H
#define OSVGPU_CTEST_H

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <sanitizer/lsan_interface.h>

typedef struct ctest_case {
    const char *name;
    void (*run)(void);
    unsigned timeout_seconds; /* 0: CTEST_DEFAULT_TIMEOUT */
} ctest_case;

#ifndef CTEST_DEFAULT_TIMEOUT
#define CTEST_DEFAULT_TIMEOUT 120u
#endif

static int ctest_report_fd = -1;
static const char *ctest_root_dir = ".";

/* Fail the running case with a printf-style reason; does not return. */
static void ctest_fail(const char *format, ...) __attribute__((format(printf, 1, 2), noreturn, unused));
static void ctest_fail(const char *format, ...)
{
    char reason[400];
    va_list args;
    va_start(args, format);
    int n = vsnprintf(reason, sizeof(reason), format, args);
    va_end(args);
    if (n < 0)
        n = 0;
    if ((size_t)n >= sizeof(reason))
        n = (int)sizeof(reason) - 1;
    if (ctest_report_fd >= 0)
        (void)!write(ctest_report_fd, reason, (size_t)n);
    else
        fprintf(stderr, "%s\n", reason);
    _exit(1);
}

#define CTEST_STR2(x) #x
#define CTEST_STR(x) CTEST_STR2(x)
/* Fail the case unless expr holds; the reason names the file, line and expr. */
#define CHECK(expr) \
    do { \
        if (!(expr)) \
            ctest_fail("%s:%d: %s", __FILE__, __LINE__, #expr); \
    } while (0)
/* As CHECK, with a printf-style explanation. */
#define CHECKF(expr, ...) \
    do { \
        if (!(expr)) { \
            char ctest_detail_[300]; \
            snprintf(ctest_detail_, sizeof(ctest_detail_), __VA_ARGS__); \
            ctest_fail("%s:%d: %s (%s)", __FILE__, __LINE__, #expr, ctest_detail_); \
        } \
    } while (0)

/* A repository path under --root, in a static buffer that the next call reuses. */
static inline const char *ctest_path(const char *relative)
{
    static char path[4096];
    snprintf(path, sizeof(path), "%s/%s", ctest_root_dir, relative);
    return path;
}

/* Read a whole file into a NUL-terminated heap buffer; fails the case if it
 * cannot. */
static inline char *ctest_read_file(const char *path, size_t *bytes)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        ctest_fail("cannot open %s: %s", path, strerror(errno));
    size_t capacity = 1u << 16, used = 0;
    char *data = malloc(capacity);
    for (;;) {
        if (!data)
            ctest_fail("out of memory reading %s", path);
        used += fread(data + used, 1, capacity - used - 1u, file);
        if (used < capacity - 1u)
            break;
        capacity *= 2u;
        data = realloc(data, capacity);
    }
    data[used] = 0;
    fclose(file);
    if (bytes)
        *bytes = used;
    return data;
}

/* The reason a child left, flattened to one printable line. */
static void ctest_sanitize(char *text)
{
    for (char *p = text; *p; ++p)
        if (*p == '\n' || *p == '\r' || (unsigned char)*p < 0x20)
            *p = ' ';
}

static int ctest_run_case(const ctest_case *test)
{
    int pipe_fds[2];
    char reason[512] = "";
    struct timespec deadline, now;
    const unsigned timeout = test->timeout_seconds ? test->timeout_seconds : CTEST_DEFAULT_TIMEOUT;
    int status;
    pid_t waited;
    int timed_out = 0;

    if (clock_gettime(CLOCK_MONOTONIC, &deadline) < 0) {
        printf("CASE %s FAIL runner could not read the clock\n", test->name);
        return 0;
    }
    deadline.tv_sec += timeout;

    fflush(NULL);
    if (pipe(pipe_fds) != 0) {
        printf("CASE %s FAIL runner could not create a pipe\n", test->name);
        return 0;
    }
    if (fcntl(pipe_fds[0], F_SETFL, O_NONBLOCK) < 0) {
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        printf("CASE %s FAIL runner could not configure the report pipe\n", test->name);
        return 0;
    }
    const pid_t child = fork();
    if (child < 0) {
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        printf("CASE %s FAIL runner could not fork\n", test->name);
        return 0;
    }
    if (child == 0) {
        close(pipe_fds[0]);
        ctest_report_fd = pipe_fds[1];
        if (setpgid(0, 0) < 0)
            ctest_fail("runner could not create the case process group");
        /* Keep stdout for the result lines; diagnostics go to stderr. */
        if (dup2(STDERR_FILENO, STDOUT_FILENO) < 0)
            _exit(1);
        test->run();
        /* _exit bypasses the sanitizer's normal process-exit check. */
        if (__lsan_do_recoverable_leak_check())
            ctest_fail("LeakSanitizer detected a leak");
        fflush(NULL);
        _exit(0);
    }
    close(pipe_fds[1]);
    /* Establish the group even if the child has not yet been scheduled. The
     * child also establishes it before running any test code. */
    (void)setpgid(child, child);
    for (;;) {
        siginfo_t info = {0};
        if (waitid(P_PID, child, &info, WEXITED | WNOHANG | WNOWAIT) < 0) {
            if (errno == EINTR)
                continue;
            waited = -1;
            break;
        }
        if (info.si_pid == 0 &&
            (clock_gettime(CLOCK_MONOTONIC, &now) < 0 ||
             now.tv_sec > deadline.tv_sec ||
             (now.tv_sec == deadline.tv_sec && now.tv_nsec >= deadline.tv_nsec))) {
            timed_out = 1;
        }
        if (info.si_pid != 0 || timed_out) {
            /* Keep the leader unreaped until after killing its group. The
             * descendants can otherwise outlive a successful case and keep
             * the suite's output pipes open. The pinned PID prevents reuse. */
            (void)kill(-child, SIGKILL);
            if (timed_out)
                (void)kill(child, SIGKILL); /* Covers failed group setup. */
            do {
                waited = waitpid(child, &status, 0);
            } while (waited < 0 && errno == EINTR);
            break;
        }
        nanosleep(&(const struct timespec){.tv_nsec = 10000000}, NULL);
    }

    /* Each failure report fits in an atomic pipe write. Never wait for EOF:
     * a descendant may still hold the writing end. */
    ssize_t used;
    do {
        used = read(pipe_fds[0], reason, sizeof(reason) - 1u);
    } while (used < 0 && errno == EINTR);
    close(pipe_fds[0]);
    if (timed_out) {
        snprintf(reason, sizeof(reason), "timed out after %u s", timeout);
    } else if (waited != child) {
        snprintf(reason, sizeof(reason), "runner could not wait for case");
    } else if (used > 0) {
        reason[used] = 0;
    } else if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        printf("CASE %s PASS\n", test->name);
        return 1;
    } else if (WIFSIGNALED(status)) {
        snprintf(reason, sizeof(reason), "killed by signal %d (%s)", WTERMSIG(status),
                 strsignal(WTERMSIG(status)));
    } else {
        snprintf(reason, sizeof(reason), "exited with status %d", WEXITSTATUS(status));
    }
    ctest_sanitize(reason);
    printf("CASE %s FAIL %s\n", test->name, reason);
    return 0;
}

static int ctest_main(const char *suite, const ctest_case *cases, size_t count, int argc,
                      char **argv)
{
    int list = 0;
    size_t selected = 0, total = 0, passed = 0;
    /* Compact the selected names into the already parsed part of argv. */
    char **only = argv + 1;

    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--list")) {
            list = 1;
        } else if (!strcmp(argv[i], "--case") && i + 1 < argc) {
            only[selected++] = argv[++i];
        } else if (!strcmp(argv[i], "--root") && i + 1 < argc) {
            ctest_root_dir = argv[++i];
        } else {
            fprintf(stderr, "usage: %s [--list] [--case NAME]... [--root DIR]\n", argv[0]);
            return 2;
        }
    }
    for (size_t s = 0; s < selected; ++s) {
        size_t c = 0;
        while (c < count && strcmp(cases[c].name, only[s]))
            ++c;
        if (c == count) {
            fprintf(stderr, "%s: no case named %s\n", suite, only[s]);
            return 2;
        }
    }
    for (size_t c = 0; c < count; ++c) {
        int wanted = selected == 0;
        for (size_t s = 0; s < selected && !wanted; ++s)
            wanted = !strcmp(cases[c].name, only[s]);
        if (!wanted)
            continue;
        if (list) {
            printf("%s\n", cases[c].name);
            continue;
        }
        ++total;
        passed += (size_t)ctest_run_case(&cases[c]);
        fflush(stdout);
    }
    if (list)
        return 0;
    printf("SUITE %s total=%zu passed=%zu failed=%zu\n", suite, total, passed, total - passed);
    return passed == total ? 0 : 1;
}

#endif
