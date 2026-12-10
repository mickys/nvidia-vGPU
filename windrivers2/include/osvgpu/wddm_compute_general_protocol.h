/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_WDDM_COMPUTE_GENERAL_PROTOCOL_H
#define OSVGPU_WDDM_COMPUTE_GENERAL_PROTOCOL_H

#include <stddef.h>
#include "osvgpu/compiler.h"
#include "osvgpu/umd_protocol.h"
#include "osvgpu/spirv_compute.h"
#include "osvgpu/wddm_compute_storage_image.h"

#define OSVGPU_WDDM_COMMAND_COMPUTE_GENERAL 47u
#define OSVGPU_COMPUTE_GENERAL_MAX_CODE_BYTES 2048u
/* Image bindings use typed TICs. Texture2D covers its whole allocation. */
#define OSVGPU_COMPUTE_IMAGE_FORMAT_SHIFT 8u
#define OSVGPU_COMPUTE_GENERAL_MAX_SHARED_BYTES (48u * 1024u)
#define OSVGPU_COMPUTE_GENERAL_MAX_GROUPS (256u * 1024u)
#define OSVGPU_COMPUTE_GENERAL_MAX_INVOCATIONS (4u * 1024u * 1024u)

struct osvgpu_wddm_compute_binding {
    uint32_t offset, bytes, access;
};

/* Allocation zero contains the program. Allocation i+1 contains the span
 * for compiler CB0 slot i. All GPU addresses are constructed by the KMD. */
struct osvgpu_wddm_compute_general {
    uint32_t magic, version, size, operation;
    uint32_t code_bytes, gprs, shared_bytes, barriers;
    uint32_t grid[3], local[3], bindings;
    struct osvgpu_wddm_compute_binding buffer[OSVGPU_SPIRV_COMPUTE_STORAGE_SLOTS];
    uint32_t local_bytes;
    uint32_t base[3]; /* Appended when GENERAL_DISPATCH_BASE is negotiated. */
};

#define OSVGPU_WDDM_COMPUTE_GENERAL_BASE_BYTES offsetof(struct osvgpu_wddm_compute_general, base)

static inline int osvgpu_validate_wddm_compute_general(
    const struct osvgpu_wddm_compute_general *packet, size_t bytes)
{
    if (!packet || (bytes != sizeof(*packet) && bytes != OSVGPU_WDDM_COMPUTE_GENERAL_BASE_BYTES))
        return OSVGPU_ERR_ARGUMENT;
    if (packet->magic != OSVGPU_WDDM_COMMAND_MAGIC ||
        packet->version != OSVGPU_WDDM_COMMAND_VERSION ||
        packet->size != bytes || packet->operation != OSVGPU_WDDM_COMMAND_COMPUTE_GENERAL)
        return OSVGPU_ERR_FORMAT;
    if (!packet->code_bytes || (packet->code_bytes & 15u) ||
        packet->code_bytes > OSVGPU_COMPUTE_GENERAL_MAX_CODE_BYTES ||
        !packet->gprs || packet->gprs > 255 ||
        packet->shared_bytes > OSVGPU_COMPUTE_GENERAL_MAX_SHARED_BYTES ||
        packet->local_bytes || /* This profile has no local scratch backing. */
        packet->barriers > 16 ||
        packet->bindings > OSVGPU_SPIRV_COMPUTE_STORAGE_SLOTS)
        return OSVGPU_ERR_RANGE;

    const uint32_t local_limit[] = {1024, 1024, 64};
    uint64_t groups = 1, threads = 1;
    for (unsigned i = 0; i < 3; ++i) {
        const uint32_t base = bytes == sizeof(*packet) ? packet->base[i] : 0;
        if (base > OSVGPU_COMPUTE_GROUP_COUNT_LIMIT || !packet->grid[i] ||
            packet->grid[i] > OSVGPU_COMPUTE_GROUP_COUNT_LIMIT - base ||
            !packet->local[i] || packet->local[i] > local_limit[i])
            return OSVGPU_ERR_RANGE;
        groups *= packet->grid[i];
        threads *= packet->local[i];
    }
    if (groups > OSVGPU_COMPUTE_GENERAL_MAX_GROUPS || threads > 1024 ||
        packet->gprs * threads > 65536 ||
        groups * threads > OSVGPU_COMPUTE_GENERAL_MAX_INVOCATIONS)
        return OSVGPU_ERR_RANGE;
    for (uint32_t i = 0; i < packet->bindings; ++i) {
        const struct osvgpu_wddm_compute_binding *view = &packet->buffer[i];
        const unsigned rw = OSVGPU_SPIRV_COMPUTE_READ | OSVGPU_SPIRV_COMPUTE_WRITE;
        if (!view->bytes || ((view->offset | view->bytes) & 3u) || !(view->access & rw))
            return OSVGPU_ERR_RANGE;
        if (view->access & OSVGPU_SPIRV_COMPUTE_IMAGE) {
            const unsigned format = view->access >> OSVGPU_COMPUTE_IMAGE_FORMAT_SHIFT;

            const unsigned flags = view->access & 255u;
            const unsigned texel = flags & OSVGPU_COMPUTE_IMAGE_TEXEL_BUFFER;
            if ((texel ? format != 33 || (flags & OSVGPU_SPIRV_COMPUTE_IMAGE_ATOMIC) :
                         view->offset != 0) || !osvgpu_storage_image_format(format).bytes ||
                (flags & ~(rw | OSVGPU_SPIRV_COMPUTE_IMAGE | OSVGPU_SPIRV_COMPUTE_IMAGE_ATOMIC |
                           OSVGPU_COMPUTE_IMAGE_TEXEL_BUFFER)) ||
                ((flags & OSVGPU_SPIRV_COMPUTE_IMAGE_ATOMIC) &&
                 (!osvgpu_storage_image_atomic_format(format) || (flags & rw) != rw)))
                return OSVGPU_ERR_RANGE;
        } else if (view->access & ~rw) {
            return OSVGPU_ERR_RANGE;
        }
    }
    return OSVGPU_OK;
}

#endif
