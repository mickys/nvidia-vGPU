// SPDX-License-Identifier: MIT
// VK_EXT_global_priority, VK_KHR_global_priority and
// VK_EXT_global_priority_query. Included by osvgpu_vulkan_icd.cpp before
// device creation and the queue family queries.
//
// The driver does not change how the host schedules its queue. It grants the
// priorities that ask for no more than the default, low and medium, and refuses
// high and realtime with VK_ERROR_NOT_PERMITTED_KHR, which the specification
// allows when a priority is not permitted. The queue family query reports the
// two it grants.
// The input chain walker, defined in vulkan/create_chain.inc (included later).
template <typename Visit>
static VkResult walk_create_info_chain(const void *next, Visit visit);

struct osvgpu_global_priority_extension {
    const char *name;
    uint32_t spec_version, bit;
};
static constexpr uint32_t osvgpu_global_priority_ext = 1u;
static constexpr uint32_t osvgpu_global_priority_khr = 2u;
static constexpr uint32_t osvgpu_global_priority_query = 4u;
static const osvgpu_global_priority_extension global_priority_extensions[] = {
    {VK_EXT_GLOBAL_PRIORITY_EXTENSION_NAME, VK_EXT_GLOBAL_PRIORITY_SPEC_VERSION,
        osvgpu_global_priority_ext},
    {VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME, VK_KHR_GLOBAL_PRIORITY_SPEC_VERSION,
        osvgpu_global_priority_khr},
    {VK_EXT_GLOBAL_PRIORITY_QUERY_EXTENSION_NAME, VK_EXT_GLOBAL_PRIORITY_QUERY_SPEC_VERSION,
        osvgpu_global_priority_query},
};

static uint32_t global_priority_extension_bit(const char *name)
{
    for (const auto &extension : global_priority_extensions)
        if (!std::strcmp(name, extension.name)) return extension.bit;
    return 0;
}

// The enabled extensions' own rules: the query extension needs the EXT priority
// extension, and the query feature needs one of the two that define it.
static bool global_priority_enable_valid(uint32_t enabled, bool query_feature)
{
    if ((enabled & osvgpu_global_priority_query) && !(enabled & osvgpu_global_priority_ext))
        return false;
    return !query_feature ||
        (enabled & (osvgpu_global_priority_khr | osvgpu_global_priority_query));
}

// The queue create info's chain, by the rule of vulkan/create_chain.inc:
// unknown and inapplicable structures are skipped and only a looping chain is
// refused. The one structure read is a global priority, which applies when one
// of the priority extensions is enabled.
static VkResult global_priority_queue_result(const void *next, uint32_t enabled)
{
    const VkDeviceQueueGlobalPriorityCreateInfoKHR *request = nullptr;
    const VkResult walked = walk_create_info_chain(next,
        [&request](const VkBaseInStructure &node) {
            if (!request &&
                node.sType == VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR)
                request = reinterpret_cast<const VkDeviceQueueGlobalPriorityCreateInfoKHR *>(&node);
            return VK_SUCCESS;
        });
    if (walked != VK_SUCCESS) return walked;
    if (!request || !(enabled & (osvgpu_global_priority_ext | osvgpu_global_priority_khr)))
        return VK_SUCCESS;
    switch (request->globalPriority) {
    case VK_QUEUE_GLOBAL_PRIORITY_LOW_KHR:
    case VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR:
        return VK_SUCCESS;
    case VK_QUEUE_GLOBAL_PRIORITY_HIGH_KHR:
    case VK_QUEUE_GLOBAL_PRIORITY_REALTIME_KHR:
        return VK_ERROR_NOT_PERMITTED_KHR;
    default:
        return VK_ERROR_INITIALIZATION_FAILED;
    }
}

// vkGetPhysicalDeviceQueueFamilyProperties2's chain.
static void fill_queue_global_priorities(void *next)
{
    for (auto *node = static_cast<VkBaseOutStructure *>(next); node; node = node->pNext) {
        if (node->sType != VK_STRUCTURE_TYPE_QUEUE_FAMILY_GLOBAL_PRIORITY_PROPERTIES_KHR)
            continue;
        auto &properties = *reinterpret_cast<VkQueueFamilyGlobalPriorityPropertiesKHR *>(node);
        properties.priorityCount = 2;
        properties.priorities[0] = VK_QUEUE_GLOBAL_PRIORITY_LOW_KHR;
        properties.priorities[1] = VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR;
    }
}
