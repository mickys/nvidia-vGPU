/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_WDDM_COMPUTE_GENERAL_PROTOCOL_H
#define OSVGPU_WDDM_COMPUTE_GENERAL_PROTOCOL_H

#include <stddef.h>
#include "osvgpu/compiler.h"
#include "osvgpu/umd_protocol.h"

#define OSVGPU_WDDM_COMMAND_COMPUTE_GENERAL 47u
#define OSVGPU_COMPUTE_GENERAL_MAX_CODE_BYTES 2048u
/* An image binding covers the whole allocation and uses a typed TIC. */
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

#endif
