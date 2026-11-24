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
static UINT allocation_slots = 2;
static bool fail_cleanup;
static bool disable_copy, short_context, bad_readback, skip_signal, busy_destination;
static osvgpu_wddm_buffer_copy command;
static D3DDDI_ALLOCATIONLIST refs[2];
static unsigned char cpu_mapping[osvgpu_probe_buffer_bytes];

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
    info->features = disable_copy ? 0 : OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY;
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
    args->pCommandBuffer = &command;
    args->CommandBufferSize = short_context ? sizeof(command) - 1 : sizeof(command);
    args->pAllocationList = refs;
    args->AllocationListSize = allocation_slots;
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
    return fail == step || (allocation == 45 && busy_destination) ? STATUS_DEVICE_BUSY : STATUS_SUCCESS;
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

static NTSTATUS APIENTRY render(D3DKMT_RENDER *args)
{
    trace += 'R';
    assert(args->hContext == 33 && args->AllocationCount == 2 && !args->PatchLocationCount);
    const D3DKMT_RENDERFLAGS flags{};
    assert(!std::memcmp(&args->Flags, &flags, sizeof(flags)));
    assert(!args->CommandOffset && args->CommandLength == sizeof(command));
    assert(command.magic == OSVGPU_WDDM_COMMAND_MAGIC && command.version == OSVGPU_WDDM_COMMAND_VERSION);
    assert(command.size == sizeof(command) && command.operation == OSVGPU_WDDM_COMMAND_COPY_BUFFER);
    assert(!command.source_offset && !command.destination_offset && command.bytes == sizeof(cpu_mapping));
    assert(refs[0].hAllocation == 44 && !refs[0].Value);
    assert(refs[1].hAllocation == 45 && refs[1].Value == 1);
    check_backing(0, MEM_COMMIT);
    check_backing(1, MEM_COMMIT);
    assert(std::memcmp(backing_pages[0], backing_pages[1], sizeof(cpu_mapping)) != 0);
    return fail == 'R' ? STATUS_ACCESS_DENIED : STATUS_SUCCESS;
}

static NTSTATUS APIENTRY signal(const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args)
{
    trace += 'F';
    assert(!args->ObjectCount && !args->ObjectHandleArray && args->BroadcastContextCount == 1);
    assert(args->BroadcastContextArray && *args->BroadcastContextArray == 33);
    assert(args->Flags.EnqueueCpuEvent && !args->Flags.SignalAtSubmission && args->CpuEventHandle);
    if (fail == 'F')
        return STATUS_NOT_SUPPORTED;
    assert(WaitForSingleObject(args->CpuEventHandle, 0) == WAIT_TIMEOUT);
    if (!skip_signal)
        assert(SetEvent(args->CpuEventHandle));
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY lock(D3DKMT_LOCK *args)
{
    trace += 'L';
    assert(args->hDevice == 22 && args->hAllocation == 45);
    assert(args->Flags.ReadOnly && args->Flags.LockEntire && !args->Flags.IgnoreSync);
    if (fail == 'L')
        return STATUS_ACCESS_DENIED;
    // Model a separate CPU mapping. The allocation backing itself remains poisoned.
    std::memcpy(cpu_mapping, backing_pages[0], sizeof(cpu_mapping));
    if (bad_readback)
        cpu_mapping[3072] ^= 1;
    args->pData = cpu_mapping;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY unlock(const D3DKMT_UNLOCK *args)
{
    trace += 'U';
    assert(args->hDevice == 22 && args->NumAllocations == 1 && *args->phAllocations == 45);
    check_backing(0, MEM_COMMIT);
    check_backing(1, MEM_COMMIT);
    return fail == 'U' ? STATUS_DEVICE_BUSY : STATUS_SUCCESS;
}

extern const osvgpu_wddm_calls fixture_wddm_calls{open_adapter, query_adapter, create_device,
    create_context, create_allocation, destroy_allocation,
    destroy_context, destroy_device, close_adapter, render, signal, lock, unlock};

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

    // Exercise queue opening independently of the private copy probe.
    osvgpu_wddm_probe_state queue{};
    D3DKMT_CREATECONTEXT queue_context{};
    trace.clear();
    assert(osvgpu_open_wddm_transfer_queue(luid, queue, queue_context,
        fixture_wddm_calls) == STATUS_SUCCESS && trace == "AQDC");
    assert(queue.adapter == 11 && queue.device == 22 && queue.context == 33);
    assert(queue_context.pCommandBuffer == &command && queue_context.pAllocationList == refs);
    assert(queue.command_buffer == &command && queue.command_buffer_bytes == sizeof(command) &&
        queue.allocation_list == refs && queue.allocation_list_size == 2);
    assert(osvgpu_cleanup_wddm_probe(queue, fixture_wddm_calls) == STATUS_SUCCESS &&
        trace == "AQDCcda");
    assert(!queue.pending() && !queue.command_buffer && !queue.allocation_list &&
        !queue.command_buffer_bytes && !queue.allocation_list_size);
    trace.clear();
    assert(osvgpu_open_wddm_transfer_queue(luid, queue, queue_context,
        fixture_wddm_calls) == STATUS_SUCCESS && trace == "AQDC");
    fail = 'c';
    assert(osvgpu_cleanup_wddm_probe(queue, fixture_wddm_calls) == STATUS_ACCESS_DENIED &&
        trace == "AQDCc" && queue.pending() && queue.context == 33 &&
        queue.command_buffer == &command && queue.allocation_list == refs);
    fail = 0;
    assert(osvgpu_cleanup_wddm_probe(queue, fixture_wddm_calls) == STATUS_SUCCESS &&
        trace == "AQDCccda" && !queue.pending() && !queue.command_buffer &&
        !queue.allocation_list);
    disable_copy = true;
    trace.clear();
    assert(osvgpu_open_wddm_transfer_queue(luid, queue, queue_context,
        fixture_wddm_calls) == STATUS_NOT_SUPPORTED && trace == "AQ");
    assert(osvgpu_cleanup_wddm_probe(queue, fixture_wddm_calls) == STATUS_SUCCESS &&
        trace == "AQa");
    disable_copy = false;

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

    run(STATUS_SUCCESS, "AQDCSTRFLUtscda");
    check_backing(0, MEM_FREE);
    check_backing(1, MEM_FREE);
    disable_copy = true;
    run(STATUS_NOT_SUPPORTED, "AQa");
    disable_copy = false;
    short_context = true;
    run(STATUS_NOT_SUPPORTED, "AQDCcda");
    short_context = false;
    for (UINT slots : {0u, 1u}) {
        allocation_slots = slots;
        run(STATUS_NOT_SUPPORTED, "AQDCcda");
    }
    allocation_slots = 2;
    run(STATUS_SUCCESS, "AQDCSTRFLUtscda");
    fail = 'R';
    run(STATUS_ACCESS_DENIED, "AQDCSTRtscda");
    fail = 'F';
    run(STATUS_NOT_SUPPORTED, "AQDCSTRFtscda");
    fail = 0;
    skip_signal = true;
    busy_destination = true;
    run(STATUS_IO_TIMEOUT, "AQDCSTRFtsc");
    check_backing(0, MEM_FREE);
    check_backing(1, MEM_COMMIT);
    busy_destination = false;
    retry(STATUS_RETRY, "tda");
    check_backing(1, MEM_FREE);
    skip_signal = false;
    fail = 'L';
    run(STATUS_ACCESS_DENIED, "AQDCSTRFLtscda");
    bad_readback = true;
    fail = 'U';
    run(STATUS_DATA_ERROR, "AQDCSTRFLU");
    check_backing(0, MEM_COMMIT);
    check_backing(1, MEM_COMMIT);
    destroy(instance, nullptr);
    assert(create(&create_info, nullptr, &instance) == VK_SUCCESS);
    retry(STATUS_DEVICE_BUSY, "U");
    fail = 0;
    retry(STATUS_RETRY, "Utscda");
    check_backing(0, MEM_FREE);
    check_backing(1, MEM_FREE);
    bad_readback = false;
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
    run(STATUS_DEVICE_BUSY, "AQDCSTRFLUtsc");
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
    retry(STATUS_RETRY, "a");
    retry(STATUS_NOT_SUPPORTED, "");

    fail = 'c';
    run(STATUS_ACCESS_DENIED, "AQDCSTRFLUtsc");
    check_backing(0, MEM_FREE);
    check_backing(1, MEM_FREE);
    fail = 0;
    retry(STATUS_RETRY, "cda");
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
        run(STATUS_INVALID_HANDLE, "AQDCSTRFLUtscda");
        const bool retained_first = step == 's';
        const bool retained_second = step == 't';
        const void *retained = backing_pages[retained_second];
        check_backing(0, retained_first ? MEM_COMMIT : MEM_FREE);
        check_backing(1, retained_second ? MEM_COMMIT : MEM_FREE);
        destroy(instance, nullptr);
        assert(create(&create_info, nullptr, &instance) == VK_SUCCESS);
        retry(STATUS_NOT_SUPPORTED, "");
        invalid_teardown = 0;
        run(STATUS_SUCCESS, "AQDCSTRFLUtscda");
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
    run(STATUS_INVALID_HANDLE, "AQDCSTRFLUtsc");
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
    run(STATUS_SUCCESS, "AQDCSTRFLUtscda");
    destroy(instance, nullptr);
    std::puts("WDDM probe render, ordered CPU readback, terminal teardown and retry recovery passed");
}
