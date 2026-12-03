/* SPDX-License-Identifier: MIT */
/* The --copy case of test_wddm_virtual_native (card #264), in C so that an
 * offline test (tests/test_wddm_virtual_copy_words.c) runs the same sequence
 * through the method stand-in. */
#ifndef OSVGPU_WDDM_VIRTUAL_COPY_WORDS_H
#define OSVGPU_WDDM_VIRTUAL_COPY_WORDS_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Where the copy goes: from `source_offset` of the commands buffer (whose
 * start holds the submission) to `destination_offset` of the target, whose
 * first dword receives the release's `payload`. */
struct osvgpu_native_copy_layout {
    uint64_t source_va, target_va, buffer_bytes;
    uint32_t source_offset, destination_offset, bytes, payload, wait_ms;
};

/* What the device does for the case; each returns nonzero on success. */
struct osvgpu_native_copy_io {
    void *context;
    int (*submit)(void *context, uint32_t bytes); /* the commands buffer's start */
    int (*fence)(void *context);                  /* the miniport's fence completes */
    int (*active)(void *context);                 /* the device is still active */
    uint64_t (*now_ms)(void *context);
    void (*pause)(void *context);                 /* between two looks at the release */
};

/* The copy as the CPU sees it at one moment. */
struct osvgpu_native_copy_look {
    uint32_t release, wrong, first_wrong;
    int guards;
};

struct osvgpu_native_copy_result {
    int submitted, release_seen, fenced, active;
    uint64_t release_ms;
    struct osvgpu_native_copy_look at_release, after_fence;
    int at_release_pass, after_fence_pass;
};

/* The words of the submission: one FERMI_TWOD_A byte copy, then the release
 * the D3D12 queue records (osvgpu_d3d12_encode_release: SEMAPHORED with bit 20
 * clear, a release that waits for the engine to be idle). 0 on success. */
int osvgpu_native_copy_push(const struct osvgpu_native_copy_layout *layout,
    uint32_t *push, size_t capacity, size_t *written);

/* Fills the buffers, submits, waits for the release's payload and looks at the
 * bytes at once, then waits for the fence and looks again. 0: both looks
 * right; 1: a look was wrong or a step failed; 2: the words did not fit. */
int osvgpu_native_copy_run(const struct osvgpu_native_copy_io *io,
    const struct osvgpu_native_copy_layout *layout, unsigned char *source,
    volatile unsigned char *target, struct osvgpu_native_copy_result *result);

#ifdef __cplusplus
}
#endif
#endif
