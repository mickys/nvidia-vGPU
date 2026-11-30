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

#endif
