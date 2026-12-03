/* SPDX-License-Identifier: MIT */
/* Regression probe for the runner deadline and optional helper reuse. */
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

int main(int argc, char **argv)
{
    const ctest_case cases[] = {
        {"blocks_alarm", blocks_alarm, 1},
        {"follows_timeout", follows_timeout, 1},
    };
    return ctest_main("deadline_probe", cases, sizeof(cases) / sizeof(*cases), argc, argv);
}
