// SPDX-License-Identifier: MIT
// Runs the Vulkan ICD's WDDM discovery probe with every KMT call logged.
// usage: osvgpu-vulkan-wddm-diag  (probes every 10de:26b1 DXGI adapter)
#define WIN32_NO_STATUS
#include <dxgi1_4.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
#include <cstdint>
#include <cstdio>
#include "osvgpu_vulkan_wddm.hpp"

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

int main()
{
    const osvgpu_wddm_calls calls{LOGGED(D3DKMTOpenAdapterFromLuid, 0), LOGGED(D3DKMTQueryAdapterInfo, 1),
        LOGGED(D3DKMTCreateDevice, 2), LOGGED(D3DKMTCreateContext, 3), LOGGED(osvgpu_kmt_create_allocation, 4),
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
        const NTSTATUS status = osvgpu_probe_wddm_queue(desc.AdapterLuid, state, calls);
        std::printf("probe status=0x%08lx pending=%d\n", static_cast<unsigned long>(status), state.pending() ? 1 : 0);
        if (status == STATUS_SUCCESS) passed = true;
    }
    factory->Release();
    std::puts(passed ? "WDDM_PROBE=PASS" : "WDDM_PROBE=FAIL");
    return passed ? 0 : 1;
}
