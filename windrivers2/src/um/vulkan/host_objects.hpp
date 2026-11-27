// SPDX-License-Identifier: MIT
//
// Objects that exist only on the host: VK_EXT_private_data slots and
// VK_KHR_deferred_host_operations tracking objects. See host_objects.inc.
#pragma once

// One (object, value) pair of a private data slot. An entry whose handle is zero
// belongs to a destroyed object; the next vkSetPrivateDataEXT on the same chain
// takes it over. Entries are only allocated by vkSetPrivateDataEXT and only
// freed with their slot, so destroying an unrelated object never calls the
// slot's allocator.
struct osvgpu_private_data_entry {
    osvgpu_private_data_entry *next;
    uint64_t handle;
    uint64_t data;
    VkObjectType type;
};

static constexpr uint32_t osvgpu_private_data_buckets = 64;

struct VkPrivateDataSlot_T {
    VkDevice_T *owner;
    VkPrivateDataSlot_T *next;
    VkAllocationCallbacks allocator;
    osvgpu_private_data_entry *buckets[osvgpu_private_data_buckets];
    // The slot lives in the block that vkCreateDevice reserved for
    // VkDevicePrivateDataCreateInfo, and goes back to it when destroyed.
    bool reserved;
};

struct VkDeferredOperationKHR_T {
    VkDevice_T *owner;
    VkDeferredOperationKHR_T *next;
    VkAllocationCallbacks allocator;
};
