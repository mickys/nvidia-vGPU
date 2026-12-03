/* SPDX-License-Identifier: MIT */
/* test_wddm_virtual_native --copy (card #264) offline: its submission and its
 * two looks at the bytes (tests/wddm_virtual_copy_words.c) run through the
 * method stand-in, with a device that makes the bytes visible at the release,
 * one that makes them visible only at the fence, and one that never runs. */
#include <stdio.h>
#include <string.h>
#include "osvgpu/wire.h"
#include "standin_methods.inc"
#include "wddm_virtual_copy_words.h"

#define CHECK(expr) do { \
    if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } \
} while (0)

#define BUFFER 4096u
#define SOURCE_VA 0x100000ull
#define TARGET_VA 0x200000ull

enum device_kind { DEVICE_RUNS, DEVICE_LATE_BYTES, DEVICE_IDLE };

static struct {
    enum device_kind kind;
    unsigned char source[BUFFER], target[BUFFER], held[BUFFER];
    struct standin_run run;
    uint64_t clock;
    int submits, fences;
} dev;

static unsigned char *translate(void *context, uint64_t address)
{
    (void)context;
    if (address >= SOURCE_VA && address < SOURCE_VA + BUFFER)
        return dev.source + (address - SOURCE_VA);
    if (address >= TARGET_VA && address < TARGET_VA + BUFFER)
        return dev.target + (address - TARGET_VA);
    return NULL;
}

static int submit(void *context, uint32_t bytes)
{
    (void)context;
    ++dev.submits;
    if (dev.kind == DEVICE_IDLE)
        return 1;
    memset(&dev.run, 0, sizeof(dev.run));
    dev.run.twod_bound = 1;
    uint32_t words[64];
    memcpy(words, dev.source, bytes);
    standin_execute(words, bytes / 4u, translate, NULL, &dev.run);
    if (dev.kind == DEVICE_LATE_BYTES) {
        /* The release has landed; the copied bytes reach memory only by the
         * fence (what a missing flush before the release would look like). */
        memcpy(dev.held, dev.target, BUFFER);
        memset(dev.target + 4, 0xa5, BUFFER - 4);
    }
    return 1;
}

static int fence(void *context)
{
    (void)context;
    ++dev.fences;
    if (dev.kind == DEVICE_LATE_BYTES)
        memcpy(dev.target + 4, dev.held + 4, BUFFER - 4);
    return dev.kind != DEVICE_IDLE;
}

static int active(void *context) { (void)context; return 1; }
static uint64_t now_ms(void *context) { (void)context; return dev.clock; }
static void pause_ms(void *context) { (void)context; ++dev.clock; }

static int run_case(enum device_kind kind, struct osvgpu_native_copy_result *result)
{
    static const struct osvgpu_native_copy_io io = {
        NULL, submit, fence, active, now_ms, pause_ms,
    };
    /* The native test's layout (test_wddm_virtual_native.cpp, copy_case). */
    const struct osvgpu_native_copy_layout layout = {
        SOURCE_VA, TARGET_VA, BUFFER, 2048u + 5u, 1024u + 77u, 300u, 0x264c0de1u, 5000u,
    };
    memset(&dev, 0, sizeof(dev));
    dev.kind = kind;
    return osvgpu_native_copy_run(&io, &layout, dev.source, dev.target, result);
}

int main(void)
{
    struct osvgpu_native_copy_result r;
    uint32_t push[OSVGPU_TWOD_COPY_DWORDS + OSVGPU_HOST_SEMA_DWORDS];
    size_t n = 0;
    const struct osvgpu_native_copy_layout layout = {
        SOURCE_VA, TARGET_VA, BUFFER, 2053u, 1101u, 300u, 0x264c0de1u, 5000u,
    };

    /* The release is the D3D12 queue's: it waits for idle (bit 20 clear). */
    CHECK(!osvgpu_native_copy_push(&layout, push, sizeof(push) / sizeof(*push), &n) &&
          n == OSVGPU_TWOD_COPY_DWORDS + OSVGPU_HOST_SEMA_DWORDS);
    CHECK(push[n - 5] == OSVGPU_HOST_SEMA_HDR && push[n - 4] == 0 &&
          push[n - 3] == (uint32_t)TARGET_VA && push[n - 2] == 0x264c0de1u &&
          push[n - 1] == (OSVGPU_HOST_SEMA_D & ~(1u << 20)));
    CHECK(osvgpu_native_copy_push(&layout, push, OSVGPU_TWOD_COPY_DWORDS, &n));

    /* Bytes there at the release and after the fence. */
    CHECK(run_case(DEVICE_RUNS, &r) == 0);
    CHECK(!dev.run.fault && dev.run.copies == 1 && dev.run.copied_bytes == 300 &&
          dev.run.releases == 1 && dev.submits == 1 && dev.fences == 1);
    CHECK(r.submitted && r.release_seen && r.fenced && r.active && r.release_ms == 0 &&
          !r.at_release.wrong && r.at_release.guards && r.at_release.release == 0x264c0de1u &&
          !r.after_fence.wrong && r.after_fence.guards &&
          r.at_release_pass && r.after_fence_pass);

    /* Bytes there only after the fence: the release look fails on its own. */
    CHECK(run_case(DEVICE_LATE_BYTES, &r) == 1);
    CHECK(!dev.run.fault && dev.run.copies == 1 && dev.run.releases == 1);
    CHECK(r.release_seen && r.at_release.wrong > 0 && r.at_release.first_wrong == 0 &&
          !r.at_release_pass && r.fenced && !r.after_fence.wrong && r.after_fence_pass);

    /* Nothing runs: no release within the wait, no fence. */
    CHECK(run_case(DEVICE_IDLE, &r) == 1);
    CHECK(r.submitted && !r.release_seen && r.release_ms == 5000 && !r.fenced &&
          r.at_release.wrong > 0 && !r.at_release_pass && !r.after_fence_pass);

    puts("WDDM virtual native --copy (card #264): the D3D12 queue's release after the "
         "copy, the bytes checked when the release lands and again after the fence, "
         "each reported on its own passed");
    return 0;
}
