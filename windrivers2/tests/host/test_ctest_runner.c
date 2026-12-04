/* SPDX-License-Identifier: MIT */
/* Run the runner probes without exposing inner results. */
#include <fcntl.h>
#include <sys/prctl.h>

#include "fakewdk.h"
#include "ctest.h"

static void leaves_child(void)
{
    const pid_t child = fork();
    CHECK(child >= 0);
    if (child == 0) {
        sleep(3); /* Bound the lifetime even under a broken runner. */
        _exit(0);
    }
}

static void blocks_alarm(void)
{
    sigset_t blocked;
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGALRM);
    CHECK(sigprocmask(SIG_BLOCK, &blocked, NULL) == 0);
    leaves_child();
    sleep(4);
}

static void killed_by_signal(void)
{
    raise(SIGKILL);
}

static void leaves_child_on_failure(void)
{
    leaves_child();
    ctest_fail("intentional failure");
}

static void report_fake_fatal(const char *message)
{
    ctest_fail("%s", message);
}

static void registry_write_above_passive(void)
{
    FAST_MUTEX mutex;
    HANDLE key;
    UNICODE_STRING name;
    ULONG value = 1;

    fake_reset();
    fake_fatal_hook = report_fake_fatal;
    CHECK(ZwOpenKey(&key, 0, NULL) == STATUS_SUCCESS);
    RtlInitUnicodeString(&name, L"TestValue");
    fake_fault_always(FAKE_FAULT_REGISTRY_SET);
    CHECK(ZwSetValueKey(key, &name, 0, REG_DWORD, &value, sizeof(value)) ==
          STATUS_ACCESS_DENIED);
    ExInitializeFastMutex(&mutex);
    ExAcquireFastMutex(&mutex);
    (void)ZwSetValueKey(key, &name, 0, REG_DWORD, &value, sizeof(value));
}

static void probe_suite(const ctest_case *cases, size_t count, int expected_status,
                        const char *report, int has_descendant)
{
    int output[2];
    if (has_descendant)
        CHECK(prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) == 0);
    CHECK(pipe(output) == 0);
    const pid_t runner = fork();
    CHECK(runner >= 0);
    if (runner == 0) {
        close(output[0]);
        CHECK(dup2(output[1], STDOUT_FILENO) >= 0);
        close(output[1]);
        /* Sanitizer diagnostics on stderr can grow with the executable path. */
        const int null_fd = open("/dev/null", O_WRONLY);
        CHECK(null_fd >= 0);
        CHECK(dup2(null_fd, STDERR_FILENO) >= 0);
        if (null_fd != STDERR_FILENO)
            close(null_fd);
        char *args[] = {"inner", NULL};
        const int result = ctest_main("inner", cases, count, 1, args);
        fflush(NULL);
        _exit(result);
    }
    close(output[1]);
    char captured[4096];
    size_t used = 0;
    for (;;) {
        CHECK(used < sizeof(captured) - 1);
        const ssize_t count = read(output[0], captured + used, sizeof(captured) - used - 1);
        if (count < 0 && errno == EINTR)
            continue;
        CHECK(count >= 0);
        if (count == 0)
            break;
        used += (size_t)count;
    }
    captured[used] = '\0';
    close(output[0]);

    int status;
    CHECK(waitpid(runner, &status, 0) == runner);
    CHECKF(WIFEXITED(status) && WEXITSTATUS(status) == expected_status,
           "unexpected inner verdict: %.200s", captured);
    if (has_descendant) {
        CHECK(waitpid(-1, &status, 0) > 0);
        CHECKF(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL,
               "runner did not kill the descendant");
    }
    CHECK(waitpid(-1, &status, WNOHANG) == -1 && errno == ECHILD);
    CHECKF(strstr(captured, report) != NULL, "inner report: %.200s", captured);
}

static void probe(void (*run)(void), int passed, const char *report,
                  int has_descendant)
{
    probe_suite(&(const ctest_case){"inner", run, 1}, 1, !passed, report, has_descendant);
}

static void no_leak(void)
{
}

static void leak_page(void)
{
    /* Keep the allocation observable to the compiler, then drop its address. */
    void *volatile page = malloc(4096);
    CHECK(page != NULL);
    memset(page, 0x5a, 4096);
    page = NULL;
}

static void test_leak_after_first_case(void)
{
    const ctest_case cases[] = {
        {"first", no_leak, 1},
        {"later", leak_page, 1},
    };
    probe_suite(cases, sizeof(cases) / sizeof(*cases), 1,
                "CASE later FAIL LeakSanitizer detected a leak\n"
                "SUITE inner total=2 passed=1 failed=1\n", 0);
}

static void test_timeout(void)
{
    probe(blocks_alarm, 0, "CASE inner FAIL timed out after 1 s\n", 1);
}

static void test_signal(void)
{
    char report[64];
    snprintf(report, sizeof(report), "CASE inner FAIL killed by signal %d (", SIGKILL);
    probe(killed_by_signal, 0, report, 0);
}

static void test_cleanup_after_pass(void)
{
    probe(leaves_child, 1, "CASE inner PASS\n", 1);
}

static void test_cleanup_after_failure(void)
{
    probe(leaves_child_on_failure, 0, "CASE inner FAIL intentional failure\n", 1);
}

static void test_registry_irql_before_fault(void)
{
    probe(registry_write_above_passive, 0,
          "CASE inner FAIL ZwSetValueKey above PASSIVE_LEVEL\n", 0);
}

int main(int argc, char **argv)
{
    const ctest_case cases[] = {
        {"test_timeout", test_timeout, 8},
        {"test_signal", test_signal, 8},
        {"test_cleanup_after_pass", test_cleanup_after_pass, 8},
        {"test_cleanup_after_failure", test_cleanup_after_failure, 8},
        {"test_registry_irql_before_fault", test_registry_irql_before_fault, 8},
        {"test_leak_after_first_case", test_leak_after_first_case, 8},
    };
    return ctest_main("test_ctest_runner", cases, sizeof(cases) / sizeof(*cases), argc, argv);
}
