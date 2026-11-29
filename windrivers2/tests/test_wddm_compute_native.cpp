// SPDX-License-Identifier: MIT
// Runs the private compiler-image compute probe on each matching DXGI adapter.
#define WIN32_NO_STATUS
#include <dxgi1_4.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
#include <cstdint>
#include <cstdio>
#include "osvgpu_vulkan_wddm.hpp"
#include "osvgpu/spirv_compute.h"

static void detail(const D3DKMT_OPENADAPTERFROMLUID *a) { std::printf(" adapter=%08x", a->hAdapter); }
static void detail(const D3DKMT_QUERYADAPTERINFO *a)
{
    if (a->PrivateDriverDataSize < OSVGPU_UMD_ADAPTER_INFO_BASE_BYTES) return;
    const auto *i = static_cast<const osvgpu_umd_adapter_info *>(a->pPrivateDriverData);
    std::printf(" magic=%08x version=%u size=%u device=%04x features=%08x",
        i->magic, i->version, i->size, i->device_id, i->features);
}
static void detail(const D3DKMT_CREATEDEVICE *a) { std::printf(" device=%08x", a->hDevice); }
static void detail(const D3DKMT_CREATECONTEXT *a)
{
    std::printf(" context=%08x cmd=%p cmd_bytes=%u alloc_list=%p alloc_count=%u patch_count=%u",
        a->hContext, a->pCommandBuffer, a->CommandBufferSize,
        static_cast<void *>(a->pAllocationList), a->AllocationListSize, a->PatchLocationListSize);
}
static void detail(const D3DKMT_CREATEALLOCATION *a)
{
    std::printf(" allocation=%08x", a->pAllocationInfo ? a->pAllocationInfo->hAllocation : 0);
}
static void detail(const D3DKMT_RENDER *a)
{
    std::printf(" new_cmd=%p new_cmd_bytes=%u new_list=%p new_list_count=%u", a->pNewCommandBuffer,
        a->NewCommandBufferSize, static_cast<void *>(a->pNewAllocationList), a->NewAllocationListSize);
}
static void detail(const D3DKMT_LOCK *a) { std::printf(" data=%p allocation=%08x", a->pData, a->hAllocation); }
static void detail(const void *) {}

static const char *const names[] = {"OpenAdapterFromLuid", "QueryAdapterInfo", "CreateDevice", "CreateContext",
    "CreateAllocation", "DestroyAllocation2", "DestroyContext", "DestroyDevice", "CloseAdapter", "Render",
    "SignalSynchronizationObjectFromGpu2", "Lock", "Unlock"};
template<class F, F fn, int index> struct logged;
template<class A, NTSTATUS (APIENTRY *fn)(A *), int index>
struct logged<NTSTATUS (APIENTRY *)(A *), fn, index> {
    static NTSTATUS APIENTRY call(A *a)
    {
        const NTSTATUS s = fn(a);
        std::printf("kmt=%s status=0x%08lx", names[index], static_cast<unsigned long>(s));
        detail(a);
        std::printf("\n");
        std::fflush(stdout);
        return s;
    }
};
#define LOGGED(fn, index) logged<decltype(&fn), &fn, index>::call

static NTSTATUS compute(LUID luid, osvgpu_wddm_probe_state &state,
    const osvgpu_wddm_calls &calls, const unsigned char (&code)[80])
{
    D3DKMT_CREATECONTEXT context{};
    NTSTATUS status = osvgpu_open_wddm_transfer_queue(luid, state, context, calls);
    for (auto &buffer : state.buffers) {
        if (status != STATUS_SUCCESS) return status;
        buffer.backing = VirtualAlloc(nullptr, osvgpu_probe_buffer_bytes,
            MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!buffer.backing) return STATUS_NO_MEMORY;
        std::memset(buffer.backing, 0xa5, osvgpu_probe_buffer_bytes);
        if (&buffer == &state.buffers[0])
            std::memcpy(buffer.backing, code, sizeof(code));
        status = osvgpu_create_probe_buffer(state.device, buffer.backing,
            buffer.allocation, buffer.owned, calls);
        if (status != STATUS_SUCCESS) return status;
        status = osvgpu_kmt_make_resident(state.device, buffer.allocation);
        std::printf("kmt=MakeResidentAndWait allocation=%08x status=0x%08lx\n",
            buffer.allocation, static_cast<unsigned long>(status));
        std::fflush(stdout);
    }
    if (status != STATUS_SUCCESS) return status;
    const osvgpu_wddm_compute_prepare packet{
        OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION,
        sizeof(packet), OSVGPU_WDDM_COMMAND_COMPUTE_PREPARE,
        sizeof(code), 24, 12, 16, 0, 4, OSVGPU_COMPUTE_DXGI_FORMAT_R32_UINT, {1, 1, 1}
    };
    if (state.command_buffer_bytes < sizeof(packet)) return STATUS_BUFFER_TOO_SMALL;
    std::memcpy(state.command_buffer, &packet, sizeof(packet));
    state.allocation_list[0] = {};
    state.allocation_list[0].hAllocation = state.buffers[0].allocation;
    state.allocation_list[1] = {};
    state.allocation_list[1].hAllocation = state.buffers[1].allocation;
    state.allocation_list[1].WriteOperation = 1;

    D3DKMT_RENDER render{};
    render.hContext = state.context;
    render.CommandLength = sizeof(packet);
    render.AllocationCount = 2;
    render.NewCommandBufferSize = sizeof(packet);
    render.NewAllocationListSize = 2;
    std::puts("render allocation_count=2");
    std::fflush(stdout);
    status = calls.render(&render);
    if (status != STATUS_SUCCESS) {
        // The compute DDI rejects this control before it can publish work.
        D3DKMT_RENDER control{};
        control.hContext = state.context;
        control.CommandLength = sizeof(packet);
        control.NewCommandBufferSize = sizeof(packet);
        control.NewAllocationListSize = 2;
        std::puts("render allocation_count=0 (control)");
        std::fflush(stdout);
        (void)!calls.render(&control);
        return status;
    }

    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event) return STATUS_UNSUCCESSFUL;
    D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 signal{};
    signal.BroadcastContextCount = 1;
    signal.BroadcastContextArray = &state.context;
    signal.Flags.EnqueueCpuEvent = 1;
    signal.CpuEventHandle = event;
    status = calls.signal(&signal);
    if (status == STATUS_SUCCESS) {
        const DWORD wait = WaitForSingleObject(event, 3000);
        std::printf("wait=0x%08lx\n", static_cast<unsigned long>(wait));
        std::fflush(stdout);
        if (wait != WAIT_OBJECT_0)
            status = wait == WAIT_TIMEOUT ? STATUS_IO_TIMEOUT : STATUS_UNSUCCESSFUL;
    }
    CloseHandle(event);
    if (status != STATUS_SUCCESS) return status;

    D3DKMT_LOCK lock{};
    lock.hDevice = state.device;
    lock.hAllocation = state.buffers[1].allocation;
    lock.Flags.ReadOnly = 1;
    lock.Flags.LockEntire = 1;
    status = calls.lock(&lock);
    if (status != STATUS_SUCCESS) return status;
    state.destination_locked = true;
    if (lock.hAllocation) state.buffers[1].allocation = lock.hAllocation;
    if (!lock.pData) return STATUS_INVALID_HANDLE;
    const auto *bytes = static_cast<const unsigned char *>(lock.pData);
    unsigned mismatches = 0;
    for (UINT i = 0; i < osvgpu_probe_buffer_bytes; ++i) {
        const unsigned expected = i == 12 ? 60 : i > 12 && i < 16 ? 0 : 0xa5;
        mismatches += bytes[i] != expected;
    }
    std::printf("readback offset12=%02x%02x%02x%02x mismatches=%u\n",
        bytes[15], bytes[14], bytes[13], bytes[12], mismatches);
    return mismatches ? STATUS_DATA_ERROR : STATUS_SUCCESS;
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    unsigned char code[80];
    FILE *file = std::fopen(argv[1], "rb");
    if (!file) return 2;
    const bool complete_image = std::fread(code, 1, sizeof(code), file) == sizeof(code) &&
        std::fgetc(file) == EOF && !std::ferror(file);
    std::fclose(file);
    if (!complete_image) return 2;
    std::printf("compiler image=%s bytes=%zu gprs=24\n", argv[1], sizeof(code));
    const osvgpu_wddm_calls calls{LOGGED(D3DKMTOpenAdapterFromLuid, 0), LOGGED(D3DKMTQueryAdapterInfo, 1),
        LOGGED(D3DKMTCreateDevice, 2), LOGGED(D3DKMTCreateContext, 3), LOGGED(D3DKMTCreateAllocation, 4),
        LOGGED(osvgpu_kmt_destroy_allocation, 5), LOGGED(D3DKMTDestroyContext, 6), LOGGED(osvgpu_kmt_destroy_device, 7),
        LOGGED(D3DKMTCloseAdapter, 8), LOGGED(D3DKMTRender, 9),
        LOGGED(D3DKMTSignalSynchronizationObjectFromGpu2, 10), LOGGED(D3DKMTLock, 11), LOGGED(D3DKMTUnlock, 12)};
    IDXGIFactory1 *factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(&factory)))) return 2;
    bool passed = false;
    IDXGIAdapter1 *adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) == S_OK; ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        const HRESULT hr = adapter->GetDesc1(&desc);
        adapter->Release();
        if (FAILED(hr)) continue;
        const bool candidate = osvgpu_wddm_candidate(desc, desc.AdapterLuid);
        std::printf("adapter index=%u vendor=%04x device=%04x subsys=%08x flags=%u luid=%08lx:%08lx candidate=%d name=%ls\n",
            i, desc.VendorId, desc.DeviceId, desc.SubSysId, desc.Flags,
            static_cast<unsigned long>(desc.AdapterLuid.HighPart),
            static_cast<unsigned long>(desc.AdapterLuid.LowPart), candidate ? 1 : 0, desc.Description);
        if (!candidate) continue;
        osvgpu_wddm_probe_state state{};
        NTSTATUS status = compute(desc.AdapterLuid, state, calls, code);
        std::printf("compute status=0x%08lx\n", static_cast<unsigned long>(status));
        std::fflush(stdout);
        const NTSTATUS cleanup = osvgpu_cleanup_wddm_probe(state, calls);
        osvgpu_record_cleanup(status, cleanup);
        std::printf("probe status=0x%08lx pending=%d\n", static_cast<unsigned long>(status), state.pending() ? 1 : 0);
        if (status == STATUS_SUCCESS) passed = true;
    }
    factory->Release();
    std::puts(passed ? "WDDM_PROBE=PASS" : "WDDM_PROBE=FAIL");
    return passed ? 0 : 1;
}
