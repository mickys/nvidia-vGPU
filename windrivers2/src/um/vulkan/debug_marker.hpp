// SPDX-License-Identifier: MIT
// Host records of VK_EXT_debug_marker. Included by osvgpu_vulkan_icd.cpp before
// the device and command buffer structures; debug_marker.inc holds the
// commands.
#pragma once

struct VkDevice_T;

struct osvgpu_marker_tag {
    osvgpu_marker_tag *next;
    uint64_t name;
    size_t size;
    void *bytes;
};

// The name and tags an application attached to one object with the debug
// marker commands. Guarded by VkDevice_T::marker_lock.
struct osvgpu_marker_object {
    osvgpu_marker_object *next;
    VkDebugReportObjectTypeEXT type;
    uint64_t object;
    char *name;
    osvgpu_marker_tag *tags;
};

enum class osvgpu_marker_action : uint32_t { begin, end, insert };

// One vkCmdDebugMarker* command, in recording order. It is a single allocation
// from the command pool's allocator: the marker name follows the structure.
// The records change nothing on the GPU, so they are not part of the command
// list that submission walks.
struct osvgpu_marker_command {
    osvgpu_marker_command *next;
    osvgpu_marker_action action;
    float color[4];
};
