/* SPDX-License-Identifier: MIT */
/* A GR static-info blob (function 156) of the shape the VGX 535.309.01 host
 * returned on c03 (card #601): 11 of 12 GPCs (mask 0xf7f), 64 TPCs, two SMs
 * per TPC. Written from the measured counts and masks; the SM order is a
 * plain GPC-major order, not the host's interleaved one. */
#ifndef OSVGPU_TEST_NVUMD_GEOMETRY_FIXTURE_H
#define OSVGPU_TEST_NVUMD_GEOMETRY_FIXTURE_H

#include <stdint.h>
#include <string.h>

#include "osvgpu/nvumd_geometry.h"

#define OSVGPU_TEST_GR_BLOB_BYTES \
    (OSVGPU_GR_STATIC_FS_MASKS_OFFSET + OSVGPU_GR_STATIC_FS_MASKS_BYTES)
#define OSVGPU_TEST_GR_GPC_MASK 0xf7fu

static const uint32_t osvgpu_test_gr_tpc_masks[OSVGPU_GR_MAX_GPC] = {
    0x3e, 0x3f, 0x3f, 0x3f, 0x3f, 0x3f, 0x3f, 0x00, 0x3f, 0x3e, 0x3f, 0x3f,
};

static inline void osvgpu_test_put32(uint8_t *p, uint32_t offset, uint32_t v)
{
    memcpy(p + offset, &v, sizeof(v));
}

static inline void osvgpu_test_put16(uint8_t *p, uint32_t offset, uint16_t v)
{
    memcpy(p + offset, &v, sizeof(v));
}

/* Fills OSVGPU_TEST_GR_BLOB_BYTES bytes. */
static inline void osvgpu_test_gr_blob(uint8_t *blob)
{
    uint8_t *order = blob + OSVGPU_GR_STATIC_SM_ORDER_OFFSET;
    uint8_t *masks = blob + OSVGPU_GR_STATIC_FS_MASKS_OFFSET;
    uint32_t i, gpc, logical = 0, tpc = 0, sm = 0;

    memset(blob, 0, OSVGPU_TEST_GR_BLOB_BYTES);
    for (i = 0; i < OSVGPU_GR_STATIC_INFO_ENTRIES; ++i)
        osvgpu_test_put32(blob, i * 8u, i);
    osvgpu_test_put32(blob, OSVGPU_GR_INFO_GPC_COUNT * 8u + 4u, 11);
    osvgpu_test_put32(blob, OSVGPU_GR_INFO_SM_COUNT * 8u + 4u, 128);
    osvgpu_test_put32(blob, OSVGPU_GR_INFO_TPC_COUNT * 8u + 4u, 64);

    osvgpu_test_put32(masks, 0, OSVGPU_TEST_GR_GPC_MASK);
    for (gpc = 0; gpc < OSVGPU_GR_MAX_GPC; ++gpc) {
        uint32_t count = osvgpu_geometry_popcount(osvgpu_test_gr_tpc_masks[gpc]);
        uint32_t local;
        osvgpu_test_put32(masks, 4u + gpc * 4u, osvgpu_test_gr_tpc_masks[gpc]);
        if (count == 0)
            continue;
        osvgpu_test_put32(masks, 4u + OSVGPU_GR_MAX_GPC * 4u + logical * 4u, count);
        for (local = 0; local < count; ++local, ++tpc) {
            uint32_t s;
            for (s = 0; s < 2; ++s, ++sm) {
                osvgpu_test_put16(order, sm * 12u + 0, (uint16_t)logical);
                osvgpu_test_put16(order, sm * 12u + 2, (uint16_t)local);
                osvgpu_test_put16(order, sm * 12u + 4, (uint16_t)s);
                osvgpu_test_put16(order, sm * 12u + 6, (uint16_t)tpc);
            }
        }
        ++logical;
    }
    osvgpu_test_put16(order, OSVGPU_GR_MAX_SM * 12u, (uint16_t)sm);
    osvgpu_test_put16(order, OSVGPU_GR_MAX_SM * 12u + 2u, (uint16_t)tpc);
    osvgpu_test_put32(masks, 4u + OSVGPU_GR_MAX_GPC * 8u, OSVGPU_TEST_GR_GPC_MASK);
}

static inline int osvgpu_test_gr_parse(osvgpu_nvumd_geometry *out,
                                       const uint8_t *blob)
{
    return osvgpu_nvumd_geometry_parse(out,
        blob + OSVGPU_GR_STATIC_INFO_OFFSET, OSVGPU_GR_STATIC_INFO_BYTES,
        blob + OSVGPU_GR_STATIC_SM_ORDER_OFFSET, OSVGPU_GR_STATIC_SM_ORDER_BYTES,
        blob + OSVGPU_GR_STATIC_FS_MASKS_OFFSET, OSVGPU_GR_STATIC_FS_MASKS_BYTES);
}

#endif
