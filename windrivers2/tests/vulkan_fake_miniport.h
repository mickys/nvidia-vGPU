/* SPDX-License-Identifier: MIT */
/* What one COPY_BUFFER packet does in the offline fake KMT. */
#ifndef OSVGPU_TEST_FAKE_MINIPORT_H
#define OSVGPU_TEST_FAKE_MINIPORT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct osvgpu_fake_buffer {
    unsigned char *backing;
    uint64_t gpu_va, bytes;
} osvgpu_fake_buffer;

enum {
    OSVGPU_FAKE_COPY_DONE = 0,
    OSVGPU_FAKE_COPY_REFUSED = 1, /* Render returns STATUS_INVALID_PARAMETER */
    OSVGPU_FAKE_COPY_FAULT = 2    /* the adapter would be lost */
};

/* released == 0 runs this tree's miniport encoder and executes the surfaces in
 * the words it wrote. A surface outside its allocation is a fault.
 * released != 0 builds the surfaces of miniport 2026.11.27.357 (bases and
 * pitches rounded to 64) and treats any base or pitch off the 128-byte grid as
 * a fault. A 64-byte pitch is observed to stop Windows; the other off-grid
 * shapes are unproven or failed on hardware, so the model refuses them too.
 * `rectangles` receives the number of surfaces pairs executed. */
int osvgpu_fake_copy(int released, const osvgpu_fake_buffer *source,
    const osvgpu_fake_buffer *destination, uint32_t source_offset,
    uint32_t destination_offset, uint32_t bytes, uint32_t *rectangles);

/* Nonzero when 2026.11.27.357 and this encoder describe the same single pair
 * of surfaces for this packet. */
int osvgpu_fake_same_geometry(uint32_t source_offset, uint32_t destination_offset,
    uint32_t bytes);

#ifdef __cplusplus
}
#endif
#endif
