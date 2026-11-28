// SPDX-License-Identifier: MIT
// VK_EXT_memory_priority and VK_EXT_pageable_device_local_memory. Included by
// osvgpu_vulkan_icd.cpp before allocate_memory.
//
// A priority is a hint about which memory should stay resident when memory runs
// short. The one that decides that here is the WDDM video memory manager. A
// Vulkan memory object has no WDDM allocation of its own: each buffer or image
// bound to it gets one over its part of the memory. So the driver keeps the
// priority on the memory object and hands it to the video memory manager
// (D3DKMTSetAllocationPriority) for every such allocation: when one is created,
// and for all of them when vkSetDeviceMemoryPriorityEXT changes it. The
// manager may page any of these allocations out and back, which is what
// pageableDeviceLocalMemory reports.
//
// The five WDDM levels are evenly spaced, MINIMUM 0x28000000 to MAXIMUM
// 0xc8000000, and the priority maps onto that range linearly: 0 is MINIMUM,
// 0.5 (the Vulkan default) is NORMAL, 1 is MAXIMUM.
//
// A device that enabled neither feature nor the pageable extension makes no
// priority call at all.
//
// Locking: VkDeviceMemory_T::priority and the calls are under sync_lock. The
// calls do not wait for the GPU and run no application code. A buffer is marked
// as being destroyed under the same lock before its allocation goes, so every
// handle used here is live.

static constexpr uint32_t osvgpu_wddm_priority_minimum = 0x28000000u; // D3DDDI_ALLOCATIONPRIORITY_MINIMUM
static constexpr uint32_t osvgpu_wddm_priority_maximum = 0xc8000000u; // D3DDDI_ALLOCATIONPRIORITY_MAXIMUM
static constexpr float osvgpu_default_memory_priority = 0.5f;

static bool memory_priority_value_valid(float priority)
{
    return priority >= 0.0f && priority <= 1.0f; // false for NaN
}

static uint32_t wddm_allocation_priority(float priority)
{
    constexpr double span =
        osvgpu_wddm_priority_maximum - osvgpu_wddm_priority_minimum;
    return osvgpu_wddm_priority_minimum +
        static_cast<uint32_t>(static_cast<double>(priority) * span + 0.5);
}

// Kept apart from osvgpu_wddm_calls: they are optional, and only this file
// makes them.
struct osvgpu_priority_calls {
    decltype(&D3DKMTSetAllocationPriority) set;
    decltype(&D3DKMTGetAllocationPriority) get;
};
#ifdef OSVGPU_WDDM_FIXTURE
static osvgpu_priority_calls fixture_priority_calls;
extern "C" void osvgpu_vulkan_fixture_set_priority_calls(
    decltype(&D3DKMTSetAllocationPriority) set,
    decltype(&D3DKMTGetAllocationPriority) get)
{
    fixture_priority_calls = {set, get};
}
static const osvgpu_priority_calls &priority_calls() { return fixture_priority_calls; }
#else
static const osvgpu_priority_calls &priority_calls()
{
    static const osvgpu_priority_calls calls{D3DKMTSetAllocationPriority,
        D3DKMTGetAllocationPriority};
    return calls;
}
#endif

static bool memory_priority_used(VkDevice device)
{
    return device->memory_priority_feature || device->pageable_memory_extension_enabled;
}

// Caller holds sync_lock exclusively. A hint: a failure changes nothing the
// application can rely on, so it is only reported on the debug channel.
static void apply_memory_priority_locked(VkDevice device, VkBuffer buffer)
{
    if (!memory_priority_used(device) || !priority_calls().set || !buffer->live ||
        buffer->destroying || !buffer->memory || !buffer->allocation) return;
    const D3DKMT_HANDLE allocation = buffer->allocation;
    const UINT priority = wddm_allocation_priority(buffer->memory->priority);
    D3DKMT_SETALLOCATIONPRIORITY arguments{};
    arguments.hDevice = device->transfer->backend.device;
    arguments.phAllocationList = &allocation;
    arguments.AllocationCount = 1;
    arguments.pPriorities = &priority;
    const NTSTATUS status = priority_calls().set(&arguments);
    if (status != STATUS_SUCCESS)
        osvgpu_icd_debug("set allocation priority NTSTATUS",
            static_cast<unsigned long>(status));
}

// The allocation priority of vkAllocateMemory. The structure counts only on a
// device with the memoryPriority feature; any other device skips it.
static bool read_memory_priority(VkDevice device, const VkBaseInStructure &node,
    float &priority)
{
    if (node.sType != VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT ||
        !device->memory_priority_feature) return true;
    const float requested = reinterpret_cast<
        const VkMemoryPriorityAllocateInfoEXT &>(node).priority;
    if (!memory_priority_value_valid(requested)) return false;
    priority = requested;
    return true;
}

static VKAPI_ATTR void VKAPI_CALL set_device_memory_priority(VkDevice device,
    VkDeviceMemory memory, float priority)
{
    if (!device || !memory || !device->pageable_memory_extension_enabled ||
        !memory_priority_value_valid(priority)) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkDeviceMemory found = device->memories;
    while (found && found != memory) found = found->next;
    if (found && !found->freed) {
        found->priority = priority;
        for (VkBuffer buffer = device->owned_buffers; buffer; buffer = buffer->next)
            if (buffer->memory == found) apply_memory_priority_locked(device, buffer);
    }
    ReleaseSRWLockExclusive(&device->sync_lock);
}

// Diagnostic export, for tests: the priority the video memory manager reports
// for each WDDM allocation now bound to a memory object, newest binding first.
// *count is the capacity of priorities on entry and the number of allocations on
// return. It only reads.
extern "C" ICD_EXPORT VkResult WINAPI osvgpu_vulkan_query_memory_priority(
    VkDevice device, VkDeviceMemory memory, uint32_t *count, uint32_t *priorities)
{
    if (!device || !memory || !count || !priority_calls().get)
        return VK_ERROR_INITIALIZATION_FAILED;
    const uint32_t capacity = priorities ? *count : 0;
    uint32_t found = 0;
    VkResult result = VK_SUCCESS;
    AcquireSRWLockExclusive(&device->sync_lock);
    for (VkBuffer buffer = device->owned_buffers; buffer; buffer = buffer->next) {
        if (buffer->memory != memory || !buffer->live || buffer->destroying ||
            !buffer->allocation) continue;
        if (found < capacity) {
            const D3DKMT_HANDLE allocation = buffer->allocation;
            UINT value = 0;
            D3DKMT_GETALLOCATIONPRIORITY arguments{};
            arguments.hDevice = device->transfer->backend.device;
            arguments.phAllocationList = &allocation;
            arguments.AllocationCount = 1;
            arguments.pPriorities = &value;
            const NTSTATUS status = priority_calls().get(&arguments);
            if (status != STATUS_SUCCESS) {
                osvgpu_icd_debug("get allocation priority NTSTATUS",
                    static_cast<unsigned long>(status));
                result = VK_ERROR_UNKNOWN;
            }
            priorities[found] = value;
        }
        ++found;
    }
    ReleaseSRWLockExclusive(&device->sync_lock);
    *count = found;
    return result;
}

static void fill_memory_priority_features(void *chain)
{
    for (auto *node = static_cast<VkBaseOutStructure *>(chain); node;
         node = node->pNext) {
        if (node->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT)
            reinterpret_cast<VkPhysicalDeviceMemoryPriorityFeaturesEXT *>(node)
                ->memoryPriority = VK_TRUE;
        else if (node->sType ==
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT)
            reinterpret_cast<VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT *>(node)
                ->pageableDeviceLocalMemory = VK_TRUE;
    }
}

// A null device is an instance-level lookup: every physical device offers the
// extension. The caller checks the instance dependency.
static PFN_vkVoidFunction memory_priority_proc_addr(VkDevice device, const char *name)
{
    if ((!device || device->pageable_memory_extension_enabled) &&
        !std::strcmp(name, "vkSetDeviceMemoryPriorityEXT"))
        return reinterpret_cast<PFN_vkVoidFunction>(set_device_memory_priority);
    return nullptr;
}
