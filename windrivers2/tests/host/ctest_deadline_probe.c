/* SPDX-License-Identifier: MIT */
/* Regression probe for the runner deadline and descendant cleanup. */
#include <poll.h>
#include <sys/prctl.h>

#include "ctest.h"

static void blocks_alarm(void)
{
    sigset_t blocked;
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGALRM);
    if (sigprocmask(SIG_BLOCK, &blocked, NULL) < 0)
        _exit(2);
    /* Both processes stay in the case group and inherit its report pipe. */
    pid_t descendant = fork();
    if (descendant < 0)
        _exit(2);
    if (descendant > 0) {
        fprintf(stderr, "descendant=%ld\n", (long)descendant);
        fflush(stderr);
    }
    for (;;)
        pause();
}

static void follows_timeout(void) {}

static void leaves_child(void)
{
    const pid_t child = fork();
    CHECK(child >= 0);
    if (child == 0) {
        sleep(3); /* Bound the lifetime even under a broken runner. */
        _exit(0);
    }
}

static const ctest_case cases[] = {
    {"blocks_alarm", blocks_alarm, 1},
    {"follows_timeout", follows_timeout, 1},
    {"leaves_child", leaves_child, 1},
};

static int check_cleanup(void)
{
    int output[2];
    CHECK(prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) == 0);
    CHECK(pipe(output) == 0);
    const pid_t runner = fork();
    CHECK(runner >= 0);
    if (runner == 0) {
        close(output[0]);
        CHECK(dup2(output[1], STDERR_FILENO) >= 0);
        close(output[1]);
        char *argv[] = {"deadline_probe", "--case", "leaves_child", NULL};
        exit(ctest_main("deadline_probe", cases, sizeof(cases) / sizeof(*cases), 3, argv));
    }
    close(output[1]);

    /* There is no stderr on success. A descendant holding it open prevents
     * EOF even if the runner has already printed its suite result. */
    struct pollfd read_end = {.fd = output[0], .events = POLLIN};
    const int ready = poll(&read_end, 1, 1500);
    close(output[0]);
    int runner_status, descendant_status;
    CHECK(waitpid(runner, &runner_status, 0) == runner);
    CHECK(waitpid(-1, &descendant_status, 0) > 0);
    int status;
    CHECK(waitpid(-1, &status, WNOHANG) == -1 && errno == ECHILD);
    CHECKF(ready == 1 && read_end.revents == POLLHUP, "stderr did not close promptly");
    CHECK(WIFEXITED(runner_status) && WEXITSTATUS(runner_status) == 0);
    CHECK(WIFSIGNALED(descendant_status) && WTERMSIG(descendant_status) == SIGKILL);
    puts("Successful case closed stderr and left no live descendants");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--check-cleanup"))
        return check_cleanup();
    return ctest_main("deadline_probe", cases, sizeof(cases) / sizeof(*cases), argc, argv);
}
