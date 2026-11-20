/* SPDX-License-Identifier: MIT */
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
