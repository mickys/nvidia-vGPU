/* SPDX-License-Identifier: MIT */
/* Pacing of the two waits inside one host RPC: the host consuming the request,
 * then posting its reply. */
#ifndef OSVGPU_RPC_POLL_H
#define OSVGPU_RPC_POLL_H

#include <stdint.h>

/* Check first, then spin, then sleep. With the default timer any sleep lasts
 * until the next 15.6 ms tick, so sleeping before the host has had time to
 * answer costs a whole tick. The spin covers the replies of ordinary RPCs; the
 * latency histogram below shows how many fit inside it. */
#define OSVGPU_RPC_SPIN_US 1000u
#define OSVGPU_RPC_SPIN_STEP_US 2u
#define OSVGPU_RPC_SHORT_SLEEP_US 1000u
#define OSVGPU_RPC_SHORT_SLEEP_UNTIL_US 50000u
#define OSVGPU_RPC_LONG_SLEEP_US 10000u
/* 200 sleeps of one default tick: the longest the former loops waited. */
#define OSVGPU_RPC_TIMEOUT_US 3125000u

typedef struct {
    /* Microseconds since the wait began, from a monotonic clock. */
    uint64_t (*elapsed_us)(void *context);
    /* Nonzero once what is being waited for has happened. */
    int (*ready)(void *context);
    /* Busy-wait without giving up the processor. */
    void (*stall)(void *context, uint32_t microseconds);
    void (*sleep)(void *context, uint32_t microseconds);
} osvgpu_rpc_wait_ops;

/* Returns nonzero when ready, zero on timeout. The state is always checked once
 * more after the deadline, so a long final sleep cannot hide a reply. */
static inline int osvgpu_rpc_wait(const osvgpu_rpc_wait_ops *ops, void *context,
                                  uint64_t *waited_us)
{
    for (;;) {
        const uint64_t elapsed = ops->elapsed_us(context);
        const int done = ops->ready(context);
        if (done || elapsed >= OSVGPU_RPC_TIMEOUT_US) {
            if (waited_us)
                *waited_us = elapsed;
            return done != 0;
        }
        if (elapsed < OSVGPU_RPC_SPIN_US)
            ops->stall(context, OSVGPU_RPC_SPIN_STEP_US);
        else if (elapsed < OSVGPU_RPC_SHORT_SLEEP_UNTIL_US)
            ops->sleep(context, OSVGPU_RPC_SHORT_SLEEP_US);
        else
            ops->sleep(context, OSVGPU_RPC_LONG_SLEEP_US);
    }
}

/* A reply is complete when the primary result word has left its sentinel, the
 * host has consumed the request and it has posted the receive-ring entry. The
 * result word alone does not say that the rest of the reply has been written. */
static inline int osvgpu_rpc_reply_posted(uint32_t result, uint32_t pending,
                                          uint32_t send_get, uint32_t send_put,
                                          uint32_t recv_put, uint32_t recv_get)
{
    return result != pending && send_get == send_put && recv_put != recv_get;
}

/* Reply latency histogram: upper bounds in microseconds, the last is open. */
#define OSVGPU_RPC_LATENCY_BUCKETS 9u

static inline unsigned osvgpu_rpc_latency_bucket(uint64_t microseconds)
{
    static const uint32_t limits[OSVGPU_RPC_LATENCY_BUCKETS - 1u] = {
        10u, 50u, 100u, 250u, 500u, 1000u, 5000u, 20000u};
    unsigned bucket = 0;
    while (bucket < OSVGPU_RPC_LATENCY_BUCKETS - 1u && microseconds >= limits[bucket])
        ++bucket;
    return bucket;
}

#endif
