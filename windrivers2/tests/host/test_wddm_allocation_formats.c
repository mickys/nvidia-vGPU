/* SPDX-License-Identifier: MIT */
#include "ctest.h"

void test_paging(void);
void test_gpummu_residency(void);
void allocation_program_case(void);
void verified_triangle_case(void);
void allocation_backing_case_base(void);
void allocation_backing_case_optional(void);
void allocation_formats_case_base(void);
void allocation_formats_case_optional(void);
void allocation_formats_case_backing(void);
void allocation_formats_case_render(void);
void allocation_formats_case_large(void);
void render_target_case_base(void);
void render_target_case_optional(void);
void render_target_case_backing(void);
void render_target_case_render(void);
void render_target_case_large(void);

static void test_backing_and_residency_flags(void)
{
    allocation_backing_case_base();
    allocation_backing_case_optional();
    test_gpummu_residency();
}

static void test_allocation_formats(void)
{
    allocation_formats_case_base();
    allocation_formats_case_optional();
    allocation_formats_case_backing();
    allocation_formats_case_render();
    allocation_formats_case_large();
}

static void test_render_target_admission(void)
{
    render_target_case_base();
    render_target_case_optional();
    render_target_case_backing();
    render_target_case_render();
    render_target_case_large();
}

static const ctest_case cases[] = {
    {"test_backing_and_residency_flags", test_backing_and_residency_flags, 0},
    {"test_paging", test_paging, 0},
    {"test_allocation_formats", test_allocation_formats, 0},
    {"test_render_target_admission", test_render_target_admission, 0},
    {"test_program_storage", allocation_program_case, 0},
    {"test_verified_triangle", verified_triangle_case, 0},
};

int main(int argc, char **argv)
{
    return ctest_main("test_wddm_allocation_formats", cases,
                      sizeof(cases) / sizeof(*cases), argc, argv);
}
