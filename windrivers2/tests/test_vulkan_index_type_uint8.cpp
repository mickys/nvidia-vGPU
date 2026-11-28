// SPDX-License-Identifier: MIT
// Run with the installed Vulkan ICD and vertex.spv and fragment.spv beside the runner.
#define OSVGPU_OUTPUT_STATE_TEST
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#include "test_vulkan_raster_state.cpp"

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

static void run_uint8(const char *extension, VkIndexType index_type)
{
    uint32_t count = 0;
    NEED(p_vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> extensions(count);
    NEED(p_vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, extensions.data()) == VK_SUCCESS);
    bool listed = false;
    for (const auto &entry : extensions)
        listed |= !std::strcmp(extension, entry.extensionName) && entry.specVersion >= 1;
    NEED(listed);

    VkPhysicalDeviceIndexTypeUint8FeaturesKHR index{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INDEX_TYPE_UINT8_FEATURES_KHR};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &index};
    p_vkGetPhysicalDeviceFeatures2KHR(physical, &features);
    NEED(index.indexTypeUint8 == VK_TRUE);

    const float priority = 1;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &index};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue_info;
    info.enabledExtensionCount = 1;
    info.ppEnabledExtensionNames = &extension;
    NEED(p_vkCreateDevice(physical, &info, nullptr, &device) == VK_SUCCESS);
    load_device_functions();
    create_resources();

    void *mapped = nullptr;
    NEED(p_vkMapMemory(device, index_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    constexpr VkDeviceSize offset = 129;
    // Bind an odd byte offset, then skip a deliberately different first index.
    // The remaining indices select only the right-hand triangle.
    const uint8_t elements[] = {0, 3, 4, 5};
    std::memcpy(static_cast<unsigned char *>(mapped) + offset, elements, sizeof(elements));
    p_vkUnmapMemory(device, index_memory);

    VkPipeline pipeline = VK_NULL_HANDLE;
    NEED(make_pipeline({}, pipeline) == VK_SUCCESS);
    const int before = failures;
    run_case({extension, [&] {
        bind(pipeline);
        vertices_at(at_pair);
        p_vkCmdBindIndexBuffer(command, indices, offset, index_type);
        p_vkCmdDrawIndexed(command, 3, 1, 1, 0, 0);
    }, pair_coverage(false, true), {}});
    if (failures == before) std::printf("PASS %s pixel readback\n", extension);

    p_vkDestroyPipeline(device, pipeline, nullptr);
    destroy_resources();
    p_vkDestroyDevice(device, nullptr);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc != 2) return 2;
    create_instance(argv[1], nullptr);
    check_limits();
    run_uint8(VK_EXT_INDEX_TYPE_UINT8_EXTENSION_NAME, VK_INDEX_TYPE_UINT8_EXT);
    run_uint8(VK_KHR_INDEX_TYPE_UINT8_EXTENSION_NAME, VK_INDEX_TYPE_UINT8_KHR);
    p_vkDestroyInstance(instance, nullptr);
    return failures ? 1 : 0;
}
