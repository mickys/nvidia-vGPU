// SPDX-License-Identifier: MIT
// Virtual submission through D3DKMT on a guest (card #167, for the native pass
// of #100, card #175). Maps two buffers into the process's VidMm GPU virtual
// address space, makes a context with virtual addressing and submits push
// buffers by GPU virtual address:
//
//   write     one host semaphore release into the second buffer; the fence must
//             complete and the buffer must hold the payload
//   empty     a submission of no bytes; its fence must complete
//   unmapped  commands at a reserved address with nothing mapped; the device
//             must leave the active state (this case runs last, and only when
//             the other two passed)
//
// Needs a miniport built with OSVGPU_INTERNAL_GPUMMU=1. The adapter reset and
// host Xid checks belong to the session that runs this, not to the program.
//
// Usage: test_wddm_virtual_native [--no-unmapped | --map-only | --context-only | --copy]
// --map-only maps the two buffers, makes them resident, frees everything and
// exits: no context and no submission, so no work reaches the GPU (card #182:
// what the miniport does with VidMm's mappings, and with the process's exit).
// --context-only also maps a buffer at 0x700080000 and one at 0x100000000 and
// makes the virtual context, then frees everything: no fence and no
// submission. A miniport built with OSVGPU_INTERNAL_GPUVA_OVERLAP_PROBE asks
// the host its overlap questions in that space before it builds the channel
// (card #175, src/kmd/osvgpu_wddm_gpuva_overlap.inc): a reservation over the
// first page beside a control at its free neighbour, and where the host places
// a page of its own with VidMm's page where it placed one before. The program
// prints the probe's GpuVaOverlap* traces from the registry. A miniport built
// with OSVGPU_INTERNAL_COMPUTE_BIND binds the channel's compute object on
// subchannel 1 as it makes the channel (card #600); --context-only prints its
// GpuVaVirtualComputeBind* traces.
// --copy (card #264) first requires the probe's verdict 1 in the registry (run
// --context-only earlier in the same boot), then runs write and empty, then
// asks the miniport through the context for the process channel's copy object
// (escape 14) and, once bound, submits one FERMI_TWOD_A byte copy of 300 bytes
// from the commands buffer to the target, followed in the same submission by
// the release the D3D12 queue uses (a semaphore release that waits for idle):
//
//   copy      the release's payload must reach the target, and at that moment
//             the 300 bytes must be there with the bytes either side untouched;
//             then the fence must complete and the bytes must still be right,
//             with the device still active. Both checks are printed separately.
//
// A refused bind submits nothing; the device must stay active (exit 4).
//
// Every run prints the program's own SHA-256 first (exe_sha256=), and after
// the context is gone the miniport's count of virtual submissions
// (GpuVaVirtualSubmitTrace), so that a zero-length submission that Windows
// completes without calling the miniport is not taken for one that ran. It
// also prints the host refusal traces (GpuVaRefusedFunctionTrace,
// GpuVaHostResultTrace); a VidMm map refused by the host (function 14, result
// 0x51) prints STOP_VIDMM_MAP_REFUSED and exits 6: stop and report (card #175).
// Exit 0: every case that ran passed (--map-only: every setup step; --context-only:
// the context was made). 1: a case failed. 2: a setup step failed (also: VidMm put
// a --context-only page elsewhere). 3: Windows did not make the virtual context.
// 4 (--copy): the miniport refused the copy object and the device stayed active.
// 5 (--copy): no overlap-probe verdict 1 in the registry; nothing was made.
// 6: the host refused a VidMm map with 0x51 (see above).
#define WIN32_NO_STATUS
#include "native_harness/harness.h"
#include <dxgi1_4.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
#include <bcrypt.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "osvgpu_vulkan_wddm.hpp"
#include "osvgpu/wire.h"
#include "osvgpu/escape.h"

#include "wddm_virtual_copy_words.h"

namespace {

constexpr uint32_t payload = 0x167c0de1u;
constexpr uint32_t untouched = 0xa5a5a5a5u;
constexpr UINT release_bytes = OSVGPU_HOST_SEMA_DWORDS * sizeof(uint32_t);
constexpr DWORD fence_wait_ms = 5000;
// The pages the overlap probe needs (osvgpu_wddm_gpuva_overlap.inc).
constexpr D3DGPU_VIRTUAL_ADDRESS probe_reserve_page = 0x700080000ull;
constexpr D3DGPU_VIRTUAL_ADDRESS probe_bait_page = 0x100000000ull;
constexpr wchar_t trace_key[] = L"SYSTEM\\CurrentControlSet\\Services\\osvgpu-wddm\\Parameters";

// One of the miniport's REG_QWORD traces; false if it is absent.
bool read_trace(const wchar_t *name, unsigned long long &value)
{
    DWORD bytes = sizeof(value);
    value = 0;
    return RegGetValueW(HKEY_LOCAL_MACHINE, trace_key, name, RRF_RT_REG_QWORD, nullptr,
               &value, &bytes) == ERROR_SUCCESS;
}

void print_trace(const wchar_t *name)
{
    unsigned long long value = 0;
    if (read_trace(name, value))
        std::printf("trace %ls=0x%llx\n", name, value);
    else
        std::printf("trace %ls=absent\n", name);
}

// The SHA-256 of this program's own file, so a log names the build that wrote it.
void print_own_hash()
{
    wchar_t path[MAX_PATH];
    const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    unsigned char digest[32] = {};
    bool ok = length > 0 && length < MAX_PATH;
    HANDLE file = ok ? CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr) : INVALID_HANDLE_VALUE;
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    ok = file != INVALID_HANDLE_VALUE &&
        BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 &&
        BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) == 0;
    static unsigned char chunk[65536];
    DWORD got = 0;
    while (ok && ReadFile(file, chunk, sizeof(chunk), &got, nullptr) && got)
        ok = BCryptHashData(hash, chunk, got, 0) == 0;
    ok = ok && BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0;
    if (hash)
        BCryptDestroyHash(hash);
    if (algorithm)
        BCryptCloseAlgorithmProvider(algorithm, 0);
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);
    std::printf("exe=%ls exe_sha256=", ok ? path : L"?");
    for (unsigned char byte : digest)
        std::printf("%02x", ok ? byte : 0u);
    std::printf("%s\n", ok ? "" : " (not computed)");
    std::fflush(stdout);
}

NTSTATUS report(const char *call, NTSTATUS status)
{
    std::printf("kmt=%s status=0x%08lx\n", call, static_cast<unsigned long>(status));
    std::fflush(stdout);
    return status;
}

struct buffer {
    void *cpu = nullptr;
    D3DKMT_HANDLE allocation = 0;
    D3DGPU_VIRTUAL_ADDRESS gpu = 0;
    bool owned = false;
};

struct session {
    D3DKMT_HANDLE adapter = 0, device = 0, paging_queue = 0, paging_sync = 0;
    D3DKMT_HANDLE context = 0, fence = 0;
    const volatile UINT64 *fence_value = nullptr;
    D3DGPU_VIRTUAL_ADDRESS reserved = 0;
    buffer commands, target, reserve_page, bait_page;
};

// A paging operation's fence, waited for on the CPU.
bool wait_paging(const session &s, UINT64 value)
{
    if (!value)
        return true;
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wait{};
    wait.hDevice = s.device;
    wait.ObjectCount = 1;
    wait.ObjectHandleArray = &s.paging_sync;
    wait.FenceValueArray = &value;
    return report("WaitPaging", D3DKMTWaitForSynchronizationObjectFromCpu(&wait)) == STATUS_SUCCESS;
}

bool make_buffer(session &s, buffer &b, const char *name,
    D3DGPU_VIRTUAL_ADDRESS minimum = 0)
{
    b.cpu = VirtualAlloc(nullptr, osvgpu_probe_buffer_bytes, MEM_RESERVE | MEM_COMMIT,
        PAGE_READWRITE);
    if (!b.cpu)
        return false;
    std::memset(b.cpu, 0xa5, osvgpu_probe_buffer_bytes);
    osvgpu_wddm_calls calls{};
    calls.create_allocation = D3DKMTCreateAllocation;
    if (report("CreateAllocation",
            osvgpu_create_probe_buffer(s.device, b.cpu, b.allocation, b.owned, calls)) !=
        STATUS_SUCCESS)
        return false;

    D3DDDI_MAPGPUVIRTUALADDRESS map{};
    map.hPagingQueue = s.paging_queue;
    map.hAllocation = b.allocation;
    map.SizeInPages = osvgpu_probe_buffer_bytes / 4096u;
    map.MinimumAddress = minimum;
    map.Protection.Write = 1;
    NTSTATUS status = report("MapGpuVirtualAddress", D3DKMTMapGpuVirtualAddress(&map));
    if (status != STATUS_SUCCESS && status != STATUS_PENDING)
        return false;
    if (!wait_paging(s, map.PagingFenceValue))
        return false;
    b.gpu = map.VirtualAddress;

    D3DDDI_MAKERESIDENT resident{};
    resident.hPagingQueue = s.paging_queue;
    resident.NumAllocations = 1;
    resident.AllocationList = &b.allocation;
    status = report("MakeResident", D3DKMTMakeResident(&resident));
    if (status != STATUS_SUCCESS && status != STATUS_PENDING)
        return false;
    if (!wait_paging(s, resident.PagingFenceValue))
        return false;
    std::printf("buffer=%s gpu_va=0x%llx\n", name, static_cast<unsigned long long>(b.gpu));
    if (minimum && b.gpu != minimum) {
        // The probe asks nothing in a space without its pages: stop here.
        std::printf("buffer=%s wanted=0x%llx MISPLACED\n", name,
            static_cast<unsigned long long>(minimum));
        return false;
    }
    return b.gpu != 0;
}

// The legacy host semaphore method stream, as the miniport's own fences use it:
// SEMAPHOREA..D, releasing `value` to `address`.
void write_release(void *commands, D3DGPU_VIRTUAL_ADDRESS address, uint32_t value)
{
    const uint32_t push[OSVGPU_HOST_SEMA_DWORDS] = {
        OSVGPU_HOST_SEMA_HDR, static_cast<uint32_t>(address >> 32),
        static_cast<uint32_t>(address), value, OSVGPU_HOST_SEMA_D,
    };
    std::memcpy(commands, push, sizeof(push));
    FlushProcessWriteBuffers();
}

NTSTATUS submit(const session &s, D3DGPU_VIRTUAL_ADDRESS commands, UINT bytes)
{
    D3DKMT_SUBMITCOMMAND command{};
    command.Commands = commands;
    command.CommandLength = bytes;
    command.BroadcastContextCount = 1;
    command.BroadcastContext[0] = s.context;
    std::printf("submit gpu_va=0x%llx bytes=%u\n", static_cast<unsigned long long>(commands), bytes);
    return report("SubmitCommand", D3DKMTSubmitCommand(&command));
}

// Signals the monitored fence behind the work queued on the context and waits.
// `name` labels the case the fence follows.
bool fence_completes(session &s, UINT64 value, const char *name)
{
    D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU signal{};
    signal.hContext = s.context;
    signal.ObjectCount = 1;
    signal.ObjectHandleArray = &s.fence;
    signal.MonitoredFenceValueArray = &value;
    if (report("SignalSynchronizationObjectFromGpu",
            D3DKMTSignalSynchronizationObjectFromGpu(&signal)) != STATUS_SUCCESS)
        return false;
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event)
        return false;
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wait{};
    wait.hDevice = s.device;
    wait.ObjectCount = 1;
    wait.ObjectHandleArray = &s.fence;
    wait.FenceValueArray = &value;
    wait.hAsyncEvent = event;
    const NTSTATUS status = report("WaitFence", D3DKMTWaitForSynchronizationObjectFromCpu(&wait));
    const DWORD waited = status == STATUS_SUCCESS || status == STATUS_PENDING ?
        WaitForSingleObject(event, fence_wait_ms) : WAIT_FAILED;
    CloseHandle(event);
    std::printf("fence=%llu case=%s wanted=%llu seen=%llu wait=0x%08lx %s\n",
        static_cast<unsigned long long>(value), name,
        static_cast<unsigned long long>(value),
        static_cast<unsigned long long>(s.fence_value ? *s.fence_value : 0),
        static_cast<unsigned long>(waited),
        waited == WAIT_OBJECT_0 ? "COMPLETED" : "NOT_COMPLETED");
    return waited == WAIT_OBJECT_0;
}

UINT execution_state(const session &s)
{
    D3DKMT_GETDEVICESTATE state{};
    state.hDevice = s.device;
    state.StateType = D3DKMT_DEVICESTATE_EXECUTION;
    if (report("GetDeviceState", D3DKMTGetDeviceState(&state)) != STATUS_SUCCESS)
        return 0;
    std::printf("device execution_state=%u\n", static_cast<unsigned>(state.ExecutionState));
    return static_cast<UINT>(state.ExecutionState);
}

bool open_session(session &s, LUID luid, bool probe_pages)
{
    D3DKMT_OPENADAPTERFROMLUID open{};
    open.AdapterLuid = luid;
    if (report("OpenAdapterFromLuid", D3DKMTOpenAdapterFromLuid(&open)) != STATUS_SUCCESS)
        return false;
    s.adapter = open.hAdapter;
    D3DKMT_CREATEDEVICE device{};
    device.hAdapter = s.adapter;
    if (report("CreateDevice", D3DKMTCreateDevice(&device)) != STATUS_SUCCESS)
        return false;
    s.device = device.hDevice;
    D3DKMT_CREATEPAGINGQUEUE queue{};
    queue.hDevice = s.device;
    queue.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
    if (report("CreatePagingQueue", D3DKMTCreatePagingQueue(&queue)) != STATUS_SUCCESS)
        return false;
    s.paging_queue = queue.hPagingQueue;
    s.paging_sync = queue.hSyncObject;
    // --context-only: the two pages the overlap probe needs (card #175).
    return make_buffer(s, s.commands, "commands") && make_buffer(s, s.target, "target") &&
        (!probe_pages || (make_buffer(s, s.reserve_page, "probe_reserve", probe_reserve_page) &&
                          make_buffer(s, s.bait_page, "probe_bait", probe_bait_page)));
}

void close_session(session &s)
{
    if (s.context) {
        D3DKMT_DESTROYCONTEXT destroy{s.context};
        report("DestroyContext", D3DKMTDestroyContext(&destroy));
    }
    if (s.fence) {
        D3DKMT_DESTROYSYNCHRONIZATIONOBJECT destroy{s.fence};
        report("DestroySynchronizationObject", D3DKMTDestroySynchronizationObject(&destroy));
    }
    if (s.reserved) {
        D3DKMT_FREEGPUVIRTUALADDRESS free_va{};
        free_va.hAdapter = s.adapter;
        free_va.BaseAddress = s.reserved;
        free_va.Size = 65536;
        report("FreeGpuVirtualAddress", D3DKMTFreeGpuVirtualAddress(&free_va));
    }
    for (buffer *b : {&s.commands, &s.target, &s.reserve_page, &s.bait_page}) {
        if (b->owned) {
            D3DKMT_DESTROYALLOCATION2 destroy{};
            destroy.hDevice = s.device;
            destroy.phAllocationList = &b->allocation;
            destroy.AllocationCount = 1;
            report("DestroyAllocation2", D3DKMTDestroyAllocation2(&destroy));
        }
    }
    if (s.paging_queue) {
        D3DDDI_DESTROYPAGINGQUEUE destroy{s.paging_queue};
        report("DestroyPagingQueue", D3DKMTDestroyPagingQueue(&destroy));
    }
    if (s.device) {
        D3DKMT_DESTROYDEVICE destroy{s.device};
        report("DestroyDevice", D3DKMTDestroyDevice(&destroy));
    }
    if (s.adapter) {
        D3DKMT_CLOSEADAPTER close{s.adapter};
        report("CloseAdapter", D3DKMTCloseAdapter(&close));
    }
    // The pages go last: an allocation that outlived its destroy still names them.
}

// Card #264: the process channel's copy object, then one byte copy. The
// submission and the two looks at the bytes are tests/wddm_virtual_copy_words.c,
// which test_wddm_virtual_copy_words also runs offline through the stand-in.
constexpr uint32_t copy_payload = 0x264c0de1u;
constexpr UINT copy_source = 2048u + 5u, copy_destination = 1024u + 77u, copy_bytes = 300u;

struct copy_device {
    session *s;
};

int copy_submit(void *context, uint32_t bytes)
{
    session &s = *static_cast<copy_device *>(context)->s;
    FlushProcessWriteBuffers();
    return submit(s, s.commands.gpu, bytes) == STATUS_SUCCESS;
}

int copy_fence(void *context)
{
    return fence_completes(*static_cast<copy_device *>(context)->s, 3, "copy");
}

int copy_active(void *context)
{
    return execution_state(*static_cast<copy_device *>(context)->s) ==
        D3DKMT_DEVICEEXECUTION_ACTIVE;
}

uint64_t copy_now(void *) { return GetTickCount64(); }
void copy_pause(void *) { YieldProcessor(); }

int copy_case(session &s)
{
    osvgpu_escape_packet bind{OSVGPU_ESCAPE_MAGIC, OSVGPU_ESCAPE_VERSION,
        OSVGPU_ESCAPE_BIND_PROCESS_COPY, 0, {}};
    D3DKMT_ESCAPE request{};
    request.hAdapter = s.adapter;
    request.hDevice = s.device;
    request.hContext = s.context;
    request.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    request.pPrivateDriverData = &bind;
    request.PrivateDriverDataSize = sizeof(bind);
    const NTSTATUS bound = report("Escape(BIND_PROCESS_COPY)", D3DKMTEscape(&request));
    std::printf("copy_bind status=0x%08lx packet_status=0x%08x class=0x%x\n",
        static_cast<unsigned long>(bound), bind.status, bind.payload[0]);
    print_trace(L"GpuVaVirtualCopyStatusTrace");
    print_trace(L"GpuVaVirtualCopyStateTrace");
    if (bound != STATUS_SUCCESS || bind.status || bind.payload[0] != 0x902du) {
        const bool active = execution_state(s) == D3DKMT_DEVICEEXECUTION_ACTIVE;
        std::printf("case=copy REFUSED device_active=%d\n", active ? 1 : 0);
        return active ? 4 : 1;
    }

    copy_device device{&s};
    const osvgpu_native_copy_io io{&device, copy_submit, copy_fence, copy_active, copy_now,
        copy_pause};
    const osvgpu_native_copy_layout layout{s.commands.gpu, s.target.gpu,
        osvgpu_probe_buffer_bytes, copy_source, copy_destination, copy_bytes, copy_payload,
        fence_wait_ms};
    osvgpu_native_copy_result r{};
    const int code = osvgpu_native_copy_run(&io, &layout,
        static_cast<unsigned char *>(s.commands.cpu),
        static_cast<volatile unsigned char *>(s.target.cpu), &r);
    if (code == 2)
        return 2;
    std::printf("copy at_release submitted=%d release_seen=%d after_ms=%llu release=0x%08x "
        "wrong_bytes=%u first_wrong=%u guards=%d\n", r.submitted, r.release_seen,
        static_cast<unsigned long long>(r.release_ms), r.at_release.release,
        r.at_release.wrong, r.at_release.first_wrong, r.at_release.guards);
    std::printf("copy after_fence fence=%d release=0x%08x expected=0x%08x wrong_bytes=%u "
        "first_wrong=%u guards=%d device_active=%d\n", r.fenced, r.after_fence.release,
        copy_payload, r.after_fence.wrong, r.after_fence.first_wrong, r.after_fence.guards,
        r.active);
    std::printf("case=copy at_release=%s after_fence=%s %s\n",
        r.at_release_pass ? "PASS" : "FAIL", r.after_fence_pass ? "PASS" : "FAIL",
        code == 0 ? "PASS" : "FAIL");
    return code;
}

int run(session &s, bool unmapped_case, bool context_only, bool copy)
{
    D3DKMT_CREATECONTEXTVIRTUAL context{};
    context.hDevice = s.device;
    context.ClientHint = D3DKMT_CLIENTHINT_DX12;
    const NTSTATUS made = report("CreateContextVirtual", D3DKMTCreateContextVirtual(&context));
    if (context_only) {
        // The probe has written its answers whether or not the context was made.
        static const wchar_t *const names[] = {
            L"Done", L"Verdict", L"VidMm", L"MappedPage", L"BaitVa",
            L"ControlVa", L"ControlStatus", L"ControlResult", L"ControlFree",
            L"ReserveVa", L"ReserveStatus", L"ReserveResult", L"ReserveFree",
            L"PlacedVa", L"PlacedStatus", L"PlacedResult", L"Placement", L"PlacedMapStatus",
            L"FixedControlVa", L"FixedControlStatus", L"FixedControlResult",
            L"FixedControlReturnedVa", L"FixedControlUnmap",
            L"FixedVa", L"FixedStatus", L"FixedResult", L"FixedReturnedVa", L"FixedUnmap",
            L"AliasFree", L"BackingFree", L"PageKept",
            L"GpfifoVa", L"PushVa", L"ChannelMapped",
        };
        for (const wchar_t *name : names) {
            wchar_t full[64];
            std::swprintf(full, 64, L"GpuVaOverlap%lsTrace", name);
            print_trace(full);
        }
        print_trace(L"GpuVaVirtualContextStatusTrace");
        print_trace(L"GpuVaVirtualChannelStageTrace");
        // Card #600 (OSVGPU_INTERNAL_COMPUTE_BIND): the class bound on
        // subchannel 1 in the high half, the host's completion status low.
        print_trace(L"GpuVaVirtualComputeBindTrace");
        print_trace(L"GpuVaVirtualComputeBindValueTrace");
    } else {
        // After a --context-only run this boot: where the host placed this
        // space's first pages (no VidMm page in the way), the placement control.
        print_trace(L"GpuVaOverlapLaterGpfifoVaTrace");
        print_trace(L"GpuVaOverlapLaterPushVaTrace");
        print_trace(L"GpuVaVirtualChannelStageTrace");
    }
    if (made != STATUS_SUCCESS)
        return 3;
    s.context = context.hContext;
    if (context_only)
        return 0;

    D3DKMT_CREATESYNCHRONIZATIONOBJECT2 fence{};
    fence.hDevice = s.device;
    fence.Info.Type = D3DDDI_MONITORED_FENCE;
    if (report("CreateSynchronizationObject2",
            D3DKMTCreateSynchronizationObject2(&fence)) != STATUS_SUCCESS)
        return 2;
    s.fence = fence.hSyncObject;
    s.fence_value = static_cast<const volatile UINT64 *>(
        fence.Info.MonitoredFence.FenceValueCPUVirtualAddress);

    volatile uint32_t *result = static_cast<volatile uint32_t *>(s.target.cpu);
    write_release(s.commands.cpu, s.target.gpu, payload);
    bool fence1 = false, fence2 = false;
    const bool wrote = submit(s, s.commands.gpu, release_bytes) == STATUS_SUCCESS &&
        (fence1 = fence_completes(s, 1, "write")) && *result == payload;
    std::printf("case=write result=0x%08x expected=0x%08x %s\n", *result, payload,
        wrote ? "PASS" : "FAIL");

    const uint32_t before = *result;
    // A zero-length submission: Windows may complete its fence without calling
    // the miniport, so fence 2 alone does not show the virtual path ran.
    const bool empty = submit(s, s.commands.gpu, 0) == STATUS_SUCCESS &&
        (fence2 = fence_completes(s, 2, "empty")) && *result == before;
    const bool still_active = execution_state(s) == D3DKMT_DEVICEEXECUTION_ACTIVE;
    std::printf("case=empty %s\n", empty && still_active ? "PASS" : "FAIL");
    std::printf("fences fence1_write=%s fence2_empty=%s\n", fence1 ? "COMPLETED" : "NOT_COMPLETED",
        fence2 ? "COMPLETED" : "NOT_COMPLETED");
    if (!wrote || !empty || !still_active)
        return 1;
    if (copy)
        return copy_case(s);
    if (!unmapped_case)
        return 0;

    D3DDDI_RESERVEGPUVIRTUALADDRESS reserve{};
    reserve.hPagingQueue = s.paging_queue;
    reserve.Size = 65536;
    const NTSTATUS reserved = report("ReserveGpuVirtualAddress",
        D3DKMTReserveGpuVirtualAddress(&reserve));
    if ((reserved != STATUS_SUCCESS && reserved != STATUS_PENDING) ||
        !wait_paging(s, reserve.PagingFenceValue) || !reserve.VirtualAddress)
        return 2;
    s.reserved = reserve.VirtualAddress;
    // The submission itself may succeed: the refusal puts the device in error.
    (void)submit(s, s.reserved, release_bytes);
    Sleep(1000);
    const UINT state = execution_state(s);
    const bool in_error = state && state != D3DKMT_DEVICEEXECUTION_ACTIVE;
    std::printf("case=unmapped %s\n", in_error ? "PASS" : "FAIL");
    return in_error ? 0 : 1;
}

} // namespace

static int finish(const char *label, int status)
{
    probe_result(stdout, label, status == 0);
    return probe_finish(stdout, status);
}

enum class virtual_mode { full, map, context, copy, skip_unmapped };

static int parse_mode(int, char *const argv[], void *data)
{
    auto &mode = *static_cast<virtual_mode *>(data);
    if (mode != virtual_mode::full)
        return 0;
    if (!std::strcmp(argv[0], "--map-only")) mode = virtual_mode::map;
    else if (!std::strcmp(argv[0], "--context-only")) mode = virtual_mode::context;
    else if (!std::strcmp(argv[0], "--copy")) mode = virtual_mode::copy;
    else if (!std::strcmp(argv[0], "--no-unmapped")) mode = virtual_mode::skip_unmapped;
    else return 0;
    return 1;
}

int main(int argc, char **argv)
{
    probe_options options{};
    auto mode = virtual_mode::full;
    if (!probe_parse(argc, argv, parse_mode, &mode, &options) ||
        options.adapter != PROBE_OURS)
        return finish("arguments", 2);
    const bool map_only = mode == virtual_mode::map;
    const bool context_only = mode == virtual_mode::context;
    const bool copy = mode == virtual_mode::copy;
    const bool unmapped_case = mode == virtual_mode::full;
    print_own_hash();
    unsigned long long submits_before = 0, submits_after = 0;
    const bool had_submits = read_trace(L"GpuVaVirtualSubmitTrace", submits_before);
    IDXGIFactory1 *factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(&factory))))
        return finish("adapter setup", 2);
    LUID luid{};
    bool found = false;
    IDXGIAdapter1 *adapter = nullptr;
    for (UINT i = 0; !found && factory->EnumAdapters1(i, &adapter) == S_OK; ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) && osvgpu_wddm_candidate(desc, desc.AdapterLuid)) {
            luid = desc.AdapterLuid;
            found = true;
        }
        adapter->Release();
    }
    factory->Release();
    if (!found) {
        std::puts("VIRTUAL_NATIVE=NO_ADAPTER");
        return finish("adapter setup", 2);
    }
    session s;
    // --copy is the card #175 gate's client: no context without verdict 1.
    unsigned long long verdict = 0;
    const bool has_verdict = read_trace(L"GpuVaOverlapVerdictTrace", verdict);
    if (copy) {
        std::printf("trace GpuVaOverlapVerdictTrace=%s0x%llx\n", has_verdict ? "" : "absent:",
            verdict);
        if (!has_verdict || verdict != 1) {
            std::puts("VIRTUAL_NATIVE=NO_VERDICT exit=5");
            return finish("overlap verdict", 5);
        }
    }
    const int run_code = open_session(s, luid, context_only) ?
        map_only ? 0 : run(s, unmapped_case, context_only, copy) : 2;
    close_session(s);
    // Written by the miniport when a virtual context is destroyed; it counts
    // the virtual submissions that reached DxgkDdiSubmitCommandVirtual this boot.
    const bool has_submits = read_trace(L"GpuVaVirtualSubmitTrace", submits_after);
    std::printf("driver_virtual_submits before=%s0x%llx after=%s0x%llx delta=%lld\n",
        had_submits ? "" : "absent:", submits_before, has_submits ? "" : "absent:", submits_after,
        static_cast<long long>(submits_after - submits_before));
    print_trace(L"GpuVaVirtualRefusedTrace");
    print_trace(L"GpuVaVirtualRefusalTrace");
    // Card #175's conditions: the channel addresses and the host refusals.
    print_trace(L"GpuVaOverlapLaterGpfifoVaTrace");
    print_trace(L"GpuVaOverlapLaterPushVaTrace");
    print_trace(L"GpuVaOverlapGpfifoVaTrace");
    print_trace(L"GpuVaOverlapPushVaTrace");
    unsigned long long refused_function = 0, host_result = 0;
    const bool has_function = read_trace(L"GpuVaRefusedFunctionTrace", refused_function);
    const bool has_result = read_trace(L"GpuVaHostResultTrace", host_result);
    std::printf("trace GpuVaRefusedFunctionTrace=%s0x%llx\n", has_function ? "" : "absent:",
        refused_function);
    std::printf("trace GpuVaHostResultTrace=%s0x%llx\n", has_result ? "" : "absent:", host_result);
    const bool map_refused = refused_function == 14 && host_result == 0x51;
    if (map_refused)
        std::puts("STOP_VIDMM_MAP_REFUSED function=14 result=0x51: stop and report (card #175)");
    const int code = map_refused ? 6 : run_code;
    std::printf("VIRTUAL_NATIVE=%s exit=%d\n", code == 0 ? map_only ? "MAPPED_ONLY" :
        context_only ? "CONTEXT_ONLY" : "PASS" :
        code == 3 ? "NO_CONTEXT" : code == 4 ? "COPY_REFUSED" : code == 6 ? "STOP_MAP_REFUSED" :
        code == 1 ? "FAIL" : "SETUP_FAILED", code);
    return finish("virtual native", code);
}
