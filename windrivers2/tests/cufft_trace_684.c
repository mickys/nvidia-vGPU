/* Card #594. Four cuFFT plans with the process-local 609 KMT stub hooks. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>
#include <d3dkmthk.h>
#include <cuda.h>
#include <cufft.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "osvgpu/nvumd_alloc.h"
#include "osvgpu/nvumd_escape.h"

#define SYSTEM_CUDA "C:\\Windows\\System32\\nvcuda.dll"
#define STAGED_CUFFT "C:\\spike\\cudalibs2\\cufft64_11.dll"
#define TAIL 20
#define MODULE_LIMIT 128
#define HEX64(x) ((unsigned long long)(x))

/* Same syscall names as nvenc_trace_609, except ShareObjects, which takes
 * multiple arguments and cannot use its single-argument wrapper. */
#define KMT_NAMES(X) \
 X(AcquireKeyedMutex) X(CloseAdapter) X(CreateAllocation) X(CreateContext) \
 X(CreateContextVirtual) X(CreateDevice) X(CreateHwQueue) X(CreatePagingQueue) \
 X(CreateSynchronizationObject) X(DestroyAllocation) X(DestroyAllocation2) \
 X(DestroyContext) X(DestroyDevice) X(DestroyHwQueue) X(DestroyPagingQueue) \
 X(DestroySynchronizationObject) X(EnumAdapters) X(EnumAdapters2) X(EnumAdapters3) \
 X(Escape) X(FreeGpuVirtualAddress) X(GetDeviceState) X(GetSharedPrimaryHandle) \
 X(Lock) X(Lock2) X(MakeResident) X(MapGpuVirtualAddress) X(MarkDeviceAsError) \
 X(OpenAdapterFromDeviceName) X(OpenAdapterFromHdc) X(OpenAdapterFromLuid) \
 X(OpenResource) X(OpenResourceFromNtHandle) X(OpenSynchronizationObject) \
 X(QueryAdapterInfo) X(QueryAllocationResidency) X(QueryResourceInfo) \
 X(QueryVideoMemoryInfo) X(RegisterTrimNotification) X(Render) \
 X(ReserveGpuVirtualAddress) X(SetAllocationPriority) \
 X(SignalSynchronizationObject) X(SubmitCommand) X(SubmitCommandToHwQueue) \
 X(SubmitSignalSyncObjectsToHwQueue) X(SubmitWaitForSyncObjectsToHwQueue) \
 X(Unlock) X(Unlock2) X(WaitForSynchronizationObject) \
 X(WaitForSynchronizationObjectFromCpu) X(WaitForSynchronizationObjectFromGpu) \
 X(CreateSynchronizationObject2) X(SignalSynchronizationObject2) \
 X(WaitForSynchronizationObject2) X(Evict) X(UpdateGpuVirtualAddress) \
 X(SetContextSchedulingPriority) X(QueryStatistics) X(GetContextSchedulingPriority) \
 X(OfferAllocations) X(ReclaimAllocations2) X(OpenSyncObjectFromNtHandle2)

enum kmt_id {
#define X(name) KMT_##name,
    KMT_NAMES(X)
#undef X
    KMT_COUNT
};

static const char *const kmt_names[] = {
#define X(name) #name,
    KMT_NAMES(X)
#undef X
};

struct call {
    unsigned seq, plan;
    DWORD tid;
    enum kmt_id id;
    NTSTATUS status;
    int protocol_failure;
    char detail[768];
};

struct window {
    unsigned plan, begin, end, started, completed, count;
    struct call first_failure, calls[TAIL];
};

typedef NTSTATUS (WINAPI *kmt_fn)(void *);
static kmt_fn real_kmt[KMT_COUNT];
static SRWLOCK trace_lock = SRWLOCK_INIT;
static struct call ring[TAIL], first_failure;
static unsigned sequence, active_plan, started, completed, next, count;

static void start_call(struct call *call)
{
    AcquireSRWLockExclusive(&trace_lock);
    call->seq = ++sequence;
    call->plan = active_plan;
    ++started;
    ReleaseSRWLockExclusive(&trace_lock);
}

static void finish_call(const struct call *call)
{
    AcquireSRWLockExclusive(&trace_lock);
    ring[next] = *call;
    next = (next + 1) % TAIL;
    if (count < TAIL)
        ++count;
    if (active_plan == call->plan) {
        ++completed;
        if (!first_failure.seq && (call->status < 0 || call->protocol_failure))
            first_failure = *call;
    }
    ReleaseSRWLockExclusive(&trace_lock);
}

static unsigned begin_window(unsigned plan)
{
    AcquireSRWLockExclusive(&trace_lock);
    active_plan = plan;
    unsigned begin = sequence;
    started = completed = 0;
    first_failure.seq = 0;
    ReleaseSRWLockExclusive(&trace_lock);
    return begin;
}

static void end_window(struct window *window)
{
    AcquireSRWLockExclusive(&trace_lock);
    window->end = sequence;
    window->started = started;
    window->completed = completed;
    window->first_failure = first_failure;
    window->count = count;
    for (unsigned i = 0; i < count; ++i)
        window->calls[i] = ring[(next + TAIL - count + i) % TAIL];
    active_plan = 0;
    ReleaseSRWLockExclusive(&trace_lock);
}

static void print_call(const char *label, unsigned plan, const struct call *call)
{
    printf("%s plan=%u seq=%u tid=%lu scope=%s call=%s ntstatus=0x%08lx %s\n",
           label, plan, call->seq, (unsigned long)call->tid,
           call->plan == plan ? "plan" : "prior", kmt_names[call->id],
           (unsigned long)(uint32_t)call->status, call->detail);
}

static int read_local(void *out, const void *in, size_t bytes)
{
    SIZE_T copied = 0;
    return in && ReadProcessMemory(GetCurrentProcess(), in, out, bytes, &copied)
        && copied == bytes;
}

static void allocation_detail(struct call *call, const void *arg)
{
    D3DKMT_CREATEALLOCATION a;
    if (!read_local(&a, arg, sizeof(a)))
        return;

    unsigned flags;
    _Static_assert(sizeof(flags) == sizeof(a.Flags), "allocation flag layout");
    memcpy(&flags, &a.Flags, sizeof(flags));
    int used = snprintf(call->detail, sizeof(call->detail),
        "device=0x%x resource=0x%x flags=0x%x count=%u private_bytes=%u",
        a.hDevice, a.hResource, flags, a.NumAllocations, a.PrivateDriverDataSize);
    /*
     * The old Nt thunk serves CreateAllocation and CreateAllocation2. The
     * per-allocation ABI fields we read share a prefix; the two arrays can
     * have different strides. Log only the first entry for a multi-request.
     */
    if (!a.NumAllocations || used < 0 || (size_t)used >= sizeof(call->detail))
        return;
    D3DDDI_ALLOCATIONINFO info;
    if (!read_local(&info, a.pAllocationInfo, sizeof(info)))
        return;

    unsigned char descriptor[OSVGPU_NVUMD_ALLOC_DESC_BYTES];
    unsigned kind = 0;
    unsigned long long bytes = 0;
    int recognized = info.PrivateDriverDataSize == sizeof(descriptor) &&
        read_local(descriptor, info.pPrivateDriverData, sizeof(descriptor)) &&
        osvgpu_nvumd_alloc_parse(descriptor, sizeof(descriptor), &kind, &bytes) == 0;
    snprintf(call->detail + used, sizeof(call->detail) - (size_t)used,
        " first_alloc=0x%x first_private_bytes=%u sysmem_or_section=%u "
        "nvumd_known=%d kind=0x%x bytes=%llu",
        info.hAllocation, info.PrivateDriverDataSize, info.pSystemMem != NULL,
        recognized, kind, bytes);
}

static void escape_detail(struct call *call, const void *arg)
{
    D3DKMT_ESCAPE a;
    if (!read_local(&a, arg, sizeof(a)))
        return;
    unsigned char packet[OSVGPU_NVESC_RM_PARAMS_OFFSET];
    const unsigned size = a.PrivateDriverDataSize;
    const unsigned copied = size < sizeof(packet) ? size : sizeof(packet);
    uint32_t id = 0, command = 0, rm_status = 0;
    int has_rm_status = 0;
    if (copied >= OSVGPU_NVESC_ID_OFFSET + 4 &&
        read_local(packet, a.pPrivateDriverData, copied) &&
        osvgpu_nvesc_matches(packet, copied)) {
        id = osvgpu_nvesc_get32(packet, OSVGPU_NVESC_ID_OFFSET);
        if (call->status >= 0 && id == OSVGPU_NVESC_RM_CONTROL && copied == sizeof(packet)) {
            command = osvgpu_nvesc_get32(packet, OSVGPU_NVESC_RM_CMD_OFFSET);
            rm_status = osvgpu_nvesc_get32(packet, OSVGPU_NVESC_RM_STATUS_OFFSET);
            has_rm_status = 1;
            call->protocol_failure = rm_status != 0;
        }
    }
    snprintf(call->detail, sizeof(call->detail),
        "adapter=0x%x device=0x%x context=0x%x type=%u bytes=%u "
        "escape_id=0x%x rm_cmd=0x%x rm_status_valid=%d rm_status=0x%x",
        a.hAdapter, a.hDevice, a.hContext, (unsigned)a.Type, size,
        id, command, has_rm_status, rm_status);
}

static void describe_call(struct call *call, const void *arg)
{
#define READ(type) type a; if (!read_local(&a, arg, sizeof(a))) break
#define DETAIL(...) snprintf(call->detail, sizeof(call->detail), __VA_ARGS__)
    switch (call->id) {
    case KMT_CreateAllocation:
        allocation_detail(call, arg);
        break;
    case KMT_Escape:
        escape_detail(call, arg);
        break;
    case KMT_MakeResident: {
        READ(D3DDDI_MAKERESIDENT);
        D3DKMT_HANDLE allocation = 0;
        if (a.NumAllocations)
            read_local(&allocation, a.AllocationList, sizeof(allocation));
        DETAIL("queue=0x%x count=%u first_alloc=0x%x fence=0x%llx trim_bytes=%llu",
            a.hPagingQueue, a.NumAllocations, allocation, HEX64(a.PagingFenceValue),
            HEX64(a.NumBytesToTrim));
        break;
    }
    case KMT_MapGpuVirtualAddress: {
        READ(D3DDDI_MAPGPUVIRTUALADDRESS);
        DETAIL("queue=0x%x alloc=0x%x pages=%llu offset_pages=%llu "
               "base=0x%llx va=0x%llx fence=0x%llx",
            a.hPagingQueue, a.hAllocation, HEX64(a.SizeInPages), HEX64(a.OffsetInPages),
            HEX64(a.BaseAddress), HEX64(a.VirtualAddress), HEX64(a.PagingFenceValue));
        break;
    }
    case KMT_ReserveGpuVirtualAddress: {
        READ(D3DDDI_RESERVEGPUVIRTUALADDRESS);
        DETAIL("adapter=0x%x bytes=%llu base=0x%llx va=0x%llx",
            a.hAdapter, HEX64(a.Size), HEX64(a.BaseAddress), HEX64(a.VirtualAddress));
        break;
    }
    case KMT_FreeGpuVirtualAddress: {
        READ(D3DKMT_FREEGPUVIRTUALADDRESS);
        DETAIL("adapter=0x%x bytes=%llu base=0x%llx",
            a.hAdapter, HEX64(a.Size), HEX64(a.BaseAddress));
        break;
    }
    case KMT_QueryAdapterInfo: {
        READ(D3DKMT_QUERYADAPTERINFO);
        DETAIL("adapter=0x%x type=%u bytes=%u", a.hAdapter, (unsigned)a.Type,
            a.PrivateDriverDataSize);
        break;
    }
    case KMT_QueryVideoMemoryInfo: {
        READ(D3DKMT_QUERYVIDEOMEMORYINFO);
        DETAIL("adapter=0x%x segment_group=%u budget=%llu usage=%llu reservation=%llu",
            a.hAdapter, (unsigned)a.MemorySegmentGroup, HEX64(a.Budget),
            HEX64(a.CurrentUsage), HEX64(a.CurrentReservation));
        break;
    }
    case KMT_CreatePagingQueue: {
        READ(D3DKMT_CREATEPAGINGQUEUE);
        DETAIL("device=0x%x queue=0x%x sync=0x%x", a.hDevice, a.hPagingQueue, a.hSyncObject);
        break;
    }
    case KMT_CreateContextVirtual: {
        READ(D3DKMT_CREATECONTEXTVIRTUAL);
        DETAIL("device=0x%x context=0x%x node=%u bytes=%u", a.hDevice,
            a.hContext, a.NodeOrdinal, a.PrivateDriverDataSize);
        break;
    }
    case KMT_SubmitCommand: {
        READ(D3DKMT_SUBMITCOMMAND);
        DETAIL("context=0x%x contexts=%u command_bytes=%u private_bytes=%u va=0x%llx",
            a.BroadcastContextCount ? a.BroadcastContext[0] : 0, a.BroadcastContextCount,
            a.CommandLength, a.PrivateDriverDataSize, HEX64(a.Commands));
        break;
    }
    case KMT_SubmitCommandToHwQueue: {
        READ(D3DKMT_SUBMITCOMMANDTOHWQUEUE);
        DETAIL("queue=0x%x command_bytes=%u private_bytes=%u va=0x%llx fence=0x%llx",
            a.hHwQueue, a.CommandLength, a.PrivateDriverDataSize,
            HEX64(a.CommandBuffer), HEX64(a.HwQueueProgressFenceId));
        break;
    }
    case KMT_DestroyAllocation:
    case KMT_DestroyAllocation2: {
        /* DestroyAllocation2 adds flags after this common prefix. */
        READ(D3DKMT_DESTROYALLOCATION);
        D3DKMT_HANDLE allocation = 0;
        if (a.AllocationCount)
            read_local(&allocation, a.phAllocationList, sizeof(allocation));
        DETAIL("device=0x%x resource=0x%x count=%u first_alloc=0x%x", a.hDevice,
            a.hResource, a.AllocationCount, allocation);
        break;
    }
    case KMT_Evict: {
        READ(D3DKMT_EVICT);
        D3DKMT_HANDLE allocation = 0;
        if (a.NumAllocations)
            read_local(&allocation, a.AllocationList, sizeof(allocation));
        DETAIL("device=0x%x count=%u first_alloc=0x%x trim_bytes=%llu",
            a.hDevice, a.NumAllocations, allocation, HEX64(a.NumBytesToTrim));
        break;
    }
    case KMT_Lock2: {
        READ(D3DKMT_LOCK2);
        DETAIL("device=0x%x alloc=0x%x", a.hDevice, a.hAllocation);
        break;
    }
    case KMT_Unlock2: {
        READ(D3DKMT_UNLOCK2);
        DETAIL("device=0x%x alloc=0x%x", a.hDevice, a.hAllocation);
        break;
    }
    case KMT_UpdateGpuVirtualAddress: {
        READ(D3DKMT_UPDATEGPUVIRTUALADDRESS);
        DETAIL("device=0x%x context=0x%x sync=0x%x operations=%u fence=0x%llx",
            a.hDevice, a.hContext, a.hFenceObject, a.NumOperations, HEX64(a.FenceValue));
        break;
    }
    default:
        break;
    }
#undef DETAIL
#undef READ
}

static NTSTATUS forward(enum kmt_id id, void *arg)
{
    DWORD saved_error = GetLastError();
    struct call call = {.id = id, .tid = GetCurrentThreadId()};
    start_call(&call);
    SetLastError(saved_error);
    call.status = real_kmt[id](arg);
    saved_error = GetLastError();
    describe_call(&call, arg);
    finish_call(&call);
    SetLastError(saved_error);
    return call.status;
}

#define X(name) static NTSTATUS WINAPI hook_##name(void *arg) { return forward(KMT_##name, arg); }
KMT_NAMES(X)
#undef X

static const kmt_fn hooks[] = {
#define X(name) hook_##name,
    KMT_NAMES(X)
#undef X
};

static unsigned install_hooks(void)
{
    HMODULE win32u = LoadLibraryA("win32u.dll");
    if (!win32u) {
        printf("HOOK setup=load-win32u win32=%lu\n", (unsigned long)GetLastError());
        return 0;
    }
    const size_t stride = 32;
    unsigned char *tramp = VirtualAlloc(NULL, KMT_COUNT * stride, MEM_COMMIT | MEM_RESERVE,
                                         PAGE_EXECUTE_READWRITE);
    if (!tramp) {
        printf("HOOK setup=allocate win32=%lu\n", (unsigned long)GetLastError());
        return 0;
    }
    unsigned installed = 0;
    for (unsigned i = 0; i < KMT_COUNT; ++i) {
        char name[96];
        snprintf(name, sizeof(name), "NtGdiDdDDI%s", kmt_names[i]);
        unsigned char *entry = (unsigned char *)(uintptr_t)GetProcAddress(win32u, name);
        static const unsigned char prefix[] = {0x4c, 0x8b, 0xd1, 0xb8};
        unsigned char stub[32];
        if (!entry || !read_local(stub, entry, sizeof(stub)) ||
            memcmp(stub, prefix, sizeof(prefix)) != 0) {
            printf("HOOK miss=%s reason=%s\n", name, entry ? "unexpected-stub" : "no-export");
            continue;
        }

        /* Same absolute jump and full-stub trampoline as probe 609.
         * Installation is before any CUDA DLL is loaded by this worker. */
        unsigned char jump[] = {0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xe0};
        kmt_fn hook = hooks[i];
        _Static_assert(sizeof(hook) == 8, "x86-64 stub ABI");
        DWORD protection;
        if (!VirtualProtect(entry, sizeof(jump), PAGE_EXECUTE_READWRITE, &protection)) {
            printf("HOOK miss=%s reason=protect win32=%lu\n", name, (unsigned long)GetLastError());
            continue;
        }
        memcpy(tramp + i * stride, stub, stride);
        FlushInstructionCache(GetCurrentProcess(), tramp + i * stride, stride);
        real_kmt[i] = (kmt_fn)(void *)(tramp + i * stride);
        memcpy(jump + 2, &hook, sizeof(hook));
        memcpy(entry, jump, sizeof(jump));
        FlushInstructionCache(GetCurrentProcess(), entry, sizeof(jump));
        if (!VirtualProtect(entry, sizeof(jump), protection, &protection))
            printf("HOOK warning=%s reason=restore-protect win32=%lu\n",
                   name, (unsigned long)GetLastError());
        ++installed;
    }
    printf("HOOK installed=%u total=%u source=win32u create_allocation=%d escape=%d\n",
           installed, (unsigned)KMT_COUNT, real_kmt[KMT_CreateAllocation] != NULL,
           real_kmt[KMT_Escape] != NULL);
    return installed;
}

/* Documented LdrRegisterDllNotification ABI. This callback runs under the
 * loader lock. Keep it to bounded stores and inline atomic operations. */
struct dll_loaded {
    ULONG flags;
    const UNICODE_STRING *full_name, *base_name;
    void *base;
    ULONG image_bytes;
};

struct module_event {
    LONG ready;
    wchar_t name[96];
};

typedef void (CALLBACK *dll_callback)(ULONG, const struct dll_loaded *, void *);
typedef NTSTATUS (NTAPI *register_dll_fn)(ULONG, dll_callback, void *, void **);
typedef NTSTATUS (NTAPI *unregister_dll_fn)(void *);
static struct module_event modules[MODULE_LIMIT];
static LONG module_count;

static void CALLBACK dll_loaded(ULONG reason, const struct dll_loaded *data, void *unused)
{
    (void)unused;
    if (reason != 1)
        return;

    LONG index = __atomic_fetch_add(&module_count, 1, __ATOMIC_RELAXED);
    if (index >= MODULE_LIMIT)
        return;
    struct module_event *event = &modules[index];
    const UNICODE_STRING *name = data->base_name;
    size_t chars = name ? name->Length / sizeof(wchar_t) : 0;
    if (chars >= sizeof(event->name) / sizeof(event->name[0]))
        chars = sizeof(event->name) / sizeof(event->name[0]) - 1;
    for (size_t i = 0; i < chars; ++i)
        event->name[i] = name->Buffer[i];
    event->name[chars] = 0;
    __atomic_store_n(&event->ready, 1, __ATOMIC_RELEASE);
}

static LONG module_position(void)
{
    return __atomic_load_n(&module_count, __ATOMIC_ACQUIRE);
}

static void print_modules(unsigned plan, LONG begin, LONG end)
{
    for (LONG i = begin; i < end && i < MODULE_LIMIT; ++i)
        if (__atomic_load_n(&modules[i].ready, __ATOMIC_ACQUIRE))
            printf("MODULE plan=%u index=%ld basename=%ls\n", plan, (long)i, modules[i].name);
        else
            printf("MODULE plan=%u index=%ld pending=1\n", plan, (long)i);
    if (end > MODULE_LIMIT && end > begin)
        printf("MODULE plan=%u dropped=%ld\n", plan,
               (long)(end - (begin < MODULE_LIMIT ? MODULE_LIMIT : begin)));
}

static HMODULE load_dll(const char *path, DWORD flags)
{
    HMODULE dll = LoadLibraryExA(path, NULL, flags);
    DWORD error = dll ? 0 : GetLastError();
    printf("LOAD path=%s ok=%d win32=%lu\n", path, dll != NULL, (unsigned long)error);
    return dll;
}

#define PROC(api) static __typeof__(&api) p_##api
PROC(cuInit);
PROC(cuDeviceGet);
PROC(cuDevicePrimaryCtxRetain);
PROC(cuCtxSetCurrent);
PROC(cuDevicePrimaryCtxRelease);
PROC(cuMemGetInfo);
PROC(cufftPlan2d);
PROC(cufftDestroy);
#undef PROC

#define BIND(module, api, symbol) \
    do { \
        p_##api = (__typeof__(p_##api))GetProcAddress(module, symbol); \
        if (!p_##api) { printf("SETUP missing=%s\n", symbol); goto done; } \
    } while (0)

#define CUDA_SETUP(api, ...) \
    do { \
        CUresult status = p_##api(__VA_ARGS__); \
        printf("SETUP api=%s cuda_status=%d\n", #api, (int)status); \
        if (status != CUDA_SUCCESS) goto done; \
    } while (0)

struct memory {
    CUresult status;
    size_t free, total;
};

static struct memory gpu_memory(void)
{
    struct memory mem = {0};
    mem.status = p_cuMemGetInfo(&mem.free, &mem.total);
    return mem;
}

struct plan {
    int rows, cols;
    cufftType type;
    const char *name;
};

static int measure(unsigned id, const struct plan *plan)
{
    struct window w = {.plan = id};
    cufftHandle handle = 0;
    struct memory before = gpu_memory();
    printf("BEGIN plan=%u shape=%dx%d type=%s\n", id, plan->rows, plan->cols, plan->name);

    LONG module_begin = module_position();
    w.begin = begin_window(id);
    cufftResult status = p_cufftPlan2d(&handle, plan->rows, plan->cols, plan->type);
    end_window(&w);
    LONG module_end = module_position();

    struct memory after = gpu_memory();
    unsigned in_window = 0;
    for (unsigned i = 0; i < w.count; ++i)
        in_window += w.calls[i].plan == id;
    printf("CASE plan=%u shape=%dx%d type=%s api=cufftPlan2d cufft_status=%d "
           "pid=%lu tid=%lu begin=%u end=%u calls_started=%u calls=%u pending_at_end=%u "
           "tail=%u prior=%u first_failure_seq=%u modules=%ld "
           "before=%d,%zu,%zu after=%d,%zu,%zu\n",
           id, plan->rows, plan->cols, plan->name, (int)status,
           (unsigned long)GetCurrentProcessId(), (unsigned long)GetCurrentThreadId(),
           w.begin, w.end, w.started, w.completed, w.started - w.completed,
           w.count, w.count - in_window, w.first_failure.seq, (long)(module_end - module_begin),
           (int)before.status, before.free, before.total, (int)after.status, after.free, after.total);
    for (unsigned i = 0; i < w.count; ++i)
        print_call("CALL", id, &w.calls[i]);
    if (w.first_failure.seq)
        print_call("FIRST_FAILURE", id, &w.first_failure);
    print_modules(id, module_begin, module_end);

    if (status == CUFFT_SUCCESS) {
        cufftResult destroyed = p_cufftDestroy(handle);
        printf("CLEANUP plan=%u cufftDestroy=%d\n", id, (int)destroyed);
        if (destroyed != CUFFT_SUCCESS)
            return 1;
    }
    return status != CUFFT_SUCCESS;
}

int main(int argc, char **argv)
{
    static const struct plan plans[] = {
        {16, 16, CUFFT_C2C, "C2C"},
        {16, 16, CUFFT_R2C, "R2C"},
        {1080, 1920, CUFFT_C2C, "C2C"},
        {1080, 1920, CUFFT_R2C, "R2C"},
    };
    setvbuf(stdout, NULL, _IONBF, 0);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    if (!SetEnvironmentVariableA("CUDA_DEVICE_MAX_CONNECTIONS", "1")) {
        printf("RESULT cufft_trace_684 FAIL setup=connections win32=%lu\n",
               (unsigned long)GetLastError());
        return 1;
    }
    char cufft_path[MAX_PATH];
    const char *path = STAGED_CUFFT;
    if (argc != 1) {
        if (argc != 3 || strcmp(argv[1], "--cufft") != 0) {
            puts("RESULT cufft_trace_684 FAIL usage=cufft_trace_684.exe [--cufft PATH]");
            return 1;
        }
        DWORD length = GetFullPathNameA(argv[2], sizeof(cufft_path), cufft_path, NULL);
        if (!length || length >= sizeof(cufft_path)) {
            puts("RESULT cufft_trace_684 FAIL setup=cufft-path");
            return 1;
        }
        path = cufft_path;
    }

    unsigned installed = install_hooks();
    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    register_dll_fn register_dll = ntdll ?
        (register_dll_fn)GetProcAddress(ntdll, "LdrRegisterDllNotification") : NULL;
    unregister_dll_fn unregister_dll = ntdll ?
        (unregister_dll_fn)GetProcAddress(ntdll, "LdrUnregisterDllNotification") : NULL;
    void *cookie = NULL;
    NTSTATUS module_status = register_dll && unregister_dll
        ? register_dll(0, dll_loaded, NULL, &cookie) : (NTSTATUS)0xc0000002u;
    printf("HOOK dll_notifications=0x%08lx\n", (unsigned long)(uint32_t)module_status);

    CUdevice device = 0;
    CUcontext context = NULL;
    unsigned attempted = 0, failures = 0, init_calls = 0;
    LONG module_cursor = 0;
    HMODULE cuda = load_dll(SYSTEM_CUDA, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!cuda)
        goto done;
    HMODULE fft = load_dll(path, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!fft)
        goto done;

    BIND(cuda, cuInit, "cuInit");
    BIND(cuda, cuDeviceGet, "cuDeviceGet");
    BIND(cuda, cuDevicePrimaryCtxRetain, "cuDevicePrimaryCtxRetain");
    BIND(cuda, cuCtxSetCurrent, "cuCtxSetCurrent");
    BIND(cuda, cuDevicePrimaryCtxRelease, "cuDevicePrimaryCtxRelease_v2");
    BIND(cuda, cuMemGetInfo, "cuMemGetInfo_v2");
    BIND(fft, cufftPlan2d, "cufftPlan2d");
    BIND(fft, cufftDestroy, "cufftDestroy");

    CUDA_SETUP(cuInit, 0);
    CUDA_SETUP(cuDeviceGet, &device, 0);
    CUDA_SETUP(cuDevicePrimaryCtxRetain, &context, device);
    CUDA_SETUP(cuCtxSetCurrent, context);

    struct window init = {0};
    end_window(&init);
    init_calls = init.completed;
    printf("CONTROL init_calls=%u tail=%u first_failure_seq=%u hook_usable=%d\n",
           init_calls, init.count, init.first_failure.seq, installed && init_calls);
    for (unsigned i = 0; i < init.count; ++i)
        print_call("INIT_CALL", 0, &init.calls[i]);
    if (init.first_failure.seq)
        print_call("FIRST_FAILURE", 0, &init.first_failure);
    module_cursor = module_position();
    print_modules(0, 0, module_cursor);

    for (unsigned i = 0; i < sizeof(plans) / sizeof(plans[0]); ++i) {
        ++attempted;
        failures += measure(attempted, &plans[i]);
    }

done:
    if (!attempted) {
        struct window init_failure = {0};
        end_window(&init_failure);
        init_calls = init_failure.completed;
        for (unsigned i = 0; i < init_failure.count; ++i)
            print_call("INIT_CALL", 0, &init_failure.calls[i]);
        if (init_failure.first_failure.seq)
            print_call("FIRST_FAILURE", 0, &init_failure.first_failure);
        print_modules(0, module_cursor, module_position());
    }
    if (context) {
        CUresult clear = p_cuCtxSetCurrent(NULL);
        CUresult release = p_cuDevicePrimaryCtxRelease(device);
        printf("CLEANUP cuCtxSetCurrent=%d cuDevicePrimaryCtxRelease=%d\n",
               (int)clear, (int)release);
    }
    if (module_status >= 0)
        unregister_dll(cookie);
    int ok = attempted == sizeof(plans) / sizeof(plans[0]) &&
        !failures && installed && init_calls;
    printf("RESULT cufft_trace_684 %s cases=%u failed=%u hooks=%u init_calls=%u\n",
           ok ? "PASS" : "FAIL", attempted, failures, installed, init_calls);
    return !ok;
}
