// SPDX-License-Identifier: MIT
#pragma once
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include <vulkan/vulkan.h>

extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetInstanceProcAddr(VkInstance, const char *);

static const auto vkGetInstanceProcAddr = vk_icdGetInstanceProcAddr;
static PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr;
static PFN_vkCreateSemaphore vkCreateSemaphore;

#define CUBE_ENTRY(name) [[maybe_unused]] static PFN_##name name;
#include "vk653/cube_dispatch.inc"
#undef CUBE_ENTRY

static VkResult vkCreateInstance(const VkInstanceCreateInfo *, const VkAllocationCallbacks *, VkInstance *);
