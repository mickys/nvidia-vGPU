/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_TESSELLATION_H
#define OSVGPU_TESSELLATION_H

#include <stddef.h>
#include "osvgpu/compiler.h"

/* Compiler-internal stage identifiers. They are not DDI stage identifiers. */
enum osvgpu_tess_stage {
    OSVGPU_TESS_HULL = 4,
    OSVGPU_TESS_DOMAIN = 5,
};

struct osvgpu_tessellation_pair {
    struct osvgpu_compiled_program hull, domain;
    uint32_t input_control_points, output_control_points;
    uint32_t control_point_register, control_point_mask;
    uint32_t outer_factor_count, inner_factor_count;
    /* Values from the DXBC tessellator declarations. */
    uint32_t tessellator_domain, partitioning, output_primitive;
};

/* Offline compiler entry for complete hs_5_0 and ds_5_0 DXBC containers.
 * Initialize both output programs' size and abi, with all other fields zero.
 * Success transfers both programs. Free each with osvgpu_compiler_free().
 * This profile has no resource bindings and no custom patch constants. */
int osvgpu_compile_tessellation_pair(const void *hull, size_t hull_bytes,
    const void *domain, size_t domain_bytes, struct osvgpu_tessellation_pair *out,
    char *error, uint32_t error_bytes);

#endif
