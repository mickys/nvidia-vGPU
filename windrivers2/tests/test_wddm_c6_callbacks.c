/* SPDX-License-Identifier: MIT */
/* Opt-in C6 replay using the current extracted Render, Patch and Submit bodies. */
#include <ntddk.h>
#include <dispmprt.h>
#include "osvgpu/draw.h"
#include "osvgpu/wire.h"
#include "osvgpu/texture.h"

__declspec(dllimport) void __stdcall ExitProcess(unsigned int);
int __cdecl printf(const char *, ...);
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); ExitProcess(1); } } while (0)
typedef enum osvgpu_wddm_publication_state {
    OSVGPU_PUBLICATION_NOT_ATTEMPTED,
    OSVGPU_PUBLICATION_UNCERTAIN,
    OSVGPU_PUBLICATION_POSTED
} osvgpu_wddm_publication_state;
typedef struct osvgpu_wddm_publication {
    ULONGLONG attempt;
    osvgpu_wddm_publication_state state;
    ULONG fence, expected_gpget;
    ULONG semaphore, gpget;
    BOOLEAN sampled, matched;
} osvgpu_wddm_publication;
typedef struct osvgpu_wddm_adapter osvgpu_wddm_adapter;
#include "c6-types.inc"
struct osvgpu_wddm_adapter {
    DECLSPEC_ALIGN(8) volatile LONG64 source_identity_start;
    BOOLEAN graphics_accepting_submissions;
    osvgpu_wddm_publication graphics_publication, graphics_stop_publication;
    BOOLEAN graphics_stop_publication_valid;
    ULONG graphics_stop_queue_count;
    UINT graphics_stop_queue_fences[OSVGPU_WDDM_SUBMIT_QUEUE_SIZE];
    KSPIN_LOCK graphics_submit_lock;
    LIST_ENTRY clear_reference_allocations;
    ULONGLONG clear_reference_sequence;
    osvgpu_wddm_completion_state graphics_completion_state;
    ULONGLONG graphics_completion_generation;
    FAST_MUTEX escape_mutex;
    osvgpu_wddm_submit_packet graphics_queue[OSVGPU_WDDM_SUBMIT_QUEUE_SIZE];
    ULONG graphics_queue_head, graphics_queue_count, graphics_queue_high_water;
    LONG graphics_submit_active, graphics_last_submit_dwords, graphics_last_submit_status;
    LONG graphics_submit_expected_gpget, graphics_submit_poll_count;
    LONG graphics_completion_last_semaphore, graphics_completion_last_gpget;
    LONG graphics_completion_success_count, graphics_completion_timeout_count;
    LONG graphics_queued_fault_fence, graphics_queued_fault_status, graphics_queued_fault_notify;
    LONG graphics_dpc_queue_status, graphics_submit_count, submit_first_reject_stage;
    LONG64 graphics_last_submit_gpu_va, graphics_completed_fence_id, graphics_pending_fence_id;
    LONG64 graphics_last_accepted_packet, graphics_last_published_packet, graphics_last_completed_packet;
    LONG64 graphics_last_reported_fence_id;
    LONG graphics_fence_notify_status, graphics_fence_notify_result;
    ULONG submit_reject_flags, submit_reject_start, submit_reject_end, submit_reject_private_size;
    BOOLEAN preempt_pending, graphics_restart_blocked;
    PEX_TIMER graphics_completion_timer;
    PVOID graphics_userd_page, graphics_gpfifo_page, graphics_push_page, bar0;
    ULONGLONG graphics_push_gpu_va;
    ULONG graphics_work_token;
    osvgpu_wddm_allocation *texture_backing;
    NTSTATUS texture_backing_status;
    DXGKRNL_INTERFACE dxgk;
};

static UINT locks, allocations, frees, doorbells, deletions, notifications, rearms;
static BOOLEAN fail_notify;
static UINT sync_calls, notified_fence, faulted_fence;
static LONG64 breadcrumbs[3];
static ULONG timeout_events;
static UCHAR pool[128][32768];
static void *allocate_pool(SIZE_T bytes)
{
    CHECK(allocations < RTL_NUMBER_OF(pool) && bytes <= sizeof(pool[0]) && !locks);
    memset(pool[allocations],0,bytes);
    return pool[allocations++];
}
#define ExAllocatePool2(flags,bytes,tag) allocate_pool(bytes)
#define ExFreePoolWithTag(p,tag) do { CHECK(p && !locks); ++frees; } while (0)
#undef ExAcquireFastMutex
#undef ExReleaseFastMutex
#define ExAcquireFastMutex(lock) ((void)(lock))
#define ExReleaseFastMutex(lock) ((void)(lock))
#undef KeAcquireSpinLock
#undef KeReleaseSpinLock
#define KeAcquireSpinLock(lock,old) do { CHECK(lock && !locks); *(old)=0; ++locks; } while (0)
#define KeReleaseSpinLock(lock,old) do { CHECK(lock && locks==1 && !(old)); --locks; } while (0)
#define ExSetTimer(timer,due,period,params) (++rearms, TRUE)
#define ExDeleteTimer(timer,cancel,wait,params) (++deletions, TRUE)
#undef WRITE_REGISTER_ULONG
static void doorbell(void);
static void doorbell(void);
#define WRITE_REGISTER_ULONG(reg,value) do { CHECK(locks && value); doorbell(); } while (0)
static void osvgpu_wddm_record_qword(PCWSTR name,ULONGLONG value)
{ UNREFERENCED_PARAMETER(name); UNREFERENCED_PARAMETER(value); }
static void osvgpu_wddm_queue_graphics_snapshot(osvgpu_wddm_adapter *adapter)
{ UNREFERENCED_PARAMETER(adapter); }
static void osvgpu_wddm_queue_graphics_timeout_snapshot(osvgpu_wddm_adapter *adapter,
    ULONG polls,ULONG sema,ULONG gpget,ULONG expected,ULONG count)
{
    CHECK(locks && polls==5000 && count==1 && sema==OSVGPU_HOST_SEMA_C && gpget==expected);
    breadcrumbs[0]=adapter->graphics_last_accepted_packet;
    breadcrumbs[1]=adapter->graphics_last_published_packet;
    breadcrumbs[2]=adapter->graphics_last_completed_packet;
    ++timeout_events;
}
static NTSTATUS APIENTRY synchronize(HANDLE h,PKSYNCHRONIZE_ROUTINE callback,PVOID context,
    ULONG message,PBOOLEAN ran)
{
    CHECK(!h && !locks && !message);
    ++sync_calls;
    if (fail_notify) return STATUS_UNSUCCESSFUL;
    *ran=callback(context);
    return STATUS_SUCCESS;
}
static VOID APIENTRY notify(HANDLE h,DXGKARGCB_NOTIFY_INTERRUPT_DATA *data)
{
    CHECK(!h && !locks);
    if (data->InterruptType == DXGK_INTERRUPT_DMA_COMPLETED) {
        ++notifications;
        notified_fence=data->DmaCompleted.SubmissionFenceId;
    } else {
        CHECK(data->InterruptType==DXGK_INTERRUPT_DMA_FAULTED);
        faulted_fence=data->DmaFaulted.FaultedFenceId;
    }
}
static BOOLEAN APIENTRY queue_dpc(HANDLE h)
{ CHECK(!h); return TRUE; }
static NTSTATUS osvgpu_wddm_finish_preemption(osvgpu_wddm_adapter *adapter)
{ CHECK(adapter && !locks); return STATUS_SUCCESS; }

static NTSTATUS osvgpu_wddm_prepare_texture_backing(osvgpu_wddm_adapter *adapter)
{
    CHECK(adapter->texture_backing);
    return adapter->texture_backing_status;
}

enum { STAGE_OK, STAGE_NO_MDL, STAGE_SHORT_MDL, STAGE_NO_SYSTEM_VA };
static NTSTATUS osvgpu_wddm_setup_graphics_channel(osvgpu_wddm_adapter *a)
{ return a ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER; }
static void osvgpu_wddm_record_binary(PCWSTR name, const void *data, SIZE_T bytes)
{ (void)name; (void)data; (void)bytes; }
static NTSTATUS osvgpu_wddm_mode_result(UINT op, NTSTATUS status)
{ (void)op; return status; }
static NTSTATUS osvgpu_wddm_setup_twod(osvgpu_wddm_adapter *a)
{ (void)a; return STATUS_NOT_SUPPORTED; }
static BOOLEAN osvgpu_wddm_copy_surface(const osvgpu_wddm_allocation *a, osvgpu_twod_surface *s)
{ (void)a; (void)s; return FALSE; }
static NTSTATUS osvgpu_wddm_render_color_copy(HANDLE h, INOUT_PDXGKARG_RENDER args)
{ (void)h; (void)args; return STATUS_NOT_SUPPORTED; }
#define __try
#define __except(x) if (0)
#undef PsGetCurrentProcessId
#define PsGetCurrentProcessId() ((HANDLE)0)
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
#define OSVGPU_WDDM_CLEAR_REFERENCE_KIND 2u
#define OSVGPU_WDDM_CLEAR_PATCH_ID 1u
#define OSVGPU_WDDM_CLEAR_PATCH_CONFIRMED 0x43503643u

static BOOLEAN osvgpu_wddm_clear_reference_shape(
    const osvgpu_wddm_allocation *a)
{
    return !a->is_standard && !a->owns_backing_pages &&
        a->desc.format == OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM &&
        a->desc.flags == (OSVGPU_UMD_RESOURCE_TILED_MIPS |
                         (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT));
}

static BOOLEAN osvgpu_wddm_clear_reference_fixed(
    const osvgpu_wddm_allocation *a)
{
    return osvgpu_wddm_clear_reference_shape(a) && a->backing_mdl &&
        a->memory_registered && a->virtual_reserved && a->memory_handle &&
        a->virtual_handle && a->gpu_virtual_address;
}

static BOOLEAN osvgpu_wddm_clear_reference_register(
    osvgpu_wddm_adapter *adapter, osvgpu_wddm_allocation *a)
{
    KIRQL irql;
    if (!osvgpu_wddm_clear_reference_fixed(a))
        return FALSE;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
    if (adapter->clear_reference_sequence != (ULONGLONG)-1) {
        a->clear_reference_id = ++adapter->clear_reference_sequence;
        InsertTailList(&adapter->clear_reference_allocations,
                       &a->clear_reference_link);
    }
    KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
    return a->clear_reference_id != 0;
}

static VOID osvgpu_wddm_clear_reference_detach(
    osvgpu_wddm_adapter *adapter, osvgpu_wddm_allocation *a)
{
    KIRQL irql;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
    if (a->clear_reference_id) {
        RemoveEntryList(&a->clear_reference_link);
        a->clear_reference_id = 0;
    }
    KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
}

/* Hold graphics_submit_lock. Never dereference a recorded allocation
 * pointer: only objects still linked in this adapter are examined. */
static const osvgpu_wddm_allocation *osvgpu_wddm_clear_reference_lookup(
    const osvgpu_wddm_adapter *adapter, const osvgpu_wddm_dma_private *data)
{
    const ULONGLONG id = data->clear_reference.generation;
    const ULONGLONG va = data->clear_reference.host_va;
    const ULONG word = OSVGPU_NV9097_CLEAR_ADDRESS_DWORD;
    if (!id || !va || data->dma_bytes != OSVGPU_NV9097_CLEAR_DWORDS * sizeof(ULONG) ||
        data->has_textures)
        return NULL;
    const ULONG *dma = data->clear_reference.dma;
    if (dma[word - 1] != 0x20020200u || dma[word] != (ULONG)(va >> 32) ||
        dma[word + 1] != (ULONG)va)
        return NULL;
    const LIST_ENTRY *head = &adapter->clear_reference_allocations;
    for (const LIST_ENTRY *entry = head->Flink; entry != head; entry = entry->Flink) {
        const osvgpu_wddm_allocation *a =
            CONTAINING_RECORD(entry, osvgpu_wddm_allocation, clear_reference_link);
        if (a->clear_reference_id == id)
            return a->gpu_virtual_address == va && osvgpu_wddm_clear_reference_fixed(a)
                ? a : NULL;
    }
    return NULL;
}
#endif

#include "c6-render.inc"
#include "c6-queue.inc"

static osvgpu_wddm_adapter adapter;
static osvgpu_wddm_device device={.magic=OSVGPU_WDDM_DEVICE_MAGIC,.adapter=&adapter};
static osvgpu_wddm_context context={.magic=OSVGPU_WDDM_CONTEXT_MAGIC,.device=&device};
static ULONG push[1024], userd[1024], fifo[OSVGPU_CHANNEL_ENTRIES*2];
static PEX_TIMER timer=(PEX_TIMER)1;
static ULONG *sema=(ULONG *)((PUCHAR)push+OSVGPU_GRAPHICS_SEMA_CPU_OFF+0x20);
static ULONG *gpget=(ULONG *)((PUCHAR)userd+OSVGPU_USERD_GPGET_OFF);
static ULONG *gpput=(ULONG *)((PUCHAR)userd+OSVGPU_USERD_GPPUT_OFF);

char *__cdecl getenv(const char *);


enum { MAX_WORDS=OSVGPU_GRAPHICS_SEMA_CPU_OFF/4, STOCK_BYTES=2644, LEGACY_BYTES=2508 };
static struct test_submission {
    uint32_t dma[MAX_WORDS], expected[MAX_WORDS];
    osvgpu_wddm_dma_private private, expected_private;
    ULONG bytes;
} packets[5];
static struct osvgpu_texture_pools pool_image;
static osvgpu_wddm_allocation texture={
    .backing_system_address=&pool_image,.owns_backing_pages=TRUE,
    .gpu_virtual_address=0x3f00000000ULL,.desc={.allocation_bytes=sizeof(pool_image)}
};
static osvgpu_wddm_allocation backing[9];
static MDL mdls[9];
static DXGK_ALLOCATIONLIST refs[9];
static struct osvgpu_draw_allocation views[9];
static struct osvgpu_wddm_indexed_draw command;
static D3DDDI_PATCHLOCATIONLIST sites[12], sentinel[12];
static UINT published;
static void doorbell(void)
{
    CHECK(published<5);
    const struct test_submission *p=&packets[published++];
    CHECK(p->bytes && !memcmp(push,p->expected,p->bytes));
    if(p->expected_private.has_textures)
        CHECK(!memcmp(&pool_image,&p->expected_private.textures,sizeof(pool_image)));
    ++doorbells;
}
static void complete(void)
{
    *sema=OSVGPU_HOST_SEMA_C;
    *gpget=*gpput;
    osvgpu_wddm_graphics_completion_timer(timer,&adapter);
}
static void ordinary(void)
{
    static const UCHAR recorded_clear[] = {0x4f, 0x56, 0x47, 0x43, 0x01, 0x00, 0x00, 0x00, 0x38, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0x03, 0x00, 0x00, 0x58, 0x02, 0x00, 0x00, 0x80, 0x0c, 0x00, 0x00, 0x1c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xbb, 0x15, 0xb1, 0x3e, 0xbb, 0x15, 0xb1, 0x3e, 0x26, 0x9d, 0x31, 0x3f, 0x00, 0x00, 0x80, 0x3f, 0x01, 0x00, 0x00, 0x00, 0xd5, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x4f, 0x47, 0x56, 0x52, 0x01, 0x00, 0x00, 0x00, 0x38, 0x00, 0x00, 0x00, 0x20, 0x03, 0x00, 0x00, 0x58, 0x02, 0x00, 0x00, 0x80, 0x0c, 0x00, 0x00, 0x1c, 0x00, 0x00, 0x00, 0x02, 0x01, 0x00, 0x00, 0x00, 0x50, 0x1d, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xbe, 0x05, 0x4f, 0x7f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    osvgpu_wddm_command c;
    osvgpu_wddm_allocation a={.magic=OSVGPU_WDDM_ALLOCATION_MAGIC,
        .backing_mdl=&mdls[0],.gpu_virtual_address=0x3200000000ULL};
    UINT count,id,write;
    CHECK(sizeof(recorded_clear)==sizeof(c)+12+sizeof(a.desc));
    memcpy(&c,recorded_clear,sizeof(c));
    memcpy(&count,recorded_clear+sizeof(c),4);
    memcpy(&id,recorded_clear+sizeof(c)+4,4);
    memcpy(&write,recorded_clear+sizeof(c)+8,4);
    memcpy(&a.desc,recorded_clear+sizeof(c)+12,sizeof(a.desc));
    CHECK(count==1 && write);
    DXGK_ALLOCATIONLIST list={.hDeviceSpecificAllocation=&a,.WriteOperation=1};
    CHECK(c.width==800 && c.height==600 && c.format==28 && !c.reserved &&
        a.desc.flags==(OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT)));
    a.backing_mdl->ByteCount=a.desc.allocation_bytes;
    a.memory_registered=a.virtual_reserved=TRUE;
    a.memory_handle=10; a.virtual_handle=20;
    list.SegmentId=1;
    list.PhysicalAddress.QuadPart=0xc0123000;
    struct test_submission *p=&packets[0];
    DXGKARG_RENDER args={.pCommand=&c,.CommandLength=sizeof(c),.pDmaBuffer=p->dma,
        .DmaSize=MAX_WORDS*4,.pDmaBufferPrivateData=&p->private,
        .DmaBufferPrivateDataSize=sizeof(p->private),.pAllocationList=&list,
        .AllocationListSize=1,.pPatchLocationListOut=sites,.PatchLocationListOutSize=12};
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
    CHECK(osvgpu_wddm_render_clear(&context,&args)==STATUS_INVALID_PARAMETER &&
          !p->private.magic && args.pDmaBuffer==p->dma && args.pPatchLocationListOut==sites);
    CHECK(osvgpu_wddm_clear_reference_register(&adapter,&a));
    memset(p->dma,0xa5,sizeof(p->dma));
    memset(sites,0x5a,sizeof(sites));
    memcpy(sentinel,sites,sizeof(sites));
    args.PatchLocationListOutSize=0;
    CHECK(osvgpu_wddm_render_clear(&context,&args)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);
    args.PatchLocationListOutSize=1;
    args.DmaSize=436;
    CHECK(osvgpu_wddm_render_clear(&context,&args)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);
    CHECK(!p->private.magic && args.pDmaBuffer==p->dma && args.pPatchLocationListOut==sites &&
        !args.MultipassOffset && p->dma[0]==0xa5a5a5a5 && !memcmp(sites,sentinel,sizeof(sites)));
    args.DmaSize=440;
    args.pPatchLocationListOut=NULL;
    CHECK(osvgpu_wddm_render_clear(&context,&args)==STATUS_INVALID_PARAMETER);
    args.pPatchLocationListOut=sites;
    list.WriteOperation=0;
    CHECK(osvgpu_wddm_render_clear(&context,&args)==STATUS_INVALID_PARAMETER);
    list.WriteOperation=1;
    a.is_standard=TRUE;
    args.PatchLocationListOutSize=0;
    CHECK(osvgpu_wddm_render_clear(&context,&args)==STATUS_SUCCESS &&
        args.pPatchLocationListOut==sites && !memcmp(sites,sentinel,sizeof(sites)));
    a.is_standard=FALSE;
    args.pDmaBuffer=p->dma;
    args.PatchLocationListOutSize=1;
#else
    args.PatchLocationListOutSize=0;
#endif
    CHECK(osvgpu_wddm_render_clear(&context,&args)==STATUS_SUCCESS && p->private.reserved == (OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE ? 2u : 0u) &&
        !p->private.has_textures && p->private.dma_bytes==440);
    p->bytes=p->private.dma_bytes;
    memcpy(p->expected,p->dma,p->bytes);
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
    CHECK(args.pPatchLocationListOut==sites+1 && sites[0].AllocationIndex==0 &&
          sites[0].SlotId==2 && sites[0].PatchOffset==OSVGPU_NV9097_CLEAR_ADDRESS_DWORD*4 &&
          !sites[0].AllocationOffset && !sites[0].SplitOffset && sites[0].DriverId==1);
    const UINT word=sites[0].PatchOffset/4;
    CHECK(p->dma[word-1]==0x20020200 && p->dma[word]==(ULONG)(a.gpu_virtual_address>>32) &&
          p->dma[word+1]==(ULONG)a.gpu_virtual_address);
    DXGKARG_PATCH patch={
        .hContext=&context,.pDmaBuffer=p->dma,.DmaBufferSize=p->bytes,
        .pDmaBufferPrivateData=&p->private,.DmaBufferPrivateDataSize=sizeof(p->private),
        .DmaBufferPrivateDataSubmissionEndOffset=sizeof(p->private),
        .DmaBufferSubmissionEndOffset=p->bytes,.pAllocationList=&list,
        .AllocationListSize=1,.pPatchLocationList=sites,.PatchLocationListSize=1,
        .PatchLocationListSubmissionLength=1
    };
    DXGKARG_SUBMITCOMMAND early_submit={
        .hContext=&context,.DmaBufferSize=p->bytes,.DmaBufferSubmissionEndOffset=p->bytes,
        .pDmaBufferPrivateData=&p->private,.DmaBufferPrivateDataSize=sizeof(p->private),
        .DmaBufferPrivateDataSubmissionEndOffset=sizeof(p->private),.SubmissionFenceId=1
    };
    CHECK(!NT_SUCCESS(osvgpu_wddm_submit_command(&adapter,&early_submit)));
    CHECK(!doorbells && !adapter.graphics_queue_count);
    list.WriteOperation=0;
    CHECK(osvgpu_wddm_patch_dma_buffer(&adapter,&patch)==STATUS_INVALID_PARAMETER);
    list.WriteOperation=1;
    for(UINT j=0;j<2;++j) {
        list.PhysicalAddress.QuadPart+=4096;
        NTSTATUS ps=osvgpu_wddm_patch_dma_buffer(&adapter,&patch);
        printf("patch status=%lx cmp=%d marker=%lx\n",(unsigned long)ps,memcmp(p->dma,p->expected,p->bytes),(unsigned long)p->private.clear_reference.patch_confirmed);
        CHECK(ps==STATUS_SUCCESS && !memcmp(p->dma,p->expected,p->bytes));
    }
    /* VidSch may supply a different CPU alias and a nonzero DMA start. */
    ULONG alternate[OSVGPU_NV9097_CLEAR_DWORDS + 4] = {0};
    memcpy(alternate + 4, p->dma, p->bytes);
    patch.pDmaBuffer = alternate;
    patch.DmaBufferSize = p->bytes + 16;
    patch.DmaBufferSubmissionStartOffset = 16;
    patch.DmaBufferSubmissionEndOffset = p->bytes + 16;
    sites[0].PatchOffset += 16;
    CHECK(osvgpu_wddm_patch_dma_buffer(&adapter, &patch) == STATUS_SUCCESS);
    CHECK(!memcmp(alternate + 4, p->expected, p->bytes));
    alternate[4 + word] ^= 1;
    CHECK(osvgpu_wddm_patch_dma_buffer(&adapter, &patch) == STATUS_INVALID_PARAMETER);
    CHECK(!NT_SUCCESS(osvgpu_wddm_submit_command(&adapter, &early_submit)));
    sites[0].PatchOffset -= 16;
    patch.pDmaBuffer = p->dma;
    patch.DmaBufferSize = p->bytes;
    patch.DmaBufferSubmissionStartOffset = 0;
    patch.DmaBufferSubmissionEndOffset = p->bytes;
    CHECK(osvgpu_wddm_patch_dma_buffer(&adapter, &patch) == STATUS_SUCCESS);
    ++sites[0].PatchOffset;
    CHECK(osvgpu_wddm_patch_dma_buffer(&adapter,&patch)==STATUS_INVALID_PARAMETER);
    --sites[0].PatchOffset;
    CHECK(!NT_SUCCESS(osvgpu_wddm_submit_command(&adapter,&early_submit)));
    CHECK(!doorbells && !adapter.graphics_queue_count);
    CHECK(osvgpu_wddm_patch_dma_buffer(&adapter,&patch)==STATUS_SUCCESS);
    patch.PatchLocationListSubmissionStart = patch.PatchLocationListSize + 1;
    CHECK(osvgpu_wddm_patch_dma_buffer(&adapter,&patch)==STATUS_INVALID_PARAMETER);
    patch.PatchLocationListSubmissionStart = 0;
    CHECK(!NT_SUCCESS(osvgpu_wddm_submit_command(&adapter,&early_submit)));
    CHECK(!doorbells && !adapter.graphics_queue_count);
    CHECK(osvgpu_wddm_patch_dma_buffer(&adapter,&patch)==STATUS_SUCCESS);
    printf("Malformed Patch retry invalidated previous confirmation\n");
#endif
    DXGKARG_SUBMITCOMMAND submit={
        .hContext=&context,.DmaBufferSize=p->bytes,.DmaBufferSubmissionEndOffset=p->bytes,
        .pDmaBufferPrivateData=&p->private,.DmaBufferPrivateDataSize=sizeof(p->private),
        .DmaBufferPrivateDataSubmissionEndOffset=sizeof(p->private),.SubmissionFenceId=1
    };
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
    osvgpu_wddm_clear_reference_detach(&adapter,&a);
    CHECK(osvgpu_wddm_clear_reference_register(&adapter,&a));
    CHECK(osvgpu_wddm_patch_dma_buffer(&adapter,&patch)==STATUS_INVALID_PARAMETER);
    CHECK(!NT_SUCCESS(osvgpu_wddm_submit_command(&adapter,&submit)));
    CHECK(!doorbells && !adapter.graphics_queue_count);
    a.gpu_virtual_address += 0x200000;
    args.pDmaBuffer=p->dma;
    args.pPatchLocationListOut=sites;
    CHECK(osvgpu_wddm_render_clear(&context,&args)==STATUS_SUCCESS);
    CHECK(p->private.clear_reference.generation == a.clear_reference_id &&
          p->dma[word] == (ULONG)(a.gpu_virtual_address >> 32) &&
          p->dma[word + 1] == (ULONG)a.gpu_virtual_address);
    memcpy(p->expected, p->dma, p->bytes);
    p->dma[word+1]^=32;
    CHECK(!NT_SUCCESS(osvgpu_wddm_submit_command(&adapter,&submit)));
    CHECK(!doorbells && !adapter.graphics_queue_count);
    p->dma[word+1]^=32;
    CHECK(!NT_SUCCESS(osvgpu_wddm_submit_command(&adapter,&submit)));
    CHECK(!doorbells && !adapter.graphics_queue_count);
    CHECK(osvgpu_wddm_patch_dma_buffer(&adapter,&patch)==STATUS_SUCCESS);
#endif
    CHECK(osvgpu_wddm_submit_command(&adapter,&submit)==STATUS_SUCCESS);
    CHECK(doorbells==1 && adapter.graphics_queue_count==1);
    complete();
    CHECK(notified_fence==1 && !faulted_fence && !adapter.graphics_queue_count &&
          allocations==frees);
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
    osvgpu_wddm_clear_reference_detach(&adapter,&a);
#endif
    printf("opening clear: mode=%u bytes=440 patch=%u full DMA and fence matched; active retry, repeated Patch, stale generation and prepatch-only Submit controls passed where enabled\n",
        OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE, OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE);
}

void mainCRTStartup(void)
{
    adapter.dxgk.DxgkCbSynchronizeExecution=synchronize;
    adapter.dxgk.DxgkCbNotifyInterrupt=notify;
    adapter.dxgk.DxgkCbQueueDpc=queue_dpc;
    adapter.graphics_completion_timer=timer;
    adapter.graphics_userd_page=userd;
    adapter.graphics_gpfifo_page=fifo;
    adapter.graphics_push_page=push;
    adapter.graphics_push_gpu_va=0x3000000000ULL;
    adapter.graphics_work_token=1;
    adapter.graphics_accepting_submissions=TRUE;
    adapter.texture_backing=&texture;
    adapter.bar0=(void *)1;
    InitializeListHead(&adapter.clear_reference_allocations);
    ordinary();
    ExitProcess(0);
}
