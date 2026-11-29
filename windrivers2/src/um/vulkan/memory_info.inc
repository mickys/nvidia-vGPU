// SPDX-License-Identifier: MIT
// VK_EXT_memory_budget and VK_KHR_dedicated_allocation. Included by
// osvgpu_vulkan_icd.cpp before the device memory functions.
//
// There is one heap of system memory. Its budget is the heap size and its usage
// is the committed size of every VkDeviceMemory this process holds, on all
// devices. Both are estimates, as the extension defines them: the driver's own
// shader and staging allocations are not counted.
//
// No resource prefers or requires a dedicated allocation: every buffer and
// image binds anywhere in the one memory type. A dedicated allocation is an
// ordinary one, so VkMemoryDedicatedAllocateInfo needs no handling in
// vkAllocateMemory (the create chain walker skips it).

static std::atomic<uint64_t> osvgpu_process_memory_bytes{0};

// Writes VkPhysicalDeviceMemoryBudgetPropertiesEXT in the output chain of
// vkGetPhysicalDeviceMemoryProperties2KHR.
static void write_memory_budget(const VkPhysicalDeviceMemoryProperties &memory, void *chain)
{
    auto *node = static_cast<VkBaseOutStructure *>(chain);
    for (uint32_t i = 0; node && i < 64; ++i, node = node->pNext) {
        if (node->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT)
            continue;
        auto *budget = reinterpret_cast<VkPhysicalDeviceMemoryBudgetPropertiesEXT *>(node);
        const uint64_t used = osvgpu_process_memory_bytes.load();
        for (uint32_t heap = 0; heap < VK_MAX_MEMORY_HEAPS; ++heap) {
            const bool real = heap < memory.memoryHeapCount;
            budget->heapBudget[heap] = real ? memory.memoryHeaps[heap].size : 0;
            budget->heapUsage[heap] = real ? used : 0;
        }
    }
}
