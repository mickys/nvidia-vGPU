// SPDX-License-Identifier: MIT
// Input pNext rule for vkCreateDevice, vkCreateSampler, vkCreateBufferView,
// vkCreateImage, vkCreateImageView, vkCreateEvent, vkCreateQueryPool and the
// shader stages of compute and graphics pipelines. Included by
// osvgpu_vulkan_icd.cpp before sampler_info_valid.

// Hands every node of an input chain to visit, once and in order, and returns
// the first result of visit that is not VK_SUCCESS. A chain that loops is not a
// legal chain and is refused with VK_ERROR_FEATURE_NOT_PRESENT, before any node
// is visited a second time, so the walk always ends.
template <typename Visit>
static VkResult walk_create_info_chain(const void *next, Visit visit)
{
    auto *slow = static_cast<const VkBaseInStructure *>(next);
    auto *fast = slow;
    while (slow) {
        const VkResult result = visit(*slow);
        if (result != VK_SUCCESS) return result;
        slow = slow->pNext;
        if (fast) fast = fast->pNext;
        if (fast) fast = fast->pNext;
        if (fast && fast == slow) return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    return VK_SUCCESS;
}

// A driver skips, reading only sType and pNext, every structure that is not
// defined by a core version or extension it supports. That covers structures
// private to a layer and structures of versions and extensions this device
// does not offer, whatever feature they ask for. The production device offers
// nothing that gives a buffer view, image, image view, event or query pool create
// info a structure to act on, so every node of theirs is skipped, as is every node of a sampler
// or shader stage chain except the one named below. Handle a structure for them
// here when its provider is added; create_device reads the ones it knows in its
// own visitor.
//
// One provider is offered: VK_EXT_debug_utils, whose
// VkDebugUtilsObjectNameInfoEXT may extend VkSamplerCreateInfo and
// VkPipelineShaderStageCreateInfo. A caller that has an object for the name to
// apply to passes debug_name; for a chain that does not loop it receives the
// first such structure if the instance of device enabled the extension, else
// null. A shader stage has no handle, and the driver keeps no per-stage record,
// so the stage callers skip the name too.
static bool skip_create_info_chain(const void *next, VkDevice device = VK_NULL_HANDLE,
    const VkDebugUtilsObjectNameInfoEXT **debug_name = nullptr)
{
    const VkDebugUtilsObjectNameInfoEXT *name = nullptr;
    if (walk_create_info_chain(next, [&name](const VkBaseInStructure &node) {
            if (!name && node.sType == VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT)
                name = reinterpret_cast<const VkDebugUtilsObjectNameInfoEXT *>(&node);
            return VK_SUCCESS;
        }) != VK_SUCCESS)
        return false;
    if (debug_name) *debug_name = debug_utils_device_enabled(device) ? name : nullptr;
    return true;
}
