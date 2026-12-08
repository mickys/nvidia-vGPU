/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_WDDM_PRIMARY_INC
#define OSVGPU_WDDM_PRIMARY_INC

typedef struct DECLSPEC_ALIGN(16) osvgpu_wddm_primary_binding {
    volatile LONG64 words[2]; /* allocation pointer, then segment offset */
} osvgpu_wddm_primary_binding;
C_ASSERT(sizeof(osvgpu_wddm_primary_binding) == 16);
C_ASSERT(__alignof(osvgpu_wddm_primary_binding) == 16);

static __forceinline BOOLEAN osvgpu_wddm_primary_exchange(
    osvgpu_wddm_primary_binding *binding, LONG64 expected[2],
    PVOID allocation, ULONGLONG offset)
{
    return InterlockedCompareExchange128(binding->words, (LONG64)offset,
        (LONG64)(ULONG_PTR)allocation, expected);
}

static __forceinline void osvgpu_wddm_primary_read(
    osvgpu_wddm_primary_binding *binding, LONG64 snapshot[2])
{
    snapshot[0] = snapshot[1] = 0;
    /* On failure CMPXCHG16B supplies a coherent observation of both words. */
    (void)osvgpu_wddm_primary_exchange(binding, snapshot, NULL, 0);
}

static __forceinline PVOID osvgpu_wddm_primary_allocation(
    osvgpu_wddm_primary_binding *binding)
{
    DECLSPEC_ALIGN(16) LONG64 snapshot[2];
    osvgpu_wddm_primary_read(binding, snapshot);
    return (PVOID)(ULONG_PTR)snapshot[0];
}

static __forceinline ULONGLONG osvgpu_wddm_primary_offset(
    osvgpu_wddm_primary_binding *binding)
{
    DECLSPEC_ALIGN(16) LONG64 snapshot[2];
    osvgpu_wddm_primary_read(binding, snapshot);
    return (ULONGLONG)snapshot[1];
}

static __forceinline void osvgpu_wddm_primary_publish(
    osvgpu_wddm_primary_binding *binding, PVOID allocation, ULONGLONG offset)
{
    DECLSPEC_ALIGN(16) LONG64 expected[2] = {0};
    /* No lock, allocation or wait: MPO3 may interrupt a mode-set writer. */
    while (!osvgpu_wddm_primary_exchange(binding, expected, allocation, offset))
        ;
}

static __forceinline void osvgpu_wddm_primary_replace(
    osvgpu_wddm_primary_binding *binding, PVOID allocation)
{
    DECLSPEC_ALIGN(16) LONG64 expected[2];
    osvgpu_wddm_primary_read(binding, expected);
    while (expected[0] != (LONG64)(ULONG_PTR)allocation &&
        !osvgpu_wddm_primary_exchange(binding, expected, allocation, 0))
        ;
}

static __forceinline void osvgpu_wddm_primary_retire(
    osvgpu_wddm_primary_binding *binding, PVOID allocation)
{
    DECLSPEC_ALIGN(16) LONG64 expected[2];
    osvgpu_wddm_primary_read(binding, expected);
    while (expected[0] == (LONG64)(ULONG_PTR)allocation &&
        !osvgpu_wddm_primary_exchange(binding, expected, NULL, 0))
        ;
}

/* Software flip latch for the virtual output. A next-vsync flip is recorded
 * in `pending` and becomes the scanned binding when the raster clock reports
 * vblank; an immediate flip takes effect at once. The arm runs at DIRQL, so
 * nothing here locks, waits or allocates. `pending` is always written before
 * the flag is raised, so an arm that interleaves with the latch still leaves
 * the newest address scanned. Cancel and retire run under the reporter's
 * lock but can interleave with an arm; they only ever empty `pending`, and
 * an empty `pending` is never latched. */
typedef struct DECLSPEC_ALIGN(16) osvgpu_wddm_flip_latch {
    osvgpu_wddm_primary_binding pending;
    volatile LONG armed;
} osvgpu_wddm_flip_latch;

static __forceinline void osvgpu_wddm_flip_arm(
    osvgpu_wddm_flip_latch *latch, osvgpu_wddm_primary_binding *scanned,
    PVOID allocation, ULONGLONG offset, BOOLEAN immediate)
{
    osvgpu_wddm_primary_publish(&latch->pending, allocation, offset);
    if (immediate) {
        osvgpu_wddm_primary_publish(scanned, allocation, offset);
        InterlockedExchange(&latch->armed, 0);
    } else {
        InterlockedExchange(&latch->armed, 1);
    }
}

/* Vblank: returns TRUE when an armed flip became the scanned binding. */
static __forceinline BOOLEAN osvgpu_wddm_flip_latch_vblank(
    osvgpu_wddm_flip_latch *latch, osvgpu_wddm_primary_binding *scanned)
{
    DECLSPEC_ALIGN(16) LONG64 snapshot[2];
    if (!InterlockedExchange(&latch->armed, 0))
        return FALSE;
    osvgpu_wddm_primary_read(&latch->pending, snapshot);
    if (snapshot[0] == 0 && snapshot[1] == 0)
        return FALSE;
    osvgpu_wddm_primary_publish(scanned, (PVOID)(ULONG_PTR)snapshot[0],
                                (ULONGLONG)snapshot[1]);
    return TRUE;
}

/* A mode change or stop supersedes any flip that has not latched. */
static __forceinline void osvgpu_wddm_flip_cancel(osvgpu_wddm_flip_latch *latch)
{
    InterlockedExchange(&latch->armed, 0);
    osvgpu_wddm_primary_publish(&latch->pending, NULL, 0);
}

/* Drop an unlatched flip to an allocation that is being destroyed. The
 * exchange leaves a newer flip to another allocation in place. */
static __forceinline void osvgpu_wddm_flip_retire(
    osvgpu_wddm_flip_latch *latch, PVOID allocation)
{
    osvgpu_wddm_primary_retire(&latch->pending, allocation);
}

#endif
