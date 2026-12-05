/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int write_fixture(const char *name)
{
    FILE *file = fopen(name, "w");
    if (file == NULL)
        return 2;
    return fclose(file) == 0 ? 0 : 2;
}

int main(int argc, char **argv)
{
    if (argc < 2)
        return 2;
    const char *path = strrchr(argv[1], '/');
    const char *program = path ? path + 1 : argv[1];
    const char *reject = getenv("UMD_SWEEP_FAKE_REJECT");
    if (reject && strcmp(reject, program) == 0)
        return 1;
    if (strcmp(program, "hlsl_to_dxbc.exe") == 0)
        return argc == 7 ? write_fixture(argv[6]) : 2;
    if (strcmp(program, "compiler-abi-probe.exe") == 0)
        return argc >= 6 ? write_fixture(argv[4]) || write_fixture(argv[5]) : 2;
    if (strcmp(program, "tessellation_fixtures.exe") == 0)
        return write_fixture("hull.sph") || write_fixture("hull.code") ||
               write_fixture("domain.sph") || write_fixture("domain.code");
    if (argc >= 3 && strncmp(argv[2], "--array-sample-", 15) == 0 &&
        getenv("OSVGPU_TEST_ARRAY_SAMPLE") && getenv("OSVGPU_TEST_TILED_ARRAY"))
        puts("array sample=1 fake replay");
    return strncmp(program, "test_", 5) == 0 ? 0 : 2;
}
