// SPDX-License-Identifier: MIT
// Host records of VK_EXT_validation_cache. Included by osvgpu_vulkan_icd.cpp
// before the device structure; validation_cache.inc holds the commands.
#pragma once

struct VkDevice_T;

// What the cache remembers about one SPIR-V module this driver accepted.
struct osvgpu_validation_entry {
    uint8_t digest[16];
};

struct VkValidationCacheEXT_T {
    VkValidationCacheEXT_T *next;
    VkDevice_T *owner;
    VkAllocationCallbacks allocator;
    // Shader module and pipeline creation may use one cache from many threads.
    SRWLOCK lock;
    osvgpu_validation_entry *entries; // sorted, without duplicates
    uint32_t count, capacity;
};
