// SPDX-License-Identifier: MIT
// Run with the installed Vulkan ICD and vertex.spv and fragment.spv beside the runner.
#define OSVGPU_OUTPUT_STATE_TEST
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#include "test_vulkan_raster_state.cpp"
#include "vulkan_draw_packet_limits.inc"
#include <array>

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    vulkan_probe::Arguments args;
    if (!vulkan_probe::parse(argc, argv, {1}, args))
        return vulkan_probe::finish("arguments", 2);
    create_instance(args.positional[0], nullptr);
    check_limits();

    const char *extension = VK_EXT_PRIMITIVE_TOPOLOGY_LIST_RESTART_EXTENSION_NAME;
    uint32_t count = 0;
    NEED(p_vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> extensions(count);
    NEED(p_vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, extensions.data()) == VK_SUCCESS);
    bool listed = false;
    for (const auto &entry : extensions)
        listed |= !std::strcmp(extension, entry.extensionName) &&
            entry.specVersion >= VK_EXT_PRIMITIVE_TOPOLOGY_LIST_RESTART_SPEC_VERSION;
    NEED(listed);

    VkPhysicalDevicePrimitiveTopologyListRestartFeaturesEXT restart{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIMITIVE_TOPOLOGY_LIST_RESTART_FEATURES_EXT};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &restart};
    restart.primitiveTopologyPatchListRestart = VK_TRUE;
    p_vkGetPhysicalDeviceFeatures2KHR(physical, &features);
    NEED(restart.primitiveTopologyListRestart == VK_TRUE &&
        restart.primitiveTopologyPatchListRestart == VK_FALSE);

    const float priority = 1;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &restart};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue_info;
    info.enabledExtensionCount = 1;
    info.ppEnabledExtensionNames = &extension;
    NEED(p_vkCreateDevice(physical, &info, nullptr, &device) == VK_SUCCESS);
    load_device_functions();
    create_resources();

    VkPhysicalDeviceProperties properties{};
    p_vkGetPhysicalDeviceProperties(physical, &properties);
    NEED(properties.limits.maxDrawIndexedIndexValue >= UINT16_MAX);
    void *mapped = nullptr;
    // With restart disabled, the marker indexes a copy of vertex zero.
    constexpr size_t vertex_stride = 4 * sizeof(float);
    NEED(p_vkMapMemory(device, vertex_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    auto *vertex_data = static_cast<unsigned char *>(mapped);
    std::memcpy(vertex_data + UINT16_MAX * vertex_stride, vertex_data + at_pair, vertex_stride);
    p_vkUnmapMemory(device, vertex_memory);
    NEED(p_vkMapMemory(device, index_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    // Restart discards the incomplete first triangle and assembles the
    // right-hand triangle from a new group of three indices.
    const uint16_t elements[] = {1, 2, UINT16_MAX, 3, 4, 5};
    std::memcpy(mapped, elements, sizeof(elements));
    p_vkUnmapMemory(device, index_memory);

    VkPipeline control = VK_NULL_HANDLE, enabled = VK_NULL_HANDLE;
    pipeline_state state{};
    NEED(make_pipeline(state, control) == VK_SUCCESS);
    state.primitive_restart = VK_TRUE;
    NEED(make_pipeline(state, enabled) == VK_SUCCESS);
    auto record = [](VkPipeline pipeline, uint32_t n, uint32_t first) {
        return [=] {
            bind(pipeline);
            vertices_at(at_pair);
            p_vkCmdBindIndexBuffer(command, indices, 0, VK_INDEX_TYPE_UINT16);
            p_vkCmdDrawIndexed(command, n, 1, first, 0, 0);
        };
    };
    using framebuffer_pixels = std::array<unsigned char, extent * extent * 4>;
    framebuffer_pixels with_restart{}, without_restart{};
    auto capture = [&](const char *name, uint32_t count, uint32_t first,
                       const std::set<std::string> &coverage, framebuffer_pixels &image) {
        scene_case item{name, record(control, count, first), coverage, {}};
        item.inspect = [&] {
            check_pixels(samples, 6, coverage, full_viewport, false);
            std::memcpy(image.data(), pixels, image.size());
        };
        run_case(item);
    };
    const auto right_only = pair_coverage(false, true);
    capture("restart model", 3, 3, right_only, with_restart);
    capture("no-restart model", 6, 0, pair_coverage(true, true), without_restart);
    CHECK(with_restart != without_restart);

    scene_case restart_case{"triangle-list restart", record(enabled, 6, 0), right_only, {}};
    restart_case.inspect = [&] {
        check_pixels(samples, 6, right_only, full_viewport, false);
        CHECK(std::memcmp(pixels, with_restart.data(), with_restart.size()) == 0);
        CHECK(std::memcmp(pixels, without_restart.data(), without_restart.size()) != 0);
    };
    run_case(restart_case);
    if (!failures) std::puts("PASS VK_EXT_primitive_topology_list_restart pixel readback");

    p_vkDestroyPipeline(device, enabled, nullptr);
    p_vkDestroyPipeline(device, control, nullptr);
    destroy_resources();
    p_vkDestroyDevice(device, nullptr);
    p_vkDestroyInstance(instance, nullptr);
    return raster_finish(failures ? 1 : 0);
}
