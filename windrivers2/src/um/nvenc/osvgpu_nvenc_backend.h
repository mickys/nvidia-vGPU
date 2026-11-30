/* SPDX-License-Identifier: MIT */
/* What the Windows backend adds to the encoder's rm.h and channel.h. */
#ifndef OSVGPU_NVENC_BACKEND_H
#define OSVGPU_NVENC_BACKEND_H

#include "channel.h"

/* Names the buffer the caller waits on: the encoder's completion semaphore
 * (card #181). While the caller polls chan_error, only that buffer is read.
 * When it differs from what was last exchanged, every other buffer is read back
 * and then the caller is shown the contents seen first, before chan_error
 * returns: whatever the caller reads after the change was read after it. The
 * caller must wait on that buffer alone, and it may not exceed 64 KiB (a larger
 * one is ignored): nothing else is refreshed until it changes. NULL, the state after rm_open, reads every buffer on every
 * poll. */
void osvgpu_nvenc_wait_on(const RmMem *semaphore);

#define OSVGPU_NVENC_MAX_RESULTS 16u

/* One buffer the caller reads after the semaphore changes. */
typedef struct osvgpu_nvenc_result {
    const RmMem *buffer;
    /* NULL: the whole buffer. Otherwise how many bytes from its start the
     * caller needs, asked once the results named before it have been read; more
     * than the buffer holds means all of it, and 0 none. */
    uint64_t (*bytes)(void *context);
    void *context;
} osvgpu_nvenc_result;

/* With a semaphore named: when it changes, only these are read back, in the
 * order given, instead of every other buffer (card #220). The caller must read
 * nothing else that the engine writes, and nothing past the bytes it asked for;
 * and it must not write a buffer the engine writes unless that buffer is named
 * here whole, since a write is sent in 64 KiB pieces of the caller's copy. The
 * list is copied. Everything is read as before when the count is 0 (the state
 * after rm_open) or above OSVGPU_NVENC_MAX_RESULTS, or when an entry names no
 * buffer the caller can read. */
void osvgpu_nvenc_read_results(const osvgpu_nvenc_result *results, unsigned count);

#endif
