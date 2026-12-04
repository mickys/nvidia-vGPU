// SPDX-License-Identifier: MIT
// Run with the installed Vulkan ICD and vertex.spv and fragment.spv beside the runner.
#define OSVGPU_OUTPUT_STATE_TEST
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#include "test_vulkan_raster_state.cpp"

#include "vulkan_draw_packet_limits.inc"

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
    vulkan_probe::Arguments args;
    if (!vulkan_probe::parse(argc, argv, {1}, args))
        return vulkan_probe::finish("arguments", 2);
    create_instance(args.positional[0], nullptr);
    check_limits();
    run_uint8(VK_EXT_INDEX_TYPE_UINT8_EXTENSION_NAME, VK_INDEX_TYPE_UINT8_EXT);
    run_uint8(VK_KHR_INDEX_TYPE_UINT8_EXTENSION_NAME, VK_INDEX_TYPE_UINT8_KHR);
    p_vkDestroyInstance(instance, nullptr);
    return raster_finish(failures ? 1 : 0);
}
