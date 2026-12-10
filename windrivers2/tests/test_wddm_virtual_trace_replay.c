/* SPDX-License-Identifier: MIT */
/* Reuse the virtual adapter, WDK callbacks and the compiled discovery miniport. */
#include <ntifs.h>
#include <dispmprt.h>
__declspec(dllimport) void __stdcall ExitProcess(unsigned int);
int __cdecl puts(const char *);

/* Section-backed NVUMD allocations never allocate or lock backing pages here. */
static void *unexpected_mdl(void)
{
    puts("unexpected MDL service during NVUMD allocation replay");
    ExitProcess(2);
    return NULL;
}
#define PsGetCurrentThreadId() ((HANDLE)1)
#define MmAllocatePagesForMdl(...) unexpected_mdl()
#define MmFreePagesFromMdl(...) ((void)unexpected_mdl())
#define IoAllocateMdl(...) unexpected_mdl()
#define MmProbeAndLockPages(...) ((void)unexpected_mdl())
#define MmMapLockedPagesSpecifyCache(...) unexpected_mdl()
#define MmUnmapLockedPages(...) ((void)unexpected_mdl())
#define MmUnlockPages(...) ((void)unexpected_mdl())
#define IoFreeMdl(...) ((void)unexpected_mdl())

#define mainCRTStartup unused_c6_entry
#include "test_wddm_c6_callbacks.c"
#undef mainCRTStartup

struct trace_call {
    ULONG number;
    const char *kind;
    ULONG guest_status;
    const UCHAR *kmt_input;
    ULONG kmt_bytes;
    UCHAR *packet;
    ULONG captured, size, device, context, count, allocation_flags, escape_flags;
};
#include OSVGPU_TRACE_FIXTURE

/* KMT handles belong to the guest. The selected calls share a stand-in device
 * and virtual context. Captured guest pointers are never dereferenced. */
static const char *replay_call(const struct trace_call *call,
    osvgpu_wddm_device *device, osvgpu_wddm_context *ctx, NTSTATUS *status)
{
    if (strcmp(call->kind, "Escape") && strcmp(call->kind, "CreateAllocation"))
        return "KMT operation has no replay adapter";
    if (!call->packet || call->captured != call->size)
        return "incomplete private packet";
    if (!strcmp(call->kind, "CreateAllocation")) {
        if (call->count != 1 || call->size != OSVGPU_NVUMD_ALLOC_DESC_BYTES ||
            osvgpu_nvesc_get32(call->packet, 0) != OSVGPU_NVUMD_SIGNATURE)
            return "requires single NVUMD allocation";
        DXGK_ALLOCATIONINFO info = {.pPrivateDriverData = call->packet,
            .PrivateDriverDataSize = call->size};
        DXGKARG_CREATEALLOCATION args = {.NumAllocations = 1, .pAllocationInfo = &info};
        args.Flags.Resource = call->allocation_flags & 1;
        *status = osvgpu_wddm_create_allocation(&adapter, &args);
        return NULL;
    }
    DXGKARG_ESCAPE args = {.hDevice = call->device ? device : NULL,
        .hContext = call->context ? ctx : NULL, .pPrivateDriverData = call->packet,
        .PrivateDriverDataSize = call->size};
    args.Flags.Value = call->escape_flags;
    if (call->size < 0x14 || osvgpu_nvesc_get32(call->packet, 0) != OSVGPU_NVESC_MAGIC)
        return "requires NVUMD escape";
    UCHAR params[OSVGPU_NVESC_RM_PTR_PARAMS_MAX] = {0};
    if (call->size == 0x50 && osvgpu_nvesc_get32(call->packet, 0x10) == 0x05000024) {
        ULONGLONG guest_va;
        memcpy(&guest_va, call->packet + 0x40, sizeof(guest_va));
        nvumd_user_bytes = osvgpu_nvesc_get32(call->packet, 0x48);
        if (guest_va && nvumd_user_bytes <= sizeof(params)) {
            nvumd_user = params;
            memcpy(call->packet + 0x40, &nvumd_user, sizeof(nvumd_user));
        }
    }
    *status = osvgpu_wddm_nvumd_escape_from(&adapter, &args);
    nvumd_user = NULL;
    return NULL;
}

void mainCRTStartup(void)
{
    virtual_adapter();
    osvgpu_wddm_device *device = new_device(new_process(0xf00, FALSE));
    osvgpu_wddm_context *ctx;
    CHECK(open_context(device, TRUE, &ctx) == STATUS_SUCCESS);
    ULONG mismatches = 0, unavailable = 0;
    for (ULONG i = 0; i < RTL_NUMBER_OF(trace_calls); ++i) {
        const struct trace_call *call = &trace_calls[i];
        NTSTATUS status = STATUS_UNSUCCESSFUL;
        const char *reason = replay_call(call, device, ctx, &status);
        printf("#%lu %s guest=0x%08lx ", call->number, call->kind, call->guest_status);
        if (reason) {
            printf("replay=unavailable (%s)\n", reason);
            ++unavailable;
        } else {
            printf("replay=0x%08lx %s\n", (ULONG)status,
                   (ULONG)status == call->guest_status ? "match" : "mismatch");
            mismatches += (ULONG)status != call->guest_status;
        }
    }
    printf("trace replay: %lu calls, %lu mismatches, %lu unavailable\n",
           (ULONG)RTL_NUMBER_OF(trace_calls), mismatches, unavailable);
    const char *expect = getenv("EXPECT");
    ExitProcess(mismatches && !(expect && !strcmp(expect, "fixed")) ? 1 :
                unavailable ? 2 : 0);
}
