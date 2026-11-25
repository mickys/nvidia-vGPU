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

extern "C" NTSTATUS osvgpu_vulkan_fixture_attach_buffers(VkDevice, void *, void *,
    VkBuffer *, VkBuffer *);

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
static osvgpu_wddm_buffer_copy command_next, command_final;
static D3DDDI_ALLOCATIONLIST refs_next[2], refs_final[2];
static osvgpu_wddm_buffer_copy *active_command = &command;
static D3DDDI_ALLOCATIONLIST *active_refs = refs;
static UINT render_round;
static bool short_next_buffers;
static UINT expected_source_offset, expected_destination_offset;
static UINT expected_copy_bytes = osvgpu_probe_buffer_bytes;
static bool simulate_ranged_copy;
static bool fail_module_pin;
static UINT module_pin_attempts;
static unsigned char cpu_mapping[osvgpu_probe_buffer_bytes];
struct device_allocator_state { UINT allocated, freed; };

static void test_empty_submissions(PFN_vkGetDeviceProcAddr gdpa,
    PFN_vkCreateDevice create_device_api, PFN_vkDestroyDevice destroy_device_api,
    VkPhysicalDevice physical, const VkDeviceCreateInfo &info)
{
    trace.clear();VkDevice device{};
    assert(create_device_api(physical,&info,nullptr,&device)==VK_SUCCESS);
    const auto get_queue=reinterpret_cast<PFN_vkGetDeviceQueue>(gdpa(device,"vkGetDeviceQueue"));
    const auto submit=reinterpret_cast<PFN_vkQueueSubmit>(gdpa(device,"vkQueueSubmit"));
    const auto create_pool=reinterpret_cast<PFN_vkCreateCommandPool>(gdpa(device,"vkCreateCommandPool"));
    const auto destroy_pool=reinterpret_cast<PFN_vkDestroyCommandPool>(gdpa(device,"vkDestroyCommandPool"));
    const auto allocate=reinterpret_cast<PFN_vkAllocateCommandBuffers>(gdpa(device,"vkAllocateCommandBuffers"));
    const auto begin=reinterpret_cast<PFN_vkBeginCommandBuffer>(gdpa(device,"vkBeginCommandBuffer"));
    const auto end=reinterpret_cast<PFN_vkEndCommandBuffer>(gdpa(device,"vkEndCommandBuffer"));
    const auto wait=reinterpret_cast<PFN_vkQueueWaitIdle>(gdpa(device,"vkQueueWaitIdle"));
    assert(get_queue&&submit&&create_pool&&destroy_pool&&allocate&&begin&&end&&wait);
    VkQueue queue{};get_queue(device,0,0,&queue);assert(queue);
    const auto before=trace;assert(before=="AQDC"); // no allocation attached
    assert(submit(queue,0,nullptr,VK_NULL_HANDLE)==VK_SUCCESS&&trace==before);
    VkSubmitInfo batches[3]{};for(auto &batch:batches)batch.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO;
    assert(submit(queue,3,batches,VK_NULL_HANDLE)==VK_SUCCESS&&trace==before);
    VkCommandPoolCreateInfo pi{};pi.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    VkCommandPool pool{};assert(create_pool(device,&pi,nullptr,&pool)==VK_SUCCESS);
    VkCommandBufferAllocateInfo ai{};ai.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ai.commandPool=pool;ai.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;ai.commandBufferCount=1;
    VkCommandBuffer command{};assert(allocate(device,&ai,&command)==VK_SUCCESS);
    VkCommandBufferBeginInfo bi{};bi.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    assert(begin(command,&bi)==VK_SUCCESS&&end(command)==VK_SUCCESS);
    batches[1].commandBufferCount=1;batches[1].pCommandBuffers=&command;
    assert(submit(queue,3,batches,VK_NULL_HANDLE)==VK_SUCCESS&&trace==before);
    assert(submit(queue,1,&batches[1],VK_NULL_HANDLE)==VK_SUCCESS&&wait(queue)==VK_SUCCESS&&trace==before);
    destroy_pool(device,pool,nullptr);destroy_device_api(device,nullptr);
    std::puts("PASS zero-submit, empty batches and empty executable buffers without backend allocations or work");
}

static VKAPI_ATTR void *VKAPI_CALL device_allocate(void *context, size_t bytes,
    size_t alignment, VkSystemAllocationScope scope)
{
    assert(scope == VK_SYSTEM_ALLOCATION_SCOPE_DEVICE && alignment <= alignof(void *));
    ++static_cast<device_allocator_state *>(context)->allocated;
    return std::malloc(bytes);
}
static VKAPI_ATTR void VKAPI_CALL device_free(void *context, void *memory)
{
    ++static_cast<device_allocator_state *>(context)->freed;
    std::free(memory);
}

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
    active_command = &command;
    active_refs = refs;
    render_round = 0;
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
    assert(args->NewCommandBufferSize == sizeof(command) && args->NewAllocationListSize == 2);
    assert(active_command->magic == OSVGPU_WDDM_COMMAND_MAGIC &&
        active_command->version == OSVGPU_WDDM_COMMAND_VERSION);
    assert(active_command->size == sizeof(command) && active_command->operation == OSVGPU_WDDM_COMMAND_COPY_BUFFER);
    assert(active_command->source_offset == expected_source_offset &&
        active_command->destination_offset == expected_destination_offset &&
        active_command->bytes == expected_copy_bytes);
    assert(active_refs[0].hAllocation == 44 && !active_refs[0].Value);
    assert(active_refs[1].hAllocation == 45 && active_refs[1].Value == 1);
    check_backing(0, MEM_COMMIT);
    check_backing(1, MEM_COMMIT);
    assert(std::memcmp(backing_pages[0], backing_pages[1], sizeof(cpu_mapping)) != 0);
    if (fail == 'R') return STATUS_ACCESS_DENIED;
    if (simulate_ranged_copy)
        std::memcpy(static_cast<unsigned char *>(const_cast<void *>(backing_pages[1])) +
            active_command->destination_offset,
            static_cast<const unsigned char *>(backing_pages[0]) +
            active_command->source_offset, active_command->bytes);
    if (!render_round++) {
        args->pNewCommandBuffer = &command_next;
        args->pNewAllocationList = refs_next;
    } else {
        args->pNewCommandBuffer = &command_final;
        args->pNewAllocationList = refs_final;
    }
    args->NewCommandBufferSize = short_next_buffers ? sizeof(command) - 1 : sizeof(command);
    args->NewAllocationListSize = short_next_buffers ? 1 : 2;
    active_command = static_cast<osvgpu_wddm_buffer_copy *>(args->pNewCommandBuffer);
    active_refs = args->pNewAllocationList;
    return STATUS_SUCCESS;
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

bool fixture_wddm_pin_module()
{
    ++module_pin_attempts;
    return !fail_module_pin;
}

static void test_free_command_arrays(PFN_vkGetDeviceProcAddr gdpa,
    PFN_vkCreateDevice create_device_api, PFN_vkDestroyDevice destroy_device_api,
    VkPhysicalDevice physical, const VkDeviceCreateInfo &info)
{
    trace.clear();
    VkDevice device{};
    assert(create_device_api(physical,&info,nullptr,&device)==VK_SUCCESS);
    const auto create_pool=reinterpret_cast<PFN_vkCreateCommandPool>(gdpa(device,"vkCreateCommandPool"));
    const auto destroy_pool=reinterpret_cast<PFN_vkDestroyCommandPool>(gdpa(device,"vkDestroyCommandPool"));
    const auto allocate=reinterpret_cast<PFN_vkAllocateCommandBuffers>(gdpa(device,"vkAllocateCommandBuffers"));
    const auto release=reinterpret_cast<PFN_vkFreeCommandBuffers>(gdpa(device,"vkFreeCommandBuffers"));
    const auto begin=reinterpret_cast<PFN_vkBeginCommandBuffer>(gdpa(device,"vkBeginCommandBuffer"));
    const auto copy=reinterpret_cast<PFN_vkCmdCopyBuffer>(gdpa(device,"vkCmdCopyBuffer"));
    const auto end=reinterpret_cast<PFN_vkEndCommandBuffer>(gdpa(device,"vkEndCommandBuffer"));
    assert(create_pool&&destroy_pool&&allocate&&release&&begin&&copy&&end);
    auto *source=static_cast<unsigned char *>(VirtualAlloc(nullptr,osvgpu_probe_buffer_bytes,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    auto *destination=static_cast<unsigned char *>(VirtualAlloc(nullptr,osvgpu_probe_buffer_bytes,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    assert(source&&destination);std::memset(source,0x35,osvgpu_probe_buffer_bytes);std::memset(destination,0xca,osvgpu_probe_buffer_bytes);
    VkBuffer buffers[2]{};
    assert(osvgpu_vulkan_fixture_attach_buffers(device,source,destination,&buffers[0],&buffers[1])==STATUS_SUCCESS);
    VkCommandPoolCreateInfo pi{};pi.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    VkCommandPool pool{};assert(create_pool(device,&pi,nullptr,&pool)==VK_SUCCESS);
    VkCommandBufferAllocateInfo ai{};ai.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ai.commandPool=pool;ai.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;ai.commandBufferCount=1;
    VkCommandBufferBeginInfo bi{};bi.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    const auto before=trace;
    for(unsigned position=0;position<3;++position) {
        VkCommandBuffer command{};assert(allocate(device,&ai,&command)==VK_SUCCESS&&valid_loader_magic_value(command));
        assert(begin(command,&bi)==VK_SUCCESS);const VkBufferCopy region{3,7,11};copy(command,buffers[0],buffers[1],1,&region);
        const VkCommandBuffer all_null[3]{};release(device,pool,3,all_null);
        assert(end(command)==VK_SUCCESS); // null entries must preserve recording
        VkCommandBuffer mixed[3]{};mixed[position]=command;release(device,pool,3,mixed);
        VkCommandBuffer replacement{};
        assert(allocate(device,&ai,&replacement)==VK_SUCCESS&&valid_loader_magic_value(replacement));
        assert(begin(replacement,&bi)==VK_SUCCESS);copy(replacement,buffers[0],buffers[1],1,&region);
        assert(end(replacement)==VK_SUCCESS); // stale copy/error state was discarded
        release(device,pool,1,&replacement);
    }
    assert(trace==before); // freeing host recordings never submits GPU work
    for(UINT i=0;i<osvgpu_probe_buffer_bytes;++i)assert(source[i]==0x35&&destination[i]==0xca);
    destroy_pool(device,pool,nullptr);destroy_device_api(device,nullptr);
    check_backing(0,MEM_FREE);check_backing(1,MEM_FREE);
    std::puts("PASS FreeCommandBuffers null arrays, valid handle in each position, recording preservation and fresh allocation without backend work");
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

    const auto open_populated_queue = [&] {
        trace.clear();
        assert(osvgpu_open_wddm_transfer_queue(luid, queue, queue_context,
            fixture_wddm_calls) == STATUS_SUCCESS && trace == "AQDC");
        for (UINT i = 0; i < 2; ++i) {
            auto &buffer = queue.buffers[i];
            buffer.backing = VirtualAlloc(nullptr, osvgpu_probe_buffer_bytes,
                MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            assert(buffer.backing);
            auto *bytes = static_cast<unsigned char *>(buffer.backing);
            for (UINT j = 0; j < osvgpu_probe_buffer_bytes; ++j)
                bytes[j] = i ? static_cast<unsigned char>(~osvgpu_probe_pattern(j)) :
                    osvgpu_probe_pattern(j);
            assert(osvgpu_create_probe_buffer(queue.device, buffer.backing,
                buffer.allocation, buffer.owned, fixture_wddm_calls) == STATUS_SUCCESS);
        }
        assert(trace == "AQDCST");
    };
    open_populated_queue();
    fail = 'F';
    assert(osvgpu_submit_probe_copy(queue, fixture_wddm_calls) == STATUS_NOT_SUPPORTED);
    assert(queue.command_buffer == &command_next && queue.allocation_list == refs_next &&
        queue.command_buffer_bytes == sizeof(command) && queue.allocation_list_size == 2);
    const auto first_command = command;
    D3DDDI_ALLOCATIONLIST first_refs[2];
    std::memcpy(first_refs, refs, sizeof(first_refs));
    fail = 0;
    assert(osvgpu_submit_probe_copy(queue, fixture_wddm_calls) == STATUS_SUCCESS);
    assert(queue.command_buffer == &command_final && queue.allocation_list == refs_final &&
        !std::memcmp(&first_command, &command, sizeof(command)) &&
        !std::memcmp(first_refs, refs, sizeof(refs)));
    assert(osvgpu_cleanup_wddm_probe(queue, fixture_wddm_calls) == STATUS_SUCCESS &&
        !queue.pending());

    open_populated_queue();
    simulate_ranged_copy = true;
    const auto before_invalid = trace;
    assert(osvgpu_submit_wddm_copy(queue, fixture_wddm_calls, 16, 32, 0) ==
        STATUS_INVALID_PARAMETER);
    assert(osvgpu_submit_wddm_copy(queue, fixture_wddm_calls, 4090, 32, 17) ==
        STATUS_INVALID_PARAMETER);
    assert(osvgpu_submit_wddm_copy(queue, fixture_wddm_calls, 16, 4090, 17) ==
        STATUS_INVALID_PARAMETER);
    assert(trace == before_invalid && queue.command_buffer == &command &&
        queue.allocation_list == refs);
    expected_source_offset = 16; expected_destination_offset = 32;
    expected_copy_bytes = 17;
    assert(osvgpu_submit_wddm_copy(queue, fixture_wddm_calls, 16, 32, 17) == STATUS_SUCCESS);
    assert(queue.command_buffer == &command_next && queue.allocation_list == refs_next);
    const auto first_ranged_command = command;
    D3DDDI_ALLOCATIONLIST first_ranged_refs[2];
    std::memcpy(first_ranged_refs, refs, sizeof(refs));
    expected_source_offset = 128; expected_destination_offset = 256;
    expected_copy_bytes = 29;
    assert(osvgpu_submit_wddm_copy(queue, fixture_wddm_calls, 128, 256, 29) == STATUS_SUCCESS);
    assert(queue.command_buffer == &command_final && queue.allocation_list == refs_final &&
        !std::memcmp(&first_ranged_command, &command, sizeof(command)) &&
        !std::memcmp(first_ranged_refs, refs, sizeof(refs)));
    const auto *ranged = static_cast<const unsigned char *>(backing_pages[1]);
    for (UINT i = 0; i < osvgpu_probe_buffer_bytes; ++i) {
        const auto expected = i >= 32 && i < 49 ? osvgpu_probe_pattern(16 + i - 32) :
            i >= 256 && i < 285 ? osvgpu_probe_pattern(128 + i - 256) :
            static_cast<unsigned char>(~osvgpu_probe_pattern(i));
        assert(ranged[i] == expected);
    }
    assert(osvgpu_cleanup_wddm_probe(queue, fixture_wddm_calls) == STATUS_SUCCESS &&
        !queue.pending());

    open_populated_queue();
    fail = 'F';
    expected_source_offset = 64; expected_destination_offset = 96;
    expected_copy_bytes = 13;
    assert(osvgpu_submit_wddm_copy(queue, fixture_wddm_calls, 64, 96, 13) == STATUS_NOT_SUPPORTED);
    assert(queue.command_buffer == &command_next && queue.allocation_list == refs_next);
    const auto failed_signal_command = command;
    D3DDDI_ALLOCATIONLIST failed_signal_refs[2];
    std::memcpy(failed_signal_refs, refs, sizeof(refs));
    fail = 0;
    expected_source_offset = 192; expected_destination_offset = 320;
    expected_copy_bytes = 11;
    assert(osvgpu_submit_wddm_copy(queue, fixture_wddm_calls, 192, 320, 11) == STATUS_SUCCESS);
    assert(queue.command_buffer == &command_final && queue.allocation_list == refs_final &&
        !std::memcmp(&failed_signal_command, &command, sizeof(command)) &&
        !std::memcmp(failed_signal_refs, refs, sizeof(refs)));
    ranged = static_cast<const unsigned char *>(backing_pages[1]);
    for (UINT i = 319; i <= 331; ++i)
        assert(ranged[i] == (i >= 320 && i < 331 ?
            osvgpu_probe_pattern(192 + i - 320) :
            static_cast<unsigned char>(~osvgpu_probe_pattern(i))));
    assert(osvgpu_cleanup_wddm_probe(queue, fixture_wddm_calls) == STATUS_SUCCESS &&
        !queue.pending());
    simulate_ranged_copy = false;
    expected_source_offset = expected_destination_offset = 0;
    expected_copy_bytes = osvgpu_probe_buffer_bytes;

    open_populated_queue();
    short_next_buffers = true;
    fail = 'F';
    assert(osvgpu_submit_probe_copy(queue, fixture_wddm_calls) == STATUS_NOT_SUPPORTED);
    assert(queue.command_buffer == &command_next && queue.allocation_list == refs_next &&
        queue.command_buffer_bytes == sizeof(command) - 1 && queue.allocation_list_size == 1);
    const auto short_trace = trace;
    const auto short_command = command_next;
    assert(osvgpu_submit_probe_copy(queue, fixture_wddm_calls) == STATUS_NOT_SUPPORTED &&
        trace == short_trace && !std::memcmp(&short_command, &command_next, sizeof(command_next)));
    fail = 0;
    short_next_buffers = false;
    assert(osvgpu_cleanup_wddm_probe(queue, fixture_wddm_calls) == STATUS_SUCCESS &&
        !queue.pending());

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
    const auto adapter_devices = reinterpret_cast<VkResult (VKAPI_PTR *)(
        VkInstance, LUID, uint32_t *, VkPhysicalDevice *)>(
        gipa(nullptr, "vk_icdEnumerateAdapterPhysicalDevices"));
    const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        gipa(instance, "vkEnumeratePhysicalDevices"));
    const auto create_device_api = reinterpret_cast<PFN_vkCreateDevice>(
        gipa(instance, "vkCreateDevice"));
    const auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        gipa(instance, "vkGetDeviceProcAddr"));
    assert(adapter_devices && enumerate && create_device_api && gdpa);
    uint32_t physical_count = 7;
    assert(enumerate(instance, &physical_count, nullptr) == VK_SUCCESS && !physical_count);
    const LUID wrong_luid{luid.LowPart + 1, luid.HighPart};
    assert(adapter_devices(instance, wrong_luid, &physical_count, nullptr) == VK_SUCCESS &&
        !physical_count);
    disable_copy = true;
    assert(adapter_devices(instance, luid, &physical_count, nullptr) == VK_SUCCESS &&
        !physical_count);
    disable_copy = false;
    assert(adapter_devices(instance, luid, &physical_count, nullptr) == VK_SUCCESS &&
        physical_count == 1);
    VkPhysicalDevice physical{};
    physical_count = 1;
    assert(adapter_devices(instance, luid, &physical_count, &physical) == VK_SUCCESS &&
        physical_count == 1 && physical && valid_loader_magic_value(physical));
    const auto families = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        gipa(instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
    VkQueueFamilyProperties family{};
    uint32_t family_count = 1;
    families(physical, &family_count, &family);
    assert(family_count == 1 && family.queueFlags == VK_QUEUE_TRANSFER_BIT &&
        family.queueCount == 1);
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{};
    queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo device_info{};
    device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    VkDevice vk_device{};
    queue_info.queueFamilyIndex = 1;
    assert(create_device_api(physical, &device_info, nullptr, &vk_device) ==
        VK_ERROR_INITIALIZATION_FAILED && !vk_device);
    queue_info.queueFamilyIndex = 0;
    queue_info.queueCount = 2;
    assert(create_device_api(physical, &device_info, nullptr, &vk_device) ==
        VK_ERROR_INITIALIZATION_FAILED && !vk_device);
    queue_info.queueCount = 1;
    device_allocator_state device_memory{};
    VkAllocationCallbacks device_callbacks{};
    device_callbacks.pUserData = &device_memory;
    device_callbacks.pfnAllocation = device_allocate;
    device_callbacks.pfnFree = device_free;
    trace.clear();
    fail_module_pin = true;
    assert(create_device_api(physical, &device_info, &device_callbacks, &vk_device) ==
        VK_ERROR_INITIALIZATION_FAILED && !vk_device && trace.empty() &&
        device_memory.allocated == 1 && device_memory.freed == 1 && module_pin_attempts == 1);
    fail_module_pin = false;
    device_memory = {};
    assert(create_device_api(physical, &device_info, &device_callbacks, &vk_device) == VK_SUCCESS &&
        vk_device && trace == "AQDC" && valid_loader_magic_value(vk_device));
    const auto get_queue = reinterpret_cast<PFN_vkGetDeviceQueue>(gdpa(vk_device, "vkGetDeviceQueue"));
    const auto get_queue_instance = reinterpret_cast<PFN_vkGetDeviceQueue>(
        gipa(instance, "vkGetDeviceQueue"));
    const auto destroy_instance_route = reinterpret_cast<PFN_vkDestroyDevice>(
        gipa(instance, "vkDestroyDevice"));
    const auto gdpa_instance_route = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        gipa(instance, "vkGetDeviceProcAddr"));
    const auto get_queue2 = reinterpret_cast<PFN_vkGetDeviceQueue2>(gdpa(vk_device, "vkGetDeviceQueue2"));
    const auto destroy_device_api = reinterpret_cast<PFN_vkDestroyDevice>(
        gdpa(vk_device, "vkDestroyDevice"));
    assert(get_queue && get_queue_instance && get_queue2 && destroy_device_api &&
        destroy_instance_route && gdpa_instance_route &&
        gdpa_instance_route(vk_device, "vkGetDeviceQueue") &&
        gdpa(vk_device, "vkQueueSubmit"));
    VkQueue vk_queue{};
    get_queue(vk_device, 0, 0, &vk_queue);
    assert(vk_queue && valid_loader_magic_value(vk_queue));
    VkQueue again{};
    get_queue(vk_device, 0, 0, &again);
    assert(again == vk_queue);
    get_queue_instance(vk_device, 0, 0, &again);
    assert(again == vk_queue);
    get_queue(vk_device, 1, 0, &again); assert(!again);
    get_queue(vk_device, 0, 1, &again); assert(!again);
    VkDeviceQueueInfo2 queue_info2{};
    queue_info2.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2;
    get_queue2(vk_device, &queue_info2, &again); assert(again == vk_queue);
    queue_info2.queueIndex = 1;
    get_queue2(vk_device, &queue_info2, &again); assert(!again);
    VkDevice sibling{};
    assert(create_device_api(physical, &device_info, &device_callbacks, &sibling) == VK_SUCCESS &&
        sibling && sibling != vk_device && device_memory.allocated == 2);
    VkQueue sibling_queue{};
    get_queue(sibling, 0, 0, &sibling_queue);
    assert(sibling_queue && sibling_queue != vk_queue);
    fail = 'c';
    destroy_device_api(vk_device, nullptr);
    assert(device_memory.freed == 1 && trace == "AQDCAQDCc");
    fail = 0;
    trace.clear();
    VkDevice successor{};
    assert(create_device_api(physical, &device_info, &device_callbacks, &successor) == VK_SUCCESS &&
        successor && trace == "cdaAQDC" && device_memory.allocated == 3 &&
        device_memory.freed == 1);
    get_queue(sibling, 0, 0, &again);
    assert(again == sibling_queue);
    destroy_device_api(successor, nullptr);
    destroy_device_api(sibling, nullptr);
    assert(device_memory.freed == 3 && trace == "cdaAQDCcdacda");

    test_empty_submissions(gdpa,create_device_api,destroy_device_api,physical,device_info);
    trace.clear();
    VkDevice transfer_device{};
    assert(create_device_api(physical, &device_info, nullptr, &transfer_device) == VK_SUCCESS &&
        transfer_device && trace == "AQDC");
    auto *source_bytes = static_cast<unsigned char *>(VirtualAlloc(nullptr,
        osvgpu_probe_buffer_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    auto *destination_bytes = static_cast<unsigned char *>(VirtualAlloc(nullptr,
        osvgpu_probe_buffer_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    assert(source_bytes && destination_bytes);
    for (UINT i = 0; i < osvgpu_probe_buffer_bytes; ++i) {
        source_bytes[i] = osvgpu_probe_pattern(i);
        destination_bytes[i] = static_cast<unsigned char>(~osvgpu_probe_pattern(i));
    }
    VkBuffer source_buffer{}, destination_buffer{};
    assert(osvgpu_vulkan_fixture_attach_buffers(transfer_device, source_bytes,
        destination_bytes, &source_buffer, &destination_buffer) == STATUS_SUCCESS &&
        source_buffer && destination_buffer && trace == "AQDCST");
    VkQueue transfer_queue{};
    get_queue_instance(transfer_device, 0, 0, &transfer_queue);
    assert(transfer_queue);
    const auto create_pool = reinterpret_cast<PFN_vkCreateCommandPool>(
        gdpa(transfer_device, "vkCreateCommandPool"));
    const auto destroy_pool = reinterpret_cast<PFN_vkDestroyCommandPool>(
        gdpa(transfer_device, "vkDestroyCommandPool"));
    const auto allocate_commands = reinterpret_cast<PFN_vkAllocateCommandBuffers>(
        gdpa(transfer_device, "vkAllocateCommandBuffers"));
    const auto begin = reinterpret_cast<PFN_vkBeginCommandBuffer>(
        gdpa(transfer_device, "vkBeginCommandBuffer"));
    const auto copy = reinterpret_cast<PFN_vkCmdCopyBuffer>(
        gdpa(transfer_device, "vkCmdCopyBuffer"));
    const auto end = reinterpret_cast<PFN_vkEndCommandBuffer>(
        gdpa(transfer_device, "vkEndCommandBuffer"));
    const auto submit = reinterpret_cast<PFN_vkQueueSubmit>(
        gdpa(transfer_device, "vkQueueSubmit"));
    assert(create_pool && destroy_pool && allocate_commands && begin && copy && end &&
        submit && gipa(instance, "vkQueueSubmit") && gipa(instance, "vkCmdCopyBuffer"));
    const auto wait_queue = reinterpret_cast<PFN_vkQueueWaitIdle>(
        gdpa(transfer_device, "vkQueueWaitIdle"));
    const auto wait_device = reinterpret_cast<PFN_vkDeviceWaitIdle>(
        gdpa(transfer_device, "vkDeviceWaitIdle"));
    assert(wait_queue && wait_device &&
        gipa(instance, "vkQueueWaitIdle") == reinterpret_cast<PFN_vkVoidFunction>(wait_queue) &&
        gipa(instance, "vkDeviceWaitIdle") == reinterpret_cast<PFN_vkVoidFunction>(wait_device));
    assert(!gipa(nullptr, "vkQueueWaitIdle") && !gipa(nullptr, "vkDeviceWaitIdle") &&
        !gdpa(VK_NULL_HANDLE, "vkQueueWaitIdle"));
    const auto initial_trace = trace;
    assert(wait_queue(transfer_queue) == VK_SUCCESS && wait_device(transfer_device) == VK_SUCCESS &&
        trace == initial_trace);
    const auto reset_pool = reinterpret_cast<PFN_vkResetCommandPool>(gdpa(transfer_device,"vkResetCommandPool"));
    const auto reset_buffer = reinterpret_cast<PFN_vkResetCommandBuffer>(gdpa(transfer_device,"vkResetCommandBuffer"));
    assert(reset_pool && reset_buffer && gipa(instance,"vkResetCommandPool")==reinterpret_cast<PFN_vkVoidFunction>(reset_pool) &&
        gipa(instance,"vkResetCommandBuffer")==reinterpret_cast<PFN_vkVoidFunction>(reset_buffer));
    assert(!gipa(nullptr,"vkResetCommandPool") && !gipa(nullptr,"vkResetCommandBuffer"));
    VkCommandPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    VkCommandPool pool{};
    assert(create_pool(transfer_device, &pool_info, nullptr, &pool) == VK_SUCCESS && pool);
    assert(reset_pool(transfer_device,pool,VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT)==VK_SUCCESS);
    VkCommandBufferAllocateInfo command_info{};
    command_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    command_info.commandPool = pool;
    command_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command_info.commandBufferCount = 1;
    VkCommandBuffer recorded{};
    assert(allocate_commands(transfer_device, &command_info, &recorded) == VK_SUCCESS &&
        recorded && valid_loader_magic_value(recorded));
    VkCommandBufferBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    VkSubmitInfo submit_info{};
    submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &recorded;
    assert(submit(transfer_queue, 0, nullptr, VK_NULL_HANDLE) == VK_SUCCESS);
    assert(begin(recorded, &begin_info) == VK_SUCCESS);
    const VkBufferCopy overflowing{4080, 32, 32};
    copy(recorded, source_buffer, destination_buffer, 1, &overflowing);
    assert(end(recorded) == VK_ERROR_INITIALIZATION_FAILED &&
        submit(transfer_queue, 1, &submit_info, VK_NULL_HANDLE) ==
            VK_ERROR_INITIALIZATION_FAILED);
    /* Without RESET_COMMAND_BUFFER_BIT, the failed recording is not initial
     * and vkBeginCommandBuffer cannot implicitly reset it. */
    assert(begin(recorded, &begin_info) == VK_ERROR_INITIALIZATION_FAILED);
    // Invalid individual-reset usage is rejected; whole-pool reset is valid.
    assert(reset_buffer(recorded,0)==VK_ERROR_UNKNOWN);
    const auto reset_trace=trace;
    assert(reset_pool(transfer_device,pool,0)==VK_SUCCESS && trace==reset_trace);
    assert(begin(recorded,&begin_info)==VK_SUCCESS);
    const VkBufferCopy abandoned{16,32,17};
    copy(recorded,source_buffer,destination_buffer,1,&abandoned);
    assert(reset_pool(transfer_device,pool,0)==VK_SUCCESS);
    assert(begin(recorded,&begin_info)==VK_SUCCESS && end(recorded)==VK_SUCCESS);
    const auto pool_empty_trace=trace;
    assert(submit(transfer_queue,1,&submit_info,VK_NULL_HANDLE)==VK_SUCCESS && trace==pool_empty_trace);
    assert(reset_pool(transfer_device,pool,VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT)==VK_SUCCESS);
    assert(begin(recorded,&begin_info)==VK_SUCCESS);
    copy(recorded,source_buffer,destination_buffer,1,&abandoned);
    assert(reset_pool(transfer_device,pool,VkCommandPoolResetFlags(2))==VK_ERROR_UNKNOWN);
    assert(end(recorded)==VK_SUCCESS); // rejected flags preserve the recording
    assert(reset_pool(transfer_device,pool,0)==VK_SUCCESS && trace==reset_trace);
    destroy_pool(transfer_device, pool, nullptr);
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool = VK_NULL_HANDLE;
    assert(create_pool(transfer_device, &pool_info, nullptr, &pool) == VK_SUCCESS && pool);
    assert(reset_pool(transfer_device,pool,VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT)==VK_SUCCESS);
    command_info.commandPool = pool;
    recorded = VK_NULL_HANDLE;
    assert(allocate_commands(transfer_device, &command_info, &recorded) == VK_SUCCESS &&
        recorded && valid_loader_magic_value(recorded));
    // Preserve dispatch data that a Vulkan loader installs after allocation.
    auto *loader_prefix=reinterpret_cast<VK_LOADER_DATA *>(recorded);
    const VK_LOADER_DATA initial_prefix=*loader_prefix;
    loader_prefix->loaderData=reinterpret_cast<void *>(uintptr_t(0x12345678));
    const VK_LOADER_DATA dispatch_prefix=*loader_prefix;
    assert(reset_buffer(recorded,VK_COMMAND_BUFFER_RESET_RELEASE_RESOURCES_BIT)==VK_SUCCESS);
    assert(!std::memcmp(loader_prefix,&dispatch_prefix,sizeof(dispatch_prefix)));
    assert(reset_pool(transfer_device,pool,0)==VK_SUCCESS && !std::memcmp(loader_prefix,&dispatch_prefix,sizeof(dispatch_prefix)));
    *loader_prefix=initial_prefix;
    assert(valid_loader_magic_value(recorded));
    simulate_ranged_copy = true;
    for (UINT pass = 0; pass < 2; ++pass) {
        const VkBufferCopy region{pass ? 128u : 16u, pass ? 256u : 32u,
            pass ? 29u : 17u};
        expected_source_offset = static_cast<UINT>(region.srcOffset);
        expected_destination_offset = static_cast<UINT>(region.dstOffset);
        expected_copy_bytes = static_cast<UINT>(region.size);
        assert(begin(recorded, &begin_info) == VK_SUCCESS);
        // Reset-capable pools permit rerecording executable/invalid buffers,
        // not a second Begin while a recording is already open.
        assert(begin(recorded, &begin_info) == VK_ERROR_INITIALIZATION_FAILED);
        copy(recorded, source_buffer, destination_buffer, 1, &region);
        if(!pass) {
            assert(reset_buffer(recorded,0)==VK_SUCCESS);
            assert(begin(recorded,&begin_info)==VK_SUCCESS && end(recorded)==VK_SUCCESS);
    const auto buffer_empty_trace=trace;
    assert(submit(transfer_queue,1,&submit_info,VK_NULL_HANDLE)==VK_SUCCESS && trace==buffer_empty_trace);
            assert(reset_buffer(recorded,VK_COMMAND_BUFFER_RESET_RELEASE_RESOURCES_BIT)==VK_SUCCESS);
            assert(begin(recorded,&begin_info)==VK_SUCCESS);
            copy(recorded,source_buffer,destination_buffer,1,&region);
        }
        // A rejected Begin must not erase the already recorded copy.
        assert(begin(recorded, &begin_info) == VK_ERROR_INITIALIZATION_FAILED);
        assert(end(recorded)==VK_SUCCESS);
        assert(reset_buffer(recorded,VkCommandBufferResetFlags(2))==VK_ERROR_UNKNOWN);
        VkSubmitInfo grouped[3]{};for(auto &batch:grouped)batch.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO;
        grouped[1]=submit_info;
        assert(submit(transfer_queue,3,grouped,VK_NULL_HANDLE)==VK_SUCCESS);
        const auto completed_trace = trace;
        assert(wait_queue(transfer_queue) == VK_SUCCESS && wait_device(transfer_device) == VK_SUCCESS &&
            wait_queue(transfer_queue) == VK_SUCCESS && trace == completed_trace);
        const BYTE saved_source=source_bytes[region.srcOffset];source_bytes[region.srcOffset]^=0x5a;
        assert(begin(recorded,&begin_info)==VK_SUCCESS&&end(recorded)==VK_SUCCESS);
        assert(submit(transfer_queue,1,&submit_info,VK_NULL_HANDLE)==VK_SUCCESS&&trace==completed_trace);
        assert(destination_bytes[region.dstOffset]==saved_source); // no stale copy replay
        source_bytes[region.srcOffset]=saved_source;
        assert((pass ? reset_pool(transfer_device,pool,VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT) : reset_buffer(recorded,0))==VK_SUCCESS);
        assert(submit(transfer_queue,1,&submit_info,VK_NULL_HANDLE)==VK_ERROR_INITIALIZATION_FAILED && trace==completed_trace);


    }
    for (UINT i = 0; i < osvgpu_probe_buffer_bytes; ++i) {
        const auto expected = i >= 32 && i < 49 ? osvgpu_probe_pattern(16 + i - 32) :
            i >= 256 && i < 285 ? osvgpu_probe_pattern(128 + i - 256) :
            static_cast<unsigned char>(~osvgpu_probe_pattern(i));
        assert(destination_bytes[i] == expected);
    }
    std::puts("PASS public pool/buffer resets: initial/recording/executable/invalid states, release hints, loader dispatch and byte-verified rerecording");
    simulate_ranged_copy = false;
    expected_source_offset = expected_destination_offset = 0;
    expected_copy_bytes = osvgpu_probe_buffer_bytes;
    destroy_pool(transfer_device, pool, nullptr);
    destroy_device_api(transfer_device, nullptr);
    assert(trace == "AQDCSTRFRFtscda");

    // Backend render, signal and completion-timeout failures must never turn
    // into successful idle returns or permit later work on the lost device.
    for (unsigned failure = 0; failure < 3; ++failure) {
        trace.clear();
        VkDevice lost_device{};
        assert(create_device_api(physical, &device_info, nullptr, &lost_device) == VK_SUCCESS);
        auto *lost_source = static_cast<unsigned char *>(VirtualAlloc(nullptr,
            osvgpu_probe_buffer_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        auto *lost_destination = static_cast<unsigned char *>(VirtualAlloc(nullptr,
            osvgpu_probe_buffer_bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        assert(lost_source && lost_destination);
        std::memset(lost_source, 0x35, osvgpu_probe_buffer_bytes);
        std::memset(lost_destination, 0xca, osvgpu_probe_buffer_bytes);
        VkBuffer lost_buffers[2]{};
        assert(osvgpu_vulkan_fixture_attach_buffers(lost_device, lost_source,
            lost_destination, &lost_buffers[0], &lost_buffers[1]) == STATUS_SUCCESS);
        VkQueue lost_queue{};
        get_queue_instance(lost_device, 0, 0, &lost_queue);
        VkCommandPool lost_pool{};
        assert(create_pool(lost_device, &pool_info, nullptr, &lost_pool) == VK_SUCCESS);
        command_info.commandPool = lost_pool;
        VkCommandBuffer lost_command{};
        assert(allocate_commands(lost_device, &command_info, &lost_command) == VK_SUCCESS);
        assert(begin(lost_command, &begin_info) == VK_SUCCESS);
        const VkBufferCopy full_copy{0, 0, osvgpu_probe_buffer_bytes};
        copy(lost_command, lost_buffers[0], lost_buffers[1], 1, &full_copy);
        assert(end(lost_command) == VK_SUCCESS);
        submit_info.pCommandBuffers = &lost_command;
        fail = failure == 0 ? 'R' : failure == 1 ? 'F' : 0;
        skip_signal = failure == 2;
        assert(submit(lost_queue, 1, &submit_info, VK_NULL_HANDLE) == VK_ERROR_DEVICE_LOST);
        fail = 0;
        skip_signal = false;
        const auto failed_trace = trace;
        assert(wait_queue(lost_queue) == VK_ERROR_DEVICE_LOST &&
            wait_device(lost_device) == VK_ERROR_DEVICE_LOST &&
            submit(lost_queue, 1, &submit_info, VK_NULL_HANDLE) == VK_ERROR_DEVICE_LOST &&
            submit(lost_queue, 0, nullptr, VK_NULL_HANDLE) == VK_ERROR_DEVICE_LOST &&
            trace == failed_trace);
        destroy_pool(lost_device, lost_pool, nullptr);
        destroy_device_api(lost_device, nullptr);
        check_backing(0, MEM_FREE);
        check_backing(1, MEM_FREE);
    }
    std::puts("PASS public queue/device idle before and after byte-verified submissions; sticky render/signal/timeout device loss");
    test_free_command_arrays(gdpa,create_device_api,destroy_device_api,physical,device_info);

    short_context = true;
    fail = 'c';
    trace.clear();
    VkDevice rejected{};
    assert(create_device_api(physical, &device_info, &device_callbacks, &rejected) ==
        VK_ERROR_INITIALIZATION_FAILED && !rejected && trace == "AQDCc" &&
        device_memory.allocated == 4 && device_memory.freed == 4);
    short_context = false;
    fail = 0;
    trace.clear();
    VkDevice recovered{};
    assert(create_device_api(physical, &device_info, &device_callbacks, &recovered) == VK_SUCCESS &&
        recovered && trace == "cdaAQDC");
    destroy_device_api(recovered, nullptr);
    assert(device_memory.allocated == 5 && device_memory.freed == 5 &&
        trace == "cdaAQDCcda");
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
