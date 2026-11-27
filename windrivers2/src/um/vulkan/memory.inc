// SPDX-License-Identifier: MIT
// Device-memory commands and their dispatch. Included by
// osvgpu_vulkan_icd.cpp after the core memory entry points.

// The profile advertises no lazily allocated memory type, so no memory object
// can legally have a commitment. Report that nothing is lazily committed.
static VKAPI_ATTR void VKAPI_CALL get_device_memory_commitment(VkDevice,
    VkDeviceMemory, VkDeviceSize *committed)
{
    if (committed) *committed = 0;
}

// VK_KHR_map_memory2. Placed and reserving maps need VK_EXT_map_memory_placed,
// which is not advertised, so every flag is refused.
static VKAPI_ATTR VkResult VKAPI_CALL map_memory2(VkDevice device,
    const VkMemoryMapInfoKHR *info, void **data)
{
    if (!data) return VK_ERROR_MEMORY_MAP_FAILED;
    *data = nullptr;
    if (!info || info->sType != VK_STRUCTURE_TYPE_MEMORY_MAP_INFO_KHR || info->flags)
        return VK_ERROR_MEMORY_MAP_FAILED;
    return map_memory(device, info->memory, info->offset, info->size, 0, data);
}

static VKAPI_ATTR VkResult VKAPI_CALL unmap_memory2(VkDevice device,
    const VkMemoryUnmapInfoKHR *info)
{
    if (!info || info->sType != VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO_KHR || info->flags)
        return VK_ERROR_MEMORY_MAP_FAILED;
    unmap_memory(device, info->memory);
    return VK_SUCCESS;
}

static PFN_vkVoidFunction osvgpu_memory_device_proc(VkDevice device, const char *name)
{
    if (!std::strcmp(name, "vkGetDeviceMemoryCommitment"))
        return reinterpret_cast<PFN_vkVoidFunction>(get_device_memory_commitment);
    if (device->map_memory2_enabled) {
        if (!std::strcmp(name, "vkMapMemory2KHR"))
            return reinterpret_cast<PFN_vkVoidFunction>(map_memory2);
        if (!std::strcmp(name, "vkUnmapMemory2KHR"))
            return reinterpret_cast<PFN_vkVoidFunction>(unmap_memory2);
    }
    return nullptr;
}

static PFN_vkVoidFunction osvgpu_memory_instance_proc(const char *name)
{
    if (!std::strcmp(name, "vkGetDeviceMemoryCommitment"))
        return reinterpret_cast<PFN_vkVoidFunction>(get_device_memory_commitment);
    if (!std::strcmp(name, "vkMapMemory2KHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(map_memory2);
    if (!std::strcmp(name, "vkUnmapMemory2KHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(unmap_memory2);
    return nullptr;
}
