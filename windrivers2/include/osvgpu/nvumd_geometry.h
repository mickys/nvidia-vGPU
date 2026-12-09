/* SPDX-License-Identifier: MIT */
/* The GR geometry NVIDIA's user-mode libraries need (card #601): GPC, TPC and
 * SM counts, the floorswept GPC and TPC masks and the global SM order.
 *
 * The miniport reads them from the host at StartDevice. Function 156
 * (GET_CONSOLIDATED_GR_STATIC_INFO, R535) returns windows of the host's
 * consolidated GR static-info blob; the windows below hold three R535
 * structures (ctrl2080gr.h / ctrl2080internal.h), at the offsets measured on
 * the VGX 535.309.01 plugin (card #601, GR blob of 0x7b2a bytes):
 *
 *   +0x0000 NV2080_CTRL_GR_INFO {u32 index, u32 data}[], index 0, 1, 2, ...
 *           [0x07] GPC count, [0x08] SM count, [0x09] TPC count
 *   +0x0d40 NV2080_CTRL_INTERNAL_STATIC_GR_GLOBAL_SM_ORDER
 *           {gpcId, localTpcId, localSmId, globalTpcId, virtualGpcId,
 *            migratableTpcId} u16 x 6, x 240; then u16 numSm, u16 numTpc
 *   +0x6fc8 NV2080_CTRL_INTERNAL_STATIC_GR_FLOORSWEEPING_MASKS (head):
 *           u32 gpcMask, u32 tpcMask[12] (physical GPC, no MIG),
 *           u32 tpcCount[12] (logical GPC), u32 physGpcMask
 *
 * osvgpu_nvumd_geometry_parse() accepts the three windows only when they
 * agree with each other; a blob of another layout fails the checks and the
 * miniport then has no geometry: it refuses NVIDIA's adapter record and the
 * GR controls rather than report zeros. */
#ifndef OSVGPU_NVUMD_GEOMETRY_H
#define OSVGPU_NVUMD_GEOMETRY_H

#include <stdint.h>
#include <string.h>

#define OSVGPU_GR_STATIC_INFO_OFFSET 0x0000u
#define OSVGPU_GR_STATIC_INFO_ENTRIES 10u
#define OSVGPU_GR_STATIC_INFO_BYTES (OSVGPU_GR_STATIC_INFO_ENTRIES * 8u)
#define OSVGPU_GR_INFO_GPC_COUNT 0x07u
#define OSVGPU_GR_INFO_SM_COUNT 0x08u
#define OSVGPU_GR_INFO_TPC_COUNT 0x09u

#define OSVGPU_GR_MAX_SM 240u
#define OSVGPU_GR_SM_ENTRY_BYTES 12u
#define OSVGPU_GR_STATIC_SM_ORDER_OFFSET 0x0d40u
#define OSVGPU_GR_STATIC_SM_ORDER_BYTES \
    (OSVGPU_GR_MAX_SM * OSVGPU_GR_SM_ENTRY_BYTES + 4u)

#define OSVGPU_GR_MAX_GPC 12u
#define OSVGPU_GR_STATIC_FS_MASKS_OFFSET 0x6fc8u
#define OSVGPU_GR_STATIC_FS_MASKS_BYTES (4u + 4u * OSVGPU_GR_MAX_GPC * 2u + 4u)

/* Chip limits the checks hold the host to: at most 4 SMs per TPC, at most 31
 * TPCs per GPC (a TPC mask is one u32). */
#define OSVGPU_GR_MAX_SM_PER_TPC 4u

typedef struct osvgpu_nvumd_geometry {
    uint32_t gpc_count;              /* enabled GPCs: popcount(gpc_mask) */
    uint32_t gpc_mask;               /* physical */
    uint32_t tpc_mask[OSVGPU_GR_MAX_GPC]; /* by physical GPC */
    uint16_t num_sm;
    uint16_t num_tpc;
    uint16_t sm[OSVGPU_GR_MAX_SM][6]; /* the host's global SM order */
} osvgpu_nvumd_geometry;

static inline uint32_t osvgpu_geometry_get32(const uint8_t *p, uint32_t offset)
{
    uint32_t value;
    memcpy(&value, p + offset, sizeof(value));
    return value;
}

static inline uint16_t osvgpu_geometry_get16(const uint8_t *p, uint32_t offset)
{
    uint16_t value;
    memcpy(&value, p + offset, sizeof(value));
    return value;
}

static inline uint32_t osvgpu_geometry_popcount(uint32_t v)
{
    uint32_t n = 0;
    for (; v != 0; v &= v - 1u)
        ++n;
    return n;
}

/* 0 and *out filled when the three windows describe one consistent GPU;
 * otherwise a nonzero check number and *out zeroed. */
static inline int osvgpu_nvumd_geometry_parse(osvgpu_nvumd_geometry *out,
    const uint8_t *info, uint32_t info_bytes,
    const uint8_t *sm_order, uint32_t sm_order_bytes,
    const uint8_t *fs_masks, uint32_t fs_masks_bytes)
{
    uint8_t per_tpc[OSVGPU_GR_MAX_SM];
    uint32_t i, sm_per_tpc, tpcs = 0, counted = 0;

    if (out == NULL)
        return 1;
    memset(out, 0, sizeof(*out));
    if (info == NULL || sm_order == NULL || fs_masks == NULL ||
        info_bytes < OSVGPU_GR_STATIC_INFO_BYTES ||
        sm_order_bytes < OSVGPU_GR_STATIC_SM_ORDER_BYTES ||
        fs_masks_bytes < OSVGPU_GR_STATIC_FS_MASKS_BYTES)
        return 2;
    for (i = 0; i < OSVGPU_GR_STATIC_INFO_ENTRIES; ++i)
        if (osvgpu_geometry_get32(info, i * 8u) != i)
            return 3;                                /* not the GR info table */

    out->num_sm = osvgpu_geometry_get16(sm_order, OSVGPU_GR_MAX_SM * 12u);
    out->num_tpc = osvgpu_geometry_get16(sm_order, OSVGPU_GR_MAX_SM * 12u + 2u);
    if (out->num_sm == 0 || out->num_sm > OSVGPU_GR_MAX_SM ||
        out->num_tpc == 0 || out->num_sm % out->num_tpc != 0)
        goto bad4;
    sm_per_tpc = out->num_sm / out->num_tpc;
    if (sm_per_tpc > OSVGPU_GR_MAX_SM_PER_TPC)
        goto bad4;
    if (osvgpu_geometry_get32(info, OSVGPU_GR_INFO_SM_COUNT * 8u + 4u) != out->num_sm ||
        osvgpu_geometry_get32(info, OSVGPU_GR_INFO_TPC_COUNT * 8u + 4u) != out->num_tpc)
        goto bad5;

    out->gpc_mask = osvgpu_geometry_get32(fs_masks, 0);
    out->gpc_count = osvgpu_geometry_popcount(out->gpc_mask);
    if (out->gpc_mask == 0 || (out->gpc_mask >> OSVGPU_GR_MAX_GPC) != 0 ||
        osvgpu_geometry_get32(info, OSVGPU_GR_INFO_GPC_COUNT * 8u + 4u) != out->gpc_count)
        goto bad6;
    for (i = 0; i < OSVGPU_GR_MAX_GPC; ++i) {
        out->tpc_mask[i] = osvgpu_geometry_get32(fs_masks, 4u + i * 4u);
        if (!(out->gpc_mask & (1u << i)) && out->tpc_mask[i] != 0)
            goto bad7;
        if ((out->gpc_mask & (1u << i)) && out->tpc_mask[i] == 0)
            goto bad7;
        tpcs += osvgpu_geometry_popcount(out->tpc_mask[i]);
        counted += osvgpu_geometry_get32(fs_masks, 4u + OSVGPU_GR_MAX_GPC * 4u + i * 4u);
    }
    if (tpcs != out->num_tpc || counted != out->num_tpc)
        goto bad7;

    memset(per_tpc, 0, sizeof(per_tpc));
    for (i = 0; i < out->num_sm; ++i) {
        uint32_t f;
        for (f = 0; f < 6; ++f)
            out->sm[i][f] = osvgpu_geometry_get16(sm_order, i * 12u + f * 2u);
        if (out->sm[i][0] >= out->gpc_count || out->sm[i][1] >= 32u ||
            out->sm[i][2] >= sm_per_tpc || out->sm[i][3] >= out->num_tpc ||
            ++per_tpc[out->sm[i][3]] > sm_per_tpc)
            goto bad8;
    }
    return 0;
bad4:
    memset(out, 0, sizeof(*out));
    return 4;                                        /* SM and TPC counts */
bad5:
    memset(out, 0, sizeof(*out));
    return 5;                                        /* counts vs GR info */
bad6:
    memset(out, 0, sizeof(*out));
    return 6;                                        /* GPC mask vs GR info */
bad7:
    memset(out, 0, sizeof(*out));
    return 7;                                        /* TPC masks and counts */
bad8:
    memset(out, 0, sizeof(*out));
    return 8;                                        /* SM order entries */
}

#endif
