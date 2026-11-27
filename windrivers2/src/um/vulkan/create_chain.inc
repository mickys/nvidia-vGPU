// SPDX-License-Identifier: MIT
// Input pNext rule for vkCreateSampler, vkCreateBufferView, vkCreateEvent and
// vkCreateQueryPool. Included by osvgpu_vulkan_icd.cpp before
// sampler_info_valid.

// A driver skips, reading only sType and pNext, every structure that is not
// defined by a core version or extension it supports. That covers structures
// private to a layer and structures of versions and extensions this device
// does not offer, whatever feature they ask for. The production device offers
// nothing that gives either create info a structure to act on, so every node is
// skipped. The same holds for events and query pools. Handle a structure here
// when its provider is added. A chain that loops is not a legal chain and is
// refused.
static bool skip_create_info_chain(const void *next)
{
    auto *slow = static_cast<const VkBaseInStructure *>(next);
    auto *fast = slow;
    while (fast && fast->pNext) {
        slow = slow->pNext;
        fast = fast->pNext->pNext;
        if (fast && fast == slow) return false;
    }
    return true;
}
