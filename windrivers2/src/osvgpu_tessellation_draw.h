/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_TESSELLATION_DRAW_H
#define OSVGPU_TESSELLATION_DRAW_H

#include "osvgpu/draw.h"
#include "compiler/osvgpu_tessellation.h"

/* D3D three-control-point patch list. Kept out of the wire/DDI topology set. */
#define OSVGPU_TESS_PATCH_LIST_3 35u

/* Trusted offline caller supplies disjoint, resident allocations. Each
 * tessellation image must be packed from the corresponding program in pair.
 * VS must write POSITION0 to generic vec4 0 (attribute byte address 0x80).
 * PS must be resource-free with no varyings from the domain stage. */
int osvgpu_encode_c997_tessellation_draw(const struct osvgpu_wddm_draw *,
    const struct osvgpu_tessellation_pair *, uint32_t hull, uint32_t domain,
    const struct osvgpu_draw_allocation *, size_t count, uint64_t write_mask,
    uint32_t *push, size_t capacity, size_t *written);

/* C997 graphics pipeline type, with index == type as in NVK. */
int osvgpu_encode_c997_graphics_program(uint64_t gpu_va, uint32_t type,
    uint32_t gprs, uint32_t code_bytes, uint32_t *push, size_t capacity, size_t *written);

#endif
