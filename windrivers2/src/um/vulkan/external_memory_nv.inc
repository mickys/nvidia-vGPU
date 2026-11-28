// SPDX-License-Identifier: MIT
// VK_NV_external_memory_capabilities. Included by osvgpu_vulkan_icd.cpp before
// vk_icdGetPhysicalDeviceProcAddr.
//
// This driver cannot export or import memory through any handle type, so the
// answer for an image has two forms. With no handle type it is exactly
// vkGetPhysicalDeviceImageFormatProperties, and the three external members are
// zero. With a handle type, the combination is not supported. The extension
// adds no structure to any other query and needs no device identity, unlike
// VK_KHR_external_memory_capabilities.
static VKAPI_ATTR VkResult VKAPI_CALL get_external_image_format_properties_nv(
    VkPhysicalDevice physical, VkFormat format, VkImageType type,
    VkImageTiling tiling, VkImageUsageFlags usage, VkImageCreateFlags flags,
    VkExternalMemoryHandleTypeFlagsNV handle_type,
    VkExternalImageFormatPropertiesNV *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = {};
    if (handle_type) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    return get_image_format_properties(physical, format, type, tiling, usage, flags,
        &out->imageFormatProperties);
}
