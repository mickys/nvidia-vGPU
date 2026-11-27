// SPDX-License-Identifier: MIT
// Input pNext rule for vkCreateDevice, vkCreateSampler, vkCreateBufferView,
// vkCreateEvent and vkCreateQueryPool. Included by osvgpu_vulkan_icd.cpp before
// sampler_info_valid.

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
// nothing that gives a sampler, buffer view, event or query pool create info a
// structure to act on, so every node of theirs is skipped. Handle a structure
// for them here when its provider is added; create_device reads the ones it
// knows in its own visitor.
static bool skip_create_info_chain(const void *next)
{
    return walk_create_info_chain(next,
        [](const VkBaseInStructure &) { return VK_SUCCESS; }) == VK_SUCCESS;
}
