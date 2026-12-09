/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_NVUMD_ESCAPE_H
#define OSVGPU_NVUMD_ESCAPE_H

#include <stdint.h>
#include <string.h>

/* NVIDIA 539.72 D3DKMT driver-private escapes (card #595). */
#define OSVGPU_NVESC_MAGIC 0x4e564441u
#define OSVGPU_NVESC_TAG 0x4e562a2au
#define OSVGPU_NVESC_VERSION 0x00010002u
#define OSVGPU_NVESC_HEADER_BYTES 0x30u
#define OSVGPU_NVESC_ID_OFFSET 0x10u

#define OSVGPU_NVESC_RM_CONTROL 0x0500002bu
#define OSVGPU_NVESC_UVA_RANGE 0x01000113u
#define OSVGPU_NVESC_CONTEXT_CHANNEL 0x02000002u
#define OSVGPU_NVESC_PROCESS_ADAPTER 0x02000026u
#define OSVGPU_NVESC_CONTEXT_PROPERTY 0x01000090u

#define OSVGPU_NVESC_RM_SM_ORDER 0x2080121bu
#define OSVGPU_NVESC_RM_FB_INFO 0x20808159u
#define OSVGPU_NVESC_RM_NOT_SUPPORTED 0x56u
#define OSVGPU_NVESC_RM_CMD_OFFSET 0x38u
#define OSVGPU_NVESC_RM_SIZE_OFFSET 0x3cu
#define OSVGPU_NVESC_RM_STATUS_OFFSET 0x40u
#define OSVGPU_NVESC_RM_PARAMS_OFFSET 0x44u
#define OSVGPU_NVESC_SM_ORDER_BYTES 0x1818u
#define OSVGPU_NVESC_FB_INFO_BYTES 0x14cu

typedef enum osvgpu_nvesc_result {
    OSVGPU_NVESC_REPLIED,
    OSVGPU_NVESC_MALFORMED,
    OSVGPU_NVESC_UNSUPPORTED
} osvgpu_nvesc_result;

static inline uint32_t osvgpu_nvesc_get32(const uint8_t *packet, uint32_t offset)
{
    uint32_t value;
    memcpy(&value, packet + offset, sizeof(value));
    return value;
}

static inline void osvgpu_nvesc_put32(uint8_t *packet, uint32_t offset,
                                      uint32_t value)
{
    memcpy(packet + offset, &value, sizeof(value));
}

static inline int osvgpu_nvesc_matches(const uint8_t *packet, uint32_t bytes)
{
    return packet != NULL && bytes >= 0x10u &&
           osvgpu_nvesc_get32(packet, 0) == OSVGPU_NVESC_MAGIC &&
           osvgpu_nvesc_get32(packet, 0x0c) == OSVGPU_NVESC_TAG;
}

static inline osvgpu_nvesc_result osvgpu_nvesc_rm_reply(uint8_t *packet,
                                                       uint32_t bytes)
{
    uint32_t command, params_bytes;
    uint8_t *params;

    if (bytes < OSVGPU_NVESC_RM_PARAMS_OFFSET)
        return OSVGPU_NVESC_MALFORMED;

    command = osvgpu_nvesc_get32(packet, OSVGPU_NVESC_RM_CMD_OFFSET);
    params_bytes = osvgpu_nvesc_get32(packet, OSVGPU_NVESC_RM_SIZE_OFFSET);
    if (params_bytes != bytes - OSVGPU_NVESC_RM_PARAMS_OFFSET)
        return OSVGPU_NVESC_MALFORMED;

    if (command == OSVGPU_NVESC_RM_FB_INFO) {
        if (params_bytes != OSVGPU_NVESC_FB_INFO_BYTES)
            return OSVGPU_NVESC_MALFORMED;
        osvgpu_nvesc_put32(packet, OSVGPU_NVESC_RM_STATUS_OFFSET,
                           OSVGPU_NVESC_RM_NOT_SUPPORTED);
        return OSVGPU_NVESC_REPLIED;
    }
    if (command != OSVGPU_NVESC_RM_SM_ORDER)
        return OSVGPU_NVESC_UNSUPPORTED;
    if (params_bytes != OSVGPU_NVESC_SM_ORDER_BYTES)
        return OSVGPU_NVESC_MALFORMED;

    /* The host RPC 51 layout has no verified SM-order field. Use the
     * probe's initialization reply: one TPC with two local SMs. */
    params = packet + OSVGPU_NVESC_RM_PARAMS_OFFSET;
    memset(params, 0, OSVGPU_NVESC_SM_ORDER_BYTES);
    params[0x10] = 1;   /* localSmId in the second 12-byte entry */
    params[0x1800] = 2; /* numSm, u16 */
    params[0x1802] = 1; /* numTpc, u16 */
    osvgpu_nvesc_put32(packet, OSVGPU_NVESC_RM_STATUS_OFFSET, 0);
    return OSVGPU_NVESC_REPLIED;
}

static inline osvgpu_nvesc_result osvgpu_nvesc_reply(uint8_t *packet,
    uint32_t bytes, uint64_t gpuva_floor, uint64_t gpuva_limit)
{
    if (!osvgpu_nvesc_matches(packet, bytes) ||
        bytes < OSVGPU_NVESC_HEADER_BYTES ||
        osvgpu_nvesc_get32(packet, 4) != OSVGPU_NVESC_VERSION ||
        osvgpu_nvesc_get32(packet, 8) != bytes)
        return OSVGPU_NVESC_MALFORMED;

    switch (osvgpu_nvesc_get32(packet, OSVGPU_NVESC_ID_OFFSET)) {
    case OSVGPU_NVESC_RM_CONTROL:
        return osvgpu_nvesc_rm_reply(packet, bytes);
    case OSVGPU_NVESC_UVA_RANGE:
        if (bytes != 0x45u)
            return OSVGPU_NVESC_MALFORMED;
        memset(packet + 0x30, 0, 0x15);
        if (gpuva_floor < gpuva_limit) {
            packet[0x30] = 1;
            memcpy(packet + 0x35, &gpuva_floor, sizeof(gpuva_floor));
            memcpy(packet + 0x3d, &gpuva_limit, sizeof(gpuva_limit));
        }
        break;
    case OSVGPU_NVESC_CONTEXT_CHANNEL:
        if (bytes != 0x65u)
            return OSVGPU_NVESC_MALFORMED;
        /* +0x30 carries the library's input (0xF5 in the 539.72 trace);
         * keep it, as the probe did when cuInit returned 0. */
        memset(packet + 0x40, 0, 4);
        memset(packet + 0x4c, 0, 8);
        break;
    case OSVGPU_NVESC_PROCESS_ADAPTER:
        if (bytes != 0xdcu)
            return OSVGPU_NVESC_MALFORMED;
        /* Keep the library's 8-byte input at +0x30; zero the rest. */
        memset(packet + 0x38, 0, 0xa4);
        break;
    case OSVGPU_NVESC_CONTEXT_PROPERTY:
        if (bytes != 0x3cu)
            return OSVGPU_NVESC_MALFORMED;
        osvgpu_nvesc_put32(packet, 0x2c, 1);
        break;
    default:
        return OSVGPU_NVESC_UNSUPPORTED;
    }
    return OSVGPU_NVESC_REPLIED;
}

#endif
