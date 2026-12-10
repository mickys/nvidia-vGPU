/* SPDX-License-Identifier: MIT */
/* Reuse the virtual adapter, WDK callbacks and the compiled discovery miniport. */
#include <ntifs.h>
#include <dispmprt.h>
__declspec(dllimport) void __stdcall ExitProcess(unsigned int);
int __cdecl puts(const char *);

void *__cdecl calloc(size_t, size_t);
static PMDL trace_owned_mdl(SIZE_T bytes)
{
    SIZE_T pages = BYTES_TO_PAGES(bytes);
    PMDL mdl = calloc(1, sizeof(MDL) + pages * sizeof(PFN_NUMBER));
    if (!mdl)
        return NULL;
    mdl->MappedSystemVa = calloc(1, bytes);
    if (!mdl->MappedSystemVa)
        return NULL;
    mdl->ByteCount = (ULONG)bytes;
    for (SIZE_T i = 0; i < pages; ++i)
        MmGetMdlPfnArray(mdl)[i] = ((ULONG_PTR)mdl->MappedSystemVa >> PAGE_SHIFT) + i;
    return mdl;
}
static void *unexpected_mdl(void)
{
    puts("unexpected MDL service during NVUMD allocation replay");
    ExitProcess(2);
    return NULL;
}
#define PsGetCurrentThreadId() ((HANDLE)1)
#define MmAllocatePagesForMdl(low, high, skip, bytes) trace_owned_mdl(bytes)
#define MmFreePagesFromMdl(...) ((void)unexpected_mdl())
#define IoAllocateMdl(...) unexpected_mdl()
#define MmProbeAndLockPages(...) ((void)unexpected_mdl())
#define MmMapLockedPagesSpecifyCache(mdl, ...) ((mdl)->MappedSystemVa)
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
    const UCHAR *out;
    ULONG out_bytes, allocation;
    ULONGLONG guest_fence;
    ULONG sync;
    ULONGLONG wait_value;
    const UCHAR *query_reply;
    ULONG query_bytes;
    ULONGLONG reported_bytes;
    BOOLEAN missing_status;
};
#include OSVGPU_TRACE_FIXTURE
#include "nvumd_geometry_fixture.h"
#include "trace_replay_paging.inc"

/* Entries are scoped to one fixture process. A range may begin after device
 * creation, in which case the caller supplies the original stand-in device. */
struct trace_handle { ULONG guest; HANDLE local; };
static struct trace_handle devices[RTL_NUMBER_OF(trace_calls)], contexts[RTL_NUMBER_OF(trace_calls)];
static ULONG device_count, context_count;

static HANDLE lookup(const struct trace_handle *handles, ULONG count, ULONG guest)
{
    while (count)
        if (handles[--count].guest == guest)
            return handles[count].local;
    return NULL;
}

/* A captured handle and extent can seed VidMm-model dependencies even when
 * the original allocation callback itself cannot be exercised. */
static struct replay_section *import_section(const struct trace_call *call, ULONGLONG size)
{
    if (!call->allocation || !size || !NT_SUCCESS((NTSTATUS)call->guest_status))
        return NULL;
    struct replay_section *s = &sections[section_count++];
    s->handle = call->allocation;
    s->resource = call->out_bytes >= 8 ? osvgpu_nvesc_get32(call->out, 4) : 0;
    s->size = size;
    return s;
}

/* KMT handles belong to the guest. The selected calls share a stand-in device
 * and virtual context. Captured guest pointers are never dereferenced. */
static const char *replay_call(const struct trace_call *call,
    osvgpu_wddm_device *device, osvgpu_wddm_context *ctx, NTSTATUS *status)
{
    if (call->missing_status)
        return "guest return not captured";
    const UCHAR *p = call->kmt_input;
    if (!strcmp(call->kind, "CreateDevice")) {
        if (call->kmt_bytes < 16 || call->out_bytes < 16)
            return "missing device creation arguments";
        DXGKARG_CREATEDEVICE args = {.hKmdProcess = device->process};
        *status = osvgpu_wddm_create_device(&adapter, &args);
        if (NT_SUCCESS(*status))
            devices[device_count++] = (struct trace_handle){osvgpu_nvesc_get32(call->out, 12), args.hDevice};
        return NULL;
    }
    if (!strcmp(call->kind, "CreateContextVirtual")) {
        if (call->kmt_bytes < 36 || call->out_bytes < 36 || call->captured != call->size)
            return "incomplete context creation arguments";
        osvgpu_wddm_device *owner = lookup(devices, device_count, osvgpu_nvesc_get32(p, 0));
        if (!owner || osvgpu_nvesc_get32(p, 12))
            return "context device or flags outside replay model";
        DXGKARG_CREATECONTEXT args = {.NodeOrdinal = osvgpu_nvesc_get32(p, 4),
            .pPrivateDriverData = call->packet, .PrivateDriverDataSize = call->size};
        args.Flags.VirtualAddressing = TRUE;
        *status = osvgpu_wddm_create_context(owner, &args);
        if (NT_SUCCESS(*status))
            contexts[context_count++] = (struct trace_handle){osvgpu_nvesc_get32(call->out, 32), args.hContext};
        return NULL;
    }
    if (!strcmp(call->kind, "DestroyContext")) {
        if (call->kmt_bytes < 4)
            return "short context handle";
        ULONG guest = osvgpu_nvesc_get32(p, 0);
        for (ULONG i = context_count; i; --i) {
            struct trace_handle *h = &contexts[i - 1];
            if (h->guest == guest && h->local) {
                *status = osvgpu_wddm_destroy_context(h->local);
                if (NT_SUCCESS(*status))
                    h->local = NULL;
                return NULL;
            }
        }
        return "context creation unavailable";
    }
    if (strcmp(call->kind, "Escape") && strcmp(call->kind, "CreateAllocation"))
        return replay_paging(call, status);
    if (!call->packet || call->captured != call->size) {
        if (!strcmp(call->kind, "CreateAllocation") && call->count == 1)
            import_section(call, call->reported_bytes);
        return "incomplete private packet";
    }
    if (!strcmp(call->kind, "CreateAllocation")) {
        if (call->count != 1 || call->size != OSVGPU_NVUMD_ALLOC_DESC_BYTES ||
            osvgpu_nvesc_get32(call->packet, 0) != OSVGPU_NVUMD_SIGNATURE)
            return "requires single NVUMD allocation";
        unsigned kind;
        unsigned long long bytes;
        if (!osvgpu_nvumd_alloc_parse(call->packet, call->size, &kind, &bytes) &&
            bytes > sizeof(host_objects[0].frame) / sizeof(ULONGLONG) * PAGE_SIZE &&
            bytes <= (ULONGLONG)OSVGPU_NVUMD_ALLOC_MAX_PAGES * PAGE_SIZE) {
            /* The host cannot create this backing. Import its captured handle
             * and decoded length for subsequent paging-model calls only. */
            import_section(call, bytes);
            return "allocation exceeds stand-in host frame capacity";
        }
        DXGK_ALLOCATIONINFO info = {.pPrivateDriverData = call->packet,
            .PrivateDriverDataSize = call->size};
        DXGKARG_CREATEALLOCATION args = {.NumAllocations = 1, .pAllocationInfo = &info};
        args.Flags.Resource = call->allocation_flags & 1;
        *status = osvgpu_wddm_create_allocation(&adapter, &args);
        if (NT_SUCCESS(*status) && call->allocation) {
            struct replay_section *section = &sections[section_count++];
            /* Reserve the whole placement before the next host allocation. */
            osvgpu_wddm_allocation *created = info.hAllocation;
            host_next_va = max(host_next_va, created->gpu_virtual_address + info.Size);
            section->handle = call->allocation;
            section->size = info.Size;
            section->resource = call->out_bytes >= 8 ? osvgpu_nvesc_get32(call->out, 4) : 0;
            section->cpu_visible = info.FlagsWddm2.CpuVisible;
            printf("allocation #%lu handle=0x%lx size=0x%llx cpu_visible=%u existing_sysmem=%u\n",
                   call->number, section->handle, section->size, section->cpu_visible,
                   info.FlagsWddm2.ExistingSysMem);
        }
        return NULL;
    }
    if (device_count && call->device) {
        osvgpu_wddm_device *owner = lookup(devices, device_count, call->device);
        if (owner && (!call->context || lookup(contexts, context_count, call->context)))
            device = owner;
    }
    if (call->context) {
        osvgpu_wddm_context *captured = lookup(contexts, context_count, call->context);
        if (captured)
            ctx = captured;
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
    ULONG id = osvgpu_nvesc_get32(call->packet, 0x10);
    if (id == 0x0100000f || id == 0x01000021) {
        printf("output #%lu id=0x%08lx bytes=", call->number, id);
        for (ULONG i = 0; i < call->size; ++i)
            printf("%02x", call->packet[i]);
        puts("");
    }
    nvumd_user = NULL;
    return NULL;
}

void mainCRTStartup(void)
{
    virtual_adapter();
    adapter.send_page = host_message;
    static UCHAR geometry_blob[OSVGPU_TEST_GR_BLOB_BYTES];
    osvgpu_test_gr_blob(geometry_blob);
    adapter.nvumd_geometry_valid = osvgpu_test_gr_parse(&adapter.nvumd_geometry, geometry_blob) == 0;
    host_add(HOST_VAS, OSVGPU_VAS_H_OBJECT, 0);
    InitializeListHead(&adapter.clear_reference_allocations);
    osvgpu_wddm_device *device = new_device(new_process(0xf00, FALSE));
    osvgpu_wddm_context *ctx;
    CHECK(open_context(device, TRUE, &ctx) == STATUS_SUCCESS);
    ULONG mismatches = 0, unavailable = 0;
    for (ULONG i = 0; i < RTL_NUMBER_OF(trace_calls); ++i) {
        const struct trace_call *call = &trace_calls[i];
        replay_source = "miniport";
        NTSTATUS status = STATUS_UNSUCCESSFUL;
        const char *reason = replay_call(call, device, ctx, &status);
        printf("#%lu %s guest=0x%08lx ", call->number, call->kind, call->guest_status);
        if (reason) {
            printf("replay=unavailable (%s)\n", reason);
            ++unavailable;
        } else {
            printf("replay=0x%08lx source=%s %s\n", (ULONG)status, replay_source,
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
