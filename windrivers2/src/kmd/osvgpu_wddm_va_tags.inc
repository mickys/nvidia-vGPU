/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_WDDM_VA_TAGS_INC
#define OSVGPU_WDDM_VA_TAGS_INC

/* What the wait before a GPU address is freed was asked with (card #255).
 * OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG builds only. The layout is the VaDrainTagTrace
 * value, written by a call of the wait a second or more after the last such
 * write (calls on two threads at once can both write, and an older copy can
 * land last), and the VaDrainTagStopTrace value, written as the adapter leaves
 * D0 and as the device stops. All counts are since the adapter was added. */
#define OSVGPU_VA_TAGS_WAIT 1u  /* written by a call of the wait */
#define OSVGPU_VA_TAGS_POWER 2u /* the adapter leaves D0 */
#define OSVGPU_VA_TAGS_STOP 3u  /* StopDevice */

typedef struct osvgpu_va_drain_tags {
    ULONG version, bytes, reason;
    ULONG queue_depth;   /* the newest tagged call: packets queued, */
    ULONG last_possible; /* and whether one of them might have listed it */
    ULONG reserved;
    ULONGLONG calls;     /* calls of the wait: callbacks about to free */
    ULONGLONG tagged;    /* of them, with a DMA buffer number */
    ULONGLONG tagged_queued;   /* of the tagged, with a packet queued */
    ULONGLONG tagged_possible; /* of those, with a possible user queued */
    ULONGLONG last_use;  /* the number the newest tagged call asked about */
    ULONGLONG issued;    /* the last number given out, at that call */
    ULONGLONG time_utc;  /* system time of this write */
} osvgpu_va_drain_tags;
C_ASSERT(sizeof(osvgpu_va_drain_tags) == 80);

#endif
