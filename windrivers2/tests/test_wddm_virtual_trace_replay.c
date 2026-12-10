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

/* The transport and its PFN tables have separate host tests. Keep the driver's
 * real allocation callback and its reported size while modeling host placement. */
/* DestroyDevice also writes RPC timing diagnostics to the kernel registry. */
#define osvgpu_wddm_record_value(name, type, data, size) ((void)0)
#define osvgpu_wddm_allocate_gpu_backing trace_allocate_gpu_backing
#define mainCRTStartup unused_c6_entry
#define OSVGPU_TEST_EXPECT_NVUMD_CONNECTIONS 1
#include "test_wddm_c6_callbacks.c"
#undef mainCRTStartup
void __cdecl free(void *);

static NTSTATUS trace_allocate_gpu_backing(osvgpu_wddm_adapter *adapter_arg,
                                            osvgpu_wddm_allocation *allocation)
{
    if (!adapter_arg || !allocation->page_count || !allocation->backing_mdl)
        return STATUS_INVALID_PARAMETER;
    allocation->gpu_virtual_address = host_next_va;
    host_next_va += allocation->desc.allocation_bytes;
    return STATUS_SUCCESS;
}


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

/* KMT handles belong to the guest. The selected calls share a stand-in device
 * and virtual context. Captured guest pointers are never dereferenced. */
static const char *replay_call(const struct trace_call *call,
    osvgpu_wddm_device *device, osvgpu_wddm_context *ctx, NTSTATUS *status)
{
#ifdef TRACE_HOST_PLACEMENT
    if (!strcmp(call->kind, "VidMmLeafUpdate")) {
        CHECK(section_count == 1 && call->kmt_bytes >= 36 && call->out_bytes >= 96);
        CHECK(osvgpu_nvesc_get32(call->kmt_input, 32) == sections[0].handle);
        const ULONGLONG va = read64(call->out, 88);
        CHECK(va == TRACE_HOST_PLACEMENT && sections[0].size == TRACE_LEAF_ENTRIES * PAGE_SIZE);
        /* Registry records the first PTE only. Model contiguous remaining PFNs. */
        static DXGK_PTE entries[TRACE_LEAF_ENTRIES];
        for (ULONG i = 0; i < RTL_NUMBER_OF(entries); ++i) {
            entries[i].Valid = 1;
            entries[i].PageAddress = TRACE_FIRST_PFN + i;
        }
        DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE update = {
            .hProcess = ctx->virtual_process, .FirstPteVirtualAddress = va,
            .pPageTableEntries = entries, .NumPageTableEntries = RTL_NUMBER_OF(entries)};
        osvgpu_wddm_gpuva_leaf(&adapter, &update);
        *status = adapter.gpuva_failure;
        printf("map KMT=0x103 leaf_va=0x%llx gpfifo=0x%llx pages=%u maps=%lu function=%lu host=0x%lx\n",
            va, ctx->virtual_process->virtual_channel.gpfifo_gpu_va, TRACE_LEAF_ENTRIES,
            adapter.gpuva_maps, adapter.gpuva_refused_function, adapter.gpuva_refused_result);
        if (NT_SUCCESS(*status))
            CHECK(adapter.gpuva_maps && ctx->virtual_process->virtual_channel.gpfifo_gpu_va != va);
        else
            CHECK(adapter.gpuva_refused_function == 14 && adapter.gpuva_refused_result == 0x51);
        replay_source = "miniport-leaf-registry";
        return NULL;
    }
#endif
#ifdef TRACE_CONNECTIONS
    connections_blob(TRACE_CONNECTIONS - 1);
    CHECK(open_connections_context(device, &ctx) == STATUS_SUCCESS);
    vidmm_maps(ctx->virtual_process, VIRTUAL_VA, 0, 2, FALSE);
    DXGKARG_SUBMITCOMMANDVIRTUAL submit = connections_args(ctx, TRACE_CONNECTIONS, 1);
    adapter.graphics_queue_count = 1;
    NTSTATUS admission = submit_args(&submit);
    *status = adapter.gpuva_virtual_refusal;
    CHECK(NT_SUCCESS(admission) || *status);
    replay_source = "model-admission-reason";
    return NULL;
#endif
#ifdef TRACE_SECOND_OPEN
    if (!strcmp(call->kind, "ModelSharedPrimary")) {
        *status = host_count(HOST_CHANNEL) == 1;
        CHECK(host_count(HOST_CHANNEL) == 1 || host_count(HOST_CHANNEL) == 2);
        replay_source = "model-shared-primary";
        return NULL;
    }
    connections_blob(0);
    CHECK(open_connections_context(device, &ctx) == STATUS_SUCCESS);
    osvgpu_wddm_context *second = NULL;
    *status = open_connections_context(device, &second);
    replay_source = "model-second-open-status";
    return NULL;
#endif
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
    if (!strcmp(call->kind, "DestroyDevice")) {
        if (call->kmt_bytes < 4)
            return "short device handle";
        ULONG guest = osvgpu_nvesc_get32(p, 0);
        for (ULONG i = device_count; i; --i) {
            struct trace_handle *h = &devices[i - 1];
            if (h->guest == guest && h->local) {
                *status = osvgpu_wddm_destroy_device(h->local);
                if (NT_SUCCESS(*status))
                    h->local = NULL;
                return NULL;
            }
        }
        return "device creation unavailable";
    }
    BOOLEAN physical = !strcmp(call->kind, "CreateContext");
    if (physical || !strcmp(call->kind, "CreateContextVirtual")) {
        if (call->kmt_bytes < 36 || call->out_bytes < 36 || call->captured != call->size)
            return "incomplete context creation arguments";
        osvgpu_wddm_device *owner = lookup(devices, device_count, osvgpu_nvesc_get32(p, 0));
        if (!owner || osvgpu_nvesc_get32(p, 12))
            return "context device or flags outside replay model";
        if (physical && (osvgpu_nvesc_get32(p, 24) || read64(p, 16)))
            return "physical context private data unavailable";
        DXGKARG_CREATECONTEXT args = {.NodeOrdinal = osvgpu_nvesc_get32(p, 4),
            .pPrivateDriverData = call->packet, .PrivateDriverDataSize = call->size};
        args.EngineAffinity = osvgpu_nvesc_get32(p, 8);
        args.Flags.VirtualAddressing = !physical;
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
    if (!strcmp(call->kind, "SubmitCommand")) {
        if (call->kmt_bytes < 32 || !call->packet || call->captured != call->size ||
            osvgpu_nvesc_get32(p, 24) != 1 || osvgpu_nvesc_get32(p, 12))
            return "requires one captured context, complete private data and ordinary submit";
        osvgpu_wddm_context *captured = lookup(contexts, context_count, osvgpu_nvesc_get32(p, 28));
        if (captured)
            ctx = captured;
        osvgpu_wddm_process *process = ctx->virtual_process;
        if (!process)
            return "missing virtual process";
        DXGKARG_SUBMITCOMMANDVIRTUAL args = virtual_args(ctx, read64(p, 0),
            osvgpu_nvesc_get32(p, 8), call->number);
        args.pDmaBufferPrivateData = call->packet;
        args.DmaBufferUmdPrivateDataSize = args.DmaBufferPrivateDataSize = call->size;
        static osvgpu_gpuva_space saved;
        saved = process->gpuva;
        admission_space.ops = saved.ops;
        process->gpuva = admission_space;
        /* Queue behind a modeled in-flight head so only admission executes.
         * The KMT trace does not contain GPU execution or interrupt timing. */
        CHECK(adapter.graphics_queue_count == 0);
        adapter.graphics_queue_count = 1;
        *status = submit_args(&args);
        adapter.graphics_queue_count = 0;
        process->gpuva = saved;
        replay_source = captured ? "miniport-queue-admission" : "miniport-standin-context-admission";
        return NULL;
    }
    if (strcmp(call->kind, "Escape") && strcmp(call->kind, "CreateAllocation"))
        return replay_paging(call, status);
    UCHAR descriptor[OSVGPU_NVUMD_ALLOC_DESC_BYTES];
    UCHAR *packet = call->packet;
    if (!strcmp(call->kind, "CreateAllocation")) {
        if (call->count != 1 || call->size != sizeof(descriptor) || !packet ||
            call->captured < OSVGPU_NVUMD_ALLOC_SIZE_OFFSET + sizeof(ULONGLONG) ||
            osvgpu_nvesc_get32(packet, 0) != OSVGPU_NVUMD_SIGNATURE) {
            if (call->count == 1 && call->captured != call->size && call->allocation &&
                call->reported_bytes && NT_SUCCESS((NTSTATUS)call->guest_status)) {
                CHECK(section_count < RTL_NUMBER_OF(sections));
                struct replay_section *section = &sections[section_count++];
                section->handle = call->allocation;
                section->resource = call->out_bytes >= 8 ? osvgpu_nvesc_get32(call->out, 4) : 0;
                section->size = call->reported_bytes;
            }
            return "requires single NVUMD allocation with decoder fields";
        }
        if (call->captured < sizeof(descriptor)) {
            ULONG kind = osvgpu_nvesc_get32(packet, OSVGPU_NVUMD_ALLOC_KIND_OFFSET);
            if (kind != OSVGPU_NVUMD_ALLOC_KIND_DEVICE && kind != OSVGPU_NVUMD_ALLOC_KIND_SYSTEM)
                return "incomplete provisional descriptor";
            /* For these two encodings the decoder's last read ends at 0xce.
             * The callback copies 590 bytes. Poison the unobserved suffix. */
            memset(descriptor, 0xa5, sizeof(descriptor));
            memcpy(descriptor, packet, call->captured);
            packet = descriptor;
            replay_source = "miniport-captured-fields";
        }
        DXGK_ALLOCATIONINFO info = {.pPrivateDriverData = packet,
            .PrivateDriverDataSize = call->size};
        DXGKARG_CREATEALLOCATION args = {.NumAllocations = 1, .pAllocationInfo = &info};
        args.Flags.Resource = call->allocation_flags & 1;
        *status = osvgpu_wddm_create_allocation(&adapter, &args);
        if (NT_SUCCESS(*status) && call->allocation) {
            struct replay_section *section = &sections[section_count++];
            /* Reserve the whole placement before the next host allocation. */
            osvgpu_wddm_allocation *created = info.hAllocation;
            host_next_va = max(host_next_va, created->gpu_virtual_address + info.Size);
            /* The modeled VidMm lock uses its own section. No GPU executes
             * from the callback's placeholder pages during admission replay. */
            free(created->backing_mdl->MappedSystemVa);
            free(created->backing_mdl);
            created->backing_system_address = NULL;
            created->backing_mdl = NULL;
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
    if (!call->packet || call->captured != call->size)
        return "incomplete private packet";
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
#ifdef TRACE_HOST_PLACEMENT
    host_next_va = TRACE_HOST_PLACEMENT;
    host_overlap_rules = TRUE;
#endif
#if defined(TRACE_CONNECTIONS) || defined(TRACE_SECOND_OPEN)
    ctx = NULL;
#else
    CHECK(open_context(device, TRUE, &ctx) == STATUS_SUCCESS);
#endif
    ULONG mismatches = 0, unavailable = 0;
    for (ULONG i = 0; i < RTL_NUMBER_OF(trace_calls); ++i) {
        const struct trace_call *call = &trace_calls[i];
        replay_source = "miniport";
        NTSTATUS status = STATUS_UNSUCCESSFUL;
        const char *reason = replay_call(call, device, ctx, &status);
        printf("#%lu %s %s=0x%08lx ", call->number, call->kind,
               !strncmp(call->kind, "Model", 5) ? "model" : "guest", call->guest_status);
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
