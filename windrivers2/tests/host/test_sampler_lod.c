/* SPDX-License-Identifier: MIT */
#include "ctest.h"

/* Share the boundary vectors and independent quantization oracle. */
#define main run_sampler_lod_vectors
#include "../test_sampler_lod.c"
#undef main

static void test_sampler_lod(void)
{
    CHECK(run_sampler_lod_vectors() == 0);
}

int main(int argc, char **argv)
{
    const ctest_case cases[] = {{"test_sampler_lod", test_sampler_lod, 0}};
    return ctest_main("test_sampler_lod", cases, sizeof(cases) / sizeof(*cases), argc, argv);
}
