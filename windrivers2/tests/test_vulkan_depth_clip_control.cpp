// SPDX-License-Identifier: MIT
// Run with the installed Vulkan ICD and vertex.spv and fragment.spv beside the runner.
#define OSVGPU_OUTPUT_STATE_TEST
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#include "test_vulkan_raster_state.cpp"
#include "vulkan_draw_packet_limits.inc"

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    vulkan_probe::Arguments args;
    if (!vulkan_probe::parse(argc, argv, {1}, args))
        return vulkan_probe::finish("arguments", 2);
    create_instance(args.positional[0], nullptr);
    check_limits();

    const char *extension = VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME;
    uint32_t count = 0;
    NEED(p_vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> extensions(count);
    NEED(p_vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, extensions.data()) == VK_SUCCESS);
    bool listed = false;
    for (const auto &entry : extensions)
        listed |= !std::strcmp(extension, entry.extensionName) &&
            entry.specVersion >= VK_EXT_DEPTH_CLIP_CONTROL_SPEC_VERSION;
    NEED(listed);

    VkPhysicalDeviceDepthClipControlFeaturesEXT clip{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &clip};
    p_vkGetPhysicalDeviceFeatures2KHR(physical, &features);
    NEED(clip.depthClipControl == VK_TRUE);

    const float priority = 1;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &clip};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue_info;
    info.enabledExtensionCount = 1;
    info.ppEnabledExtensionNames = &extension;
    NEED(p_vkCreateDevice(physical, &info, nullptr, &device) == VK_SUCCESS);
    load_device_functions();
    create_resources();

    const auto set_right_depth = [](float z) {
        void *mapped = nullptr;
        NEED(p_vkMapMemory(device, vertex_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
        auto *xyzw = static_cast<float *>(mapped) + at_pair / sizeof(float);
        for (unsigned vertex_index = 3; vertex_index < 6; ++vertex_index)
            xyzw[vertex_index * 4 + 2] = z;
        p_vkUnmapMemory(device, vertex_memory);
    };
    set_right_depth(-0.5f);

    VkPipelineViewportDepthClipControlCreateInfoEXT clipping{
        VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT};
    pipeline_state state{};
    state.viewport_next = &clipping;
    VkPipeline zero_to_one = VK_NULL_HANDLE, negative_one_to_one = VK_NULL_HANDLE;
    NEED(make_pipeline(state, zero_to_one) == VK_SUCCESS);
    clipping.negativeOneToOne = VK_TRUE;
    NEED(make_pipeline(state, negative_one_to_one) == VK_SUCCESS);
    const auto record = [](VkPipeline pipeline) {
        return [=] {
            bind(pipeline);
            vertices_at(at_pair);
            draw(6);
        };
    };
    const auto left_only = pair_coverage(true, false);
    run_case({"zero-to-one clips z=-0.5", record(zero_to_one), left_only, {}});
    run_case({"negative-one-to-one admits z=-0.5", record(negative_one_to_one),
        pair_coverage(true, true), {}, full_viewport, full_scissor, false, nullptr, 0, check_unclipped_right_triangle});
    set_right_depth(-1.5f);
    run_case({"negative-one-to-one clips z=-1.5", record(negative_one_to_one), left_only, {}});
    if (!failures) std::puts("PASS VK_EXT_depth_clip_control pixel readback");

    p_vkDestroyPipeline(device, negative_one_to_one, nullptr);
    p_vkDestroyPipeline(device, zero_to_one, nullptr);
    destroy_resources();
    p_vkDestroyDevice(device, nullptr);
    p_vkDestroyInstance(instance, nullptr);
    return raster_finish(failures ? 1 : 0);
}
