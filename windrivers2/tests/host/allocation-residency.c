/* SPDX-License-Identifier: MIT */
#include <dispmprt.h>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "ctest.h"
#pragma GCC diagnostic pop

void test_gpummu_residency(void)
{
    for (unsigned owns_backing_pages = 0; owns_backing_pages <= 1; ++owns_backing_pages) {
        DXGK_ALLOCATIONINFO info = {0};
        DXGK_ALLOCATIONINFO *allocation_info = &info;
#if OSVGPU_INTERNAL_D3D12
        const BOOLEAN write_combined = FALSE;
#endif
        info.FlagsWddm2.Value = UINT32_MAX;
#include "allocation-residency.inc"
        CHECK(info.FlagsWddm2.CpuVisible && info.FlagsWddm2.AccessedPhysically);
        CHECK(info.FlagsWddm2.ExistingSysMem == !owns_backing_pages);
        CHECK(info.FlagsWddm2.Cached == !owns_backing_pages);
    }
}
