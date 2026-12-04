/* SPDX-License-Identifier: MIT */
#define _POSIX_C_SOURCE 200809L
#include "ctest.h"

int ctest_report_fd = -1;
const char *ctest_root_dir = ".";

void ctest_fail(const char *format, ...)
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
