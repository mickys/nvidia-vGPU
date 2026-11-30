/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_DRAW_BATCH_H
#define OSVGPU_DRAW_BATCH_H
#include "osvgpu/draw.h"
#include "osvgpu/texture.h"
/*
 * Several D3D10/11 draws in one command (notes/d3d-draw-batching-design-20261130.md,
 * step 1): a header followed by 1..8 records, back to back. Each record is one
 * of today's draw packets, unchanged, with its own size and operation. All
 * records index the one WDDM allocation list of the command.
 *
 * Format and validation only. Neither the user-mode driver nor the miniport
 * sends or accepts the operation yet; the validator is built only with
 * OSVGPU_INTERNAL_DRAW_BATCH=1.
 */
#ifndef OSVGPU_INTERNAL_DRAW_BATCH
#define OSVGPU_INTERNAL_DRAW_BATCH 0
#endif
#define OSVGPU_WDDM_COMMAND_DRAW_BATCH 49u
/* A user-mode driver and a miniport that disagree on this refuse each other. */
#define OSVGPU_DRAW_BATCH_VERSION 1u
#define OSVGPU_DRAW_BATCH_MAX_DRAWS 8u
#define OSVGPU_DRAW_BATCH_MAX_BYTES 65536u
struct osvgpu_wddm_draw_batch {
    uint32_t magic, version, size, operation; /* size: the whole command */
    uint32_t batch_version, count, reserved[2];
};
struct osvgpu_draw_batch_record {
    uint32_t offset, bytes, operation;
};
struct osvgpu_draw_batch_layout {
    uint32_t count;         /* 0 unless the whole batch was accepted */
    uint32_t failed_record; /* the refused record, or OSVGPU_DRAW_BATCH_NO_RECORD */
    struct osvgpu_draw_batch_record records[OSVGPU_DRAW_BATCH_MAX_DRAWS];
};
#define OSVGPU_DRAW_BATCH_NO_RECORD UINT32_MAX
/* Reasons. A record refused by its own packet validator reports that
 * validator's reason (1..13, as for a single draw) in failed_record. 10 is the
 * miniport's reason for a written allocation that is not marked written. */
#define OSVGPU_DRAW_BATCH_REASON_WRITE 10u
#define OSVGPU_DRAW_BATCH_REASON_HEADER 20u
#define OSVGPU_DRAW_BATCH_REASON_COUNT 21u
#define OSVGPU_DRAW_BATCH_REASON_RECORD_HEADER 22u
#define OSVGPU_DRAW_BATCH_REASON_RECORD_BOUNDS 23u
#define OSVGPU_DRAW_BATCH_REASON_SIZE 24u
#define OSVGPU_DRAW_BATCH_REASON_ALLOCATIONS 25u
#define OSVGPU_DRAW_BATCH_REASON_RECORD_FLAGS 26u
#define OSVGPU_DRAW_BATCH_REASON_RECORD 27u /* refused without a reason of its own */
/*
 * The container only: header, record headers, record bounds, and that the
 * records end exactly at the end of the command. `command` must be 8-byte
 * aligned and must not change while it is used (in the miniport: its private
 * copy of the user buffer). No byte at or past command + bytes is read.
 */
int osvgpu_draw_batch_parse(const void *command, size_t bytes,
    struct osvgpu_draw_batch_layout *layout, uint32_t *reason);
/*
 * The container, then every record with the validator a single draw of its kind
 * has, against the shared allocation views; then that every allocation a record
 * writes has its bit in write_mask (bit i: the allocation list entry i has
 * WriteOperation). The whole batch is refused for one refused record.
 *
 * The miniport's own per-allocation restrictions on textured draws (tiled
 * arrays, BC storage, scene profiles) are not part of this and still have to be
 * applied to each record. Ordering between records is the user-mode driver's
 * rule: a wrong batch gives that process wrong pixels, nothing else.
 */
int osvgpu_draw_batch_validate(const void *command, size_t bytes,
    const struct osvgpu_draw_allocation *allocations, size_t allocation_count,
    uint64_t write_mask, struct osvgpu_draw_batch_layout *layout, uint32_t *reason);
#if defined(__cplusplus)
static_assert(sizeof(osvgpu_wddm_draw_batch) == 32, "draw batch header ABI");
#else
_Static_assert(sizeof(struct osvgpu_wddm_draw_batch) == 32, "draw batch header ABI");
/* Back-to-back records stay 8-byte aligned. */
_Static_assert(!(sizeof(struct osvgpu_wddm_draw) % 8) &&
    !(sizeof(struct osvgpu_wddm_mrt_draw) % 8) &&
    !(sizeof(struct osvgpu_wddm_indexed_mrt_draw) % 8) &&
    !(sizeof(struct osvgpu_wddm_textured_draw) % 8) &&
    !(sizeof(struct osvgpu_wddm_indexed_draw) % 8) &&
    !(sizeof(struct osvgpu_wddm_textured_mrt_draw) % 8), "draw batch record alignment");
/* Eight of the largest record fit under the command limit. */
_Static_assert(sizeof(struct osvgpu_wddm_draw_batch) + OSVGPU_DRAW_BATCH_MAX_DRAWS *
    sizeof(struct osvgpu_wddm_textured_mrt_draw) <= OSVGPU_DRAW_BATCH_MAX_BYTES,
    "draw batch limit");
#endif
#endif
