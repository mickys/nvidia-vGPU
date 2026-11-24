// SPDX-License-Identifier: MIT
#define WIN32_NO_STATUS
#include <dxgi1_2.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>

#include "../src/um/osvgpu_vulkan_wddm.hpp"

#define VK_NO_PROTOTYPES
#include <vulkan/vk_icd.h>

#include <cassert>
#include <cstdio>
#include <string>

static constexpr LUID luid{0x12ab3456, -37};
static std::string trace;
static char fail;
static char invalid_teardown;
static char missing_handle;
static bool wrong_identity;
static bool fail_cleanup;

static NTSTATUS APIENTRY open_adapter(const D3DKMT_OPENADAPTERFROMLUID *args)
{
    trace += 'A';
    assert(args->AdapterLuid.LowPart == luid.LowPart && args->AdapterLuid.HighPart == luid.HighPart);
    assert(args->hAdapter == 0);
    if (missing_handle != 'A')
        const_cast<D3DKMT_OPENADAPTERFROMLUID *>(args)->hAdapter = 11;
    return fail == 'A' ? STATUS_ACCESS_DENIED : STATUS_SUCCESS;
}

static NTSTATUS APIENTRY query_adapter(const D3DKMT_QUERYADAPTERINFO *args)
{
    trace += 'Q';
    assert(args->hAdapter == 11 && args->Type == KMTQAITYPE_UMDRIVERPRIVATE);
    assert(args->PrivateDriverDataSize == sizeof(osvgpu_umd_adapter_info));
    auto *info = static_cast<osvgpu_umd_adapter_info *>(args->pPrivateDriverData);
    assert(info && !info->magic && !info->features);
    info->magic = wrong_identity ? 0 : OSVGPU_UMD_ADAPTER_INFO_MAGIC;
    info->version = OSVGPU_UMD_ADAPTER_INFO_VERSION;
    info->size = sizeof(*info);
    info->device_id = 0x26b1;
    return fail == 'Q' ? STATUS_ACCESS_DENIED : STATUS_SUCCESS;
}

static NTSTATUS APIENTRY create_device(D3DKMT_CREATEDEVICE *args)
{
    trace += 'D';
    assert(args->hAdapter == 11 && args->hDevice == 0);
    assert(!args->Flags.LegacyMode && !args->Flags.DisableGpuTimeout);
    if (missing_handle != 'D')
        args->hDevice = 22;
    return fail == 'D' ? STATUS_ACCESS_DENIED : STATUS_SUCCESS;
}

static NTSTATUS APIENTRY create_context(D3DKMT_CREATECONTEXT *args)
{
    trace += 'C';
    assert(args->hDevice == 22 && args->hContext == 0);
    assert(args->ClientHint == D3DKMT_CLIENTHINT_VULKAN);
    assert(args->NodeOrdinal == 0 && args->EngineAffinity == 0 && args->Flags.Value == 0);
    assert(!args->pPrivateDriverData && !args->PrivateDriverDataSize);
    if (missing_handle != 'C')
        args->hContext = 33;
    return fail == 'C' ? STATUS_ACCESS_DENIED : STATUS_SUCCESS;
}

static const void *backing_pages[2];

static void check_backing(unsigned index, DWORD expected)
{
    MEMORY_BASIC_INFORMATION memory{};
    assert(backing_pages[index]);
    assert(VirtualQuery(backing_pages[index], &memory, sizeof(memory)) && memory.State == expected);
}

static NTSTATUS APIENTRY create_allocation(D3DKMT_CREATEALLOCATION *args)
{
    const bool second = trace.back() == 'S';
    const char step = second ? 'T' : 'S';
    trace += step;
    assert(args->hDevice == 22 && args->NumAllocations == 1);
    assert(!args->Flags.CreateResource && !args->Flags.CreateShared && !args->hResource);
    auto &info = args->pAllocationInfo[0];
    const auto *desc = static_cast<const osvgpu_umd_resource_desc *>(info.pPrivateDriverData);
    assert(!info.hAllocation && info.pSystemMem);
    assert(info.PrivateDriverDataSize == sizeof(*desc));
    assert(desc->magic == OSVGPU_UMD_RESOURCE_MAGIC && desc->size == sizeof(*desc));
    assert(desc->version == OSVGPU_UMD_RESOURCE_VERSION && desc->height == 1);
    assert(desc->width == 4096 && desc->pitch == 4096 && desc->allocation_bytes == 4096);
    assert(desc->flags == OSVGPU_UMD_RESOURCE_BUFFER && !desc->format && !desc->gpu_virtual_address);
    assert(desc->user_address == reinterpret_cast<ULONG_PTR>(info.pSystemMem));
    const auto *backing = static_cast<const char *>(info.pSystemMem);
    assert(reinterpret_cast<ULONG_PTR>(backing) % 4096 == 0);
    if (second)
        assert(backing != backing_pages[0]);
    backing_pages[second] = backing;
    if (missing_handle != step)
        info.hAllocation = second ? 45 : 44;
    return fail == step ? STATUS_ACCESS_DENIED : STATUS_SUCCESS;
}

static NTSTATUS APIENTRY destroy_allocation(const D3DKMT_DESTROYALLOCATION2 *args)
{
    assert(args->hDevice == 22 && args->AllocationCount == 1 && !args->hResource);
    const auto allocation = *args->phAllocationList;
    assert(allocation == 44 || allocation == 45);
    const char step = allocation == 44 ? 's' : 't';
    trace += step;
    // Backing must still be committed during allocation teardown.
    assert(args->Flags.SynchronousDestroy && !args->Flags.AssumeNotInUse);
    check_backing(allocation == 45, MEM_COMMIT);
    if (invalid_teardown == step)
        return STATUS_INVALID_HANDLE;
    return fail == step ? STATUS_DEVICE_BUSY : STATUS_SUCCESS;
}

static NTSTATUS APIENTRY destroy_context(const D3DKMT_DESTROYCONTEXT *args)
{
    trace += 'c';
    assert(args->hContext == 33);
    if (invalid_teardown == 'c')
        return STATUS_INVALID_HANDLE;
    return fail == 'c' ? STATUS_ACCESS_DENIED : STATUS_SUCCESS;
}

static NTSTATUS APIENTRY destroy_device(const D3DKMT_DESTROYDEVICE *args)
{
    trace += 'd';
    assert(args->hDevice == 22);
    if (invalid_teardown == 'd')
        return STATUS_INVALID_HANDLE;
    return fail == 'd' || fail_cleanup ? STATUS_DEVICE_BUSY : STATUS_SUCCESS;
}

static NTSTATUS APIENTRY close_adapter(const D3DKMT_CLOSEADAPTER *args)
{
    trace += 'a';
    assert(args->hAdapter == 11);
    if (invalid_teardown == 'a')
        return STATUS_INVALID_HANDLE;
    return fail == 'a' || fail_cleanup ? STATUS_DEVICE_BUSY : STATUS_SUCCESS;
}

extern const osvgpu_wddm_calls fixture_wddm_calls{open_adapter, query_adapter, create_device,
    create_context, create_allocation, destroy_allocation,
    destroy_context, destroy_device, close_adapter};

bool fixture_wddm_candidate(LUID candidate)
{
    return candidate.LowPart == luid.LowPart && candidate.HighPart == luid.HighPart;
}

int main()
{
    DXGI_ADAPTER_DESC1 desc{};
    std::wcscpy(desc.Description, L"Open Source vGPU");
    desc.VendorId = 0x10de;
    desc.DeviceId = 0x26b1;
    desc.SubSysId = 0x170e10de;
    desc.AdapterLuid = luid;
    assert(osvgpu_wddm_candidate(desc, luid));
    assert(!osvgpu_wddm_candidate(desc, {luid.LowPart + 1, luid.HighPart}));
    assert(!osvgpu_wddm_candidate(desc, {luid.LowPart, luid.HighPart + 1}));
    desc.Flags = DXGI_ADAPTER_FLAG_SOFTWARE;
    assert(!osvgpu_wddm_candidate(desc, luid));
    desc.Flags = 0;
    desc.SubSysId = 0;
    assert(!osvgpu_wddm_candidate(desc, luid));
    desc.SubSysId = 0x170e10de;
    desc.Description[0] = L'X';
    assert(!osvgpu_wddm_candidate(desc, luid));

    const HMODULE module = GetModuleHandleW(nullptr);
    const auto probe = reinterpret_cast<NTSTATUS (WINAPI *)(VkInstance, LUID)>(
        reinterpret_cast<void *>(GetProcAddress(module, "osvgpu_vulkan_probe_wddm")));
    const auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void *>(GetProcAddress(module, "vk_icdGetInstanceProcAddr")));
    assert(probe && gipa);
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
    VkInstanceCreateInfo create_info{};
    create_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    VkInstance instance{};
    assert(create && create(&create_info, nullptr, &instance) == VK_SUCCESS);
    const auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(gipa(instance, "vkDestroyInstance"));
    assert(destroy);
    const LUID other_luid{luid.LowPart, luid.HighPart + 1};
    const auto run = [&](NTSTATUS expected, const char *order) {
        trace.clear();
        backing_pages[0] = backing_pages[1] = nullptr;
        assert(probe(instance, luid) == expected && trace == order);
    };
    const auto retry = [&](NTSTATUS expected, const char *order) {
        trace.clear();
        assert(probe(instance, other_luid) == expected && trace == order);
    };

    run(STATUS_SUCCESS, "AQDCSTtscda");
    check_backing(0, MEM_FREE);
    check_backing(1, MEM_FREE);
    fail = 'A';
    run(STATUS_ACCESS_DENIED, "A");
    fail = 'Q';
    run(STATUS_ACCESS_DENIED, "AQa");
    fail = 'D';
    run(STATUS_ACCESS_DENIED, "AQDa");
    fail = 'C';
    run(STATUS_ACCESS_DENIED, "AQDCda");
    fail = 'S';
    run(STATUS_ACCESS_DENIED, "AQDCScda");
    check_backing(0, MEM_FREE);
    fail = 'T';
    run(STATUS_ACCESS_DENIED, "AQDCSTscda");
    check_backing(0, MEM_FREE);
    check_backing(1, MEM_FREE);

    // Fail allocation, device and adapter teardown as each becomes eligible.
    fail = 't';
    fail_cleanup = true;
    run(STATUS_DEVICE_BUSY, "AQDCSTtsc");
    check_backing(0, MEM_FREE);
    check_backing(1, MEM_COMMIT);
    destroy(instance, nullptr);
    assert(create(&create_info, nullptr, &instance) == VK_SUCCESS);
    retry(STATUS_DEVICE_BUSY, "t");
    check_backing(1, MEM_COMMIT);
    fail = 0;
    retry(STATUS_DEVICE_BUSY, "td");
    check_backing(1, MEM_FREE);
    fail_cleanup = false;
    fail = 'a';
    retry(STATUS_DEVICE_BUSY, "da");
    fail = 0;
    retry(STATUS_SUCCESS, "a");
    retry(STATUS_NOT_SUPPORTED, "");

    fail = 'c';
    run(STATUS_ACCESS_DENIED, "AQDCSTtsc");
    check_backing(0, MEM_FREE);
    check_backing(1, MEM_FREE);
    fail = 0;
    retry(STATUS_SUCCESS, "cda");
    wrong_identity = true;
    run(STATUS_NOT_SUPPORTED, "AQa");
    wrong_identity = false;
    missing_handle = 'A';
    run(STATUS_INVALID_HANDLE, "A");
    missing_handle = 'D';
    run(STATUS_INVALID_HANDLE, "AQDa");
    missing_handle = 'C';
    run(STATUS_INVALID_HANDLE, "AQDCda");
    missing_handle = 0;

    // A terminal result retires its token and allows independent work on the next call.
    for (const char step : std::string("tscda")) {
        invalid_teardown = step;
        run(STATUS_INVALID_HANDLE, "AQDCSTtscda");
        const bool retained_first = step == 's';
        const bool retained_second = step == 't';
        const void *retained = backing_pages[retained_second];
        check_backing(0, retained_first ? MEM_COMMIT : MEM_FREE);
        check_backing(1, retained_second ? MEM_COMMIT : MEM_FREE);
        destroy(instance, nullptr);
        assert(create(&create_info, nullptr, &instance) == VK_SUCCESS);
        retry(STATUS_NOT_SUPPORTED, "");
        invalid_teardown = 0;
        run(STATUS_SUCCESS, "AQDCSTtscda");
        if (retained_first || retained_second) {
            assert(backing_pages[0] != retained && backing_pages[1] != retained);
            MEMORY_BASIC_INFORMATION memory{};
            assert(VirtualQuery(retained, &memory, sizeof(memory)) && memory.State == MEM_COMMIT);
        }
    }

    // A terminal allocation can coexist with a retryable sibling and parent cleanup.
    invalid_teardown = 't';
    fail = 's';
    fail_cleanup = true;
    run(STATUS_INVALID_HANDLE, "AQDCSTtsc");
    check_backing(0, MEM_COMMIT);
    check_backing(1, MEM_COMMIT);
    retry(STATUS_DEVICE_BUSY, "s");
    fail = 0;
    retry(STATUS_DEVICE_BUSY, "sd");
    check_backing(0, MEM_FREE);
    check_backing(1, MEM_COMMIT);
    fail_cleanup = false;
    invalid_teardown = 'd';
    retry(STATUS_INVALID_HANDLE, "da");
    retry(STATUS_NOT_SUPPORTED, "");

    missing_handle = 'T';
    run(STATUS_INVALID_HANDLE, "AQDCSTscda");
    check_backing(0, MEM_FREE);
    check_backing(1, MEM_COMMIT);
    retry(STATUS_NOT_SUPPORTED, "");
    missing_handle = 0;
    invalid_teardown = 0;
    run(STATUS_SUCCESS, "AQDCSTtscda");
    destroy(instance, nullptr);
    std::puts("WDDM probe ABI, terminal teardown, backing quarantine and retry recovery passed");
}
