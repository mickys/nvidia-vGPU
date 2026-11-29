/* SPDX-License-Identifier: MIT */
/* Runs the miniport's RPC wait against a simulated host and Windows timer. */
#include "osvgpu/rpc_poll.h"
#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { fprintf(stderr, "line %d: %s\n", __LINE__, #condition); return 1; } \
} while (0)

#define TICK_US 15625u

typedef struct {
    uint64_t now;
    uint64_t reply_at; /* UINT64_MAX: the host never answers */
    unsigned stalls, sleeps, checks;
} host;

static uint64_t elapsed_us(void *context) { return ((host *)context)->now; }

static int ready(void *context)
{
    host *h = context;
    ++h->checks;
    return h->now >= h->reply_at;
}

static void stall(void *context, uint32_t microseconds)
{
    host *h = context;
    ++h->stalls;
    h->now += microseconds;
}

/* The default timer: a sleep ends on the first tick at or after the request. */
static void tick_sleep(void *context, uint32_t microseconds)
{
    host *h = context;
    ++h->sleeps;
    h->now = (h->now + microseconds + TICK_US - 1u) / TICK_US * TICK_US;
}

static const osvgpu_rpc_wait_ops ops = {elapsed_us, ready, stall, tick_sleep};

static int run(uint64_t reply_at, host *h, uint64_t *waited)
{
    memset(h, 0, sizeof(*h));
    h->reply_at = reply_at;
    return osvgpu_rpc_wait(&ops, h, waited);
}

int main(void)
{
    host h;
    uint64_t waited = 0;

    /* Already answered: no stall, no sleep, no time passes. */
    CHECK(run(0, &h, &waited) && !h.stalls && !h.sleeps && h.checks == 1 && waited == 0);

    /* Replies inside the spin window are seen within one step, without a sleep. */
    static const uint64_t quick[] = {1, 3, 40, 250, 999};
    for (unsigned i = 0; i < sizeof(quick) / sizeof(quick[0]); ++i) {
        CHECK(run(quick[i], &h, &waited) && !h.sleeps);
        CHECK(waited >= quick[i] && waited < quick[i] + OSVGPU_RPC_SPIN_STEP_US);
    }

    /* Past the spin window the wait sleeps instead of burning the processor. */
    CHECK(run(3000, &h, &waited) && h.sleeps == 1 && waited == TICK_US);
    CHECK(h.stalls <= OSVGPU_RPC_SPIN_US / OSVGPU_RPC_SPIN_STEP_US);

    /* A slow reply is still collected, and the processor spins only once. */
    CHECK(run(1000000, &h, &waited) && waited >= 1000000 && waited < 1000000 + 2 * TICK_US);
    CHECK(h.stalls <= OSVGPU_RPC_SPIN_US / OSVGPU_RPC_SPIN_STEP_US);

    /* No shorter than the former 200 ticks: a reply that arrives during the last
     * sleep is found by the final check after the deadline. */
    CHECK(run(OSVGPU_RPC_TIMEOUT_US - 1, &h, &waited));
    CHECK(OSVGPU_RPC_TIMEOUT_US >= 200u * TICK_US);

    /* A silent host times out, after the deadline and not long after it. */
    CHECK(!run(UINT64_MAX, &h, &waited));
    CHECK(waited >= OSVGPU_RPC_TIMEOUT_US && waited < OSVGPU_RPC_TIMEOUT_US + 2 * TICK_US);
    CHECK(!run(UINT64_MAX, &h, NULL));

    /* The result word alone does not complete a reply. */
    const uint32_t pending = 0xffffffffu;
    CHECK(!osvgpu_rpc_reply_posted(pending, pending, 32, 32, 32, 0));
    CHECK(!osvgpu_rpc_reply_posted(0, pending, 32, 32, 0, 0));  /* no receive entry */
    CHECK(!osvgpu_rpc_reply_posted(0, pending, 0, 32, 32, 0));  /* request not consumed */
    CHECK(osvgpu_rpc_reply_posted(0, pending, 32, 32, 32, 0));
    CHECK(osvgpu_rpc_reply_posted(5, pending, 32, 32, 32, 0));  /* a failure is a reply */

    CHECK(osvgpu_rpc_latency_bucket(0) == 0 && osvgpu_rpc_latency_bucket(9) == 0);
    CHECK(osvgpu_rpc_latency_bucket(10) == 1 && osvgpu_rpc_latency_bucket(999) == 5);
    CHECK(osvgpu_rpc_latency_bucket(1000) == 6 && osvgpu_rpc_latency_bucket(20000) == 8);
    CHECK(osvgpu_rpc_latency_bucket(UINT64_MAX) == OSVGPU_RPC_LATENCY_BUCKETS - 1);

    puts("test_rpc_poll: PASS");
    return 0;
}
