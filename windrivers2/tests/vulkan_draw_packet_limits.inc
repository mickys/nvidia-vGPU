// SPDX-License-Identifier: MIT
static void check_limits()
{
    VkPhysicalDeviceProperties properties{};
    p_vkGetPhysicalDeviceProperties(physical, &properties);
    NEED(properties.vendorID == 0x10de && properties.deviceID == 0x26b1);
    NEED(properties.apiVersion == VK_API_VERSION_1_0);
    const auto &limits = properties.limits;
    NEED(limits.maxFramebufferWidth >= extent && limits.maxFramebufferHeight >= extent &&
        limits.maxFramebufferLayers >= 1 && limits.maxColorAttachments >= 1 &&
        limits.maxViewports >= 1 && limits.maxViewportDimensions[0] >= extent &&
        limits.maxViewportDimensions[1] >= extent && limits.maxVertexInputBindings >= 1 &&
        limits.maxVertexInputAttributes >= 1 && limits.maxVertexInputBindingStride >= 16 &&
        (limits.framebufferColorSampleCounts & VK_SAMPLE_COUNT_1_BIT));
    uint32_t count = 1;
    VkQueueFamilyProperties queue_properties{};
    p_vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, &queue_properties);
    NEED(count == 1 && queue_properties.queueCount &&
        (queue_properties.queueFlags & VK_QUEUE_GRAPHICS_BIT));
    auto image_format = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(
        gipa(instance, "vkGetPhysicalDeviceImageFormatProperties"));
    auto format = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
        gipa(instance, "vkGetPhysicalDeviceFormatProperties"));
    NEED(image_format && format);
    VkImageFormatProperties image_properties{};
    NEED(image_format(physical, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D,
        VK_IMAGE_TILING_LINEAR, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0, &image_properties) == VK_SUCCESS);
    NEED(image_properties.maxExtent.width >= extent && image_properties.maxExtent.height >= extent &&
        image_properties.maxExtent.depth >= 1 && image_properties.maxMipLevels >= 1 &&
        image_properties.maxArrayLayers >= 1 && (image_properties.sampleCounts & VK_SAMPLE_COUNT_1_BIT));
    VkFormatProperties vertex_properties{};
    format(physical, VK_FORMAT_R32G32B32A32_SFLOAT, &vertex_properties);
    NEED(vertex_properties.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT);
}
