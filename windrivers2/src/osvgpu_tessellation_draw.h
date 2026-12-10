/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_TESSELLATION_DRAW_H
#define OSVGPU_TESSELLATION_DRAW_H

#include "osvgpu/draw.h"
#include "compiler/osvgpu_tessellation.h"

/* D3D patch-list topology values 33–64 encode 1–32 input control points. */
#define OSVGPU_TESS_PATCH_LIST_1 33u
#define OSVGPU_TESS_PATCH_LIST_3 35u
#define OSVGPU_TESS_PATCH_LIST_32 64u

static inline uint32_t osvgpu_patch_points(uint32_t topology)
{
    return topology >= OSVGPU_TESS_PATCH_LIST_1 && topology <= OSVGPU_TESS_PATCH_LIST_32 ?
        topology - OSVGPU_TESS_PATCH_LIST_1 + 1 : 0;
}

/* Miniport entry maintains the original three-point integer triangle profile. */
int osvgpu_encode_c997_tessellation_draw(const struct osvgpu_wddm_draw *,
    const struct osvgpu_tessellation_pair *, uint32_t hull, uint32_t domain,
    const struct osvgpu_draw_allocation *, size_t count, uint64_t write_mask,
    uint32_t *push, size_t capacity, size_t *written);

/* Trusted host replay with compiler-owned shader images and disjoint, resident
 * allocations. VS writes POSITION0 to generic vec4 0 (address 0x80);
 * PS is resource-free with no varyings from the domain stage. */
int osvgpu_encode_c997_tessellation_replay(const struct osvgpu_wddm_draw *,
    const struct osvgpu_tessellation_pair *, uint32_t hull, uint32_t domain,
    const struct osvgpu_draw_allocation *, size_t count, uint64_t write_mask,
    uint32_t *push, size_t capacity, size_t *written);

/* C997 graphics pipeline type, with index == type as in NVK. */
int osvgpu_encode_c997_graphics_program(uint64_t gpu_va, uint32_t type,
    uint32_t gprs, uint32_t code_bytes, uint32_t *push, size_t capacity, size_t *written);

#endif
