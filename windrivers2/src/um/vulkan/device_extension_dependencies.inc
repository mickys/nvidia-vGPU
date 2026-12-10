// SPDX-License-Identifier: MIT
// Instance-level dependencies of device extensions, in one place. Included by
// osvgpu_vulkan_icd.cpp after VkInstance_T.
//
// The specification: a device extension that has an instance extension
// dependency which was not enabled by vkCreateInstance is unsupported. It must
// not be returned by vkEnumerateDeviceExtensionProperties for any physical
// device of that instance, so it cannot be enabled and its commands do not
// resolve. vkEnumerateDeviceExtensionProperties, vkCreateDevice and
// vkGetInstanceProcAddr all ask device_extension_dependencies_met().
//
// EVERY device extension this driver can list, whose "depends" in vk.xml names
// an instance extension, MUST HAVE A ROW HERE. This driver takes only Vulkan
// 1.0 instances, so "VK_KHR_get_physical_device_properties2,VK_VERSION_1_1"
// means that the instance extension has to be enabled.
// Extensions without an instance dependency have no row.
struct osvgpu_device_extension_dependency {
    const char *extension;
    bool VkInstance_T::*instance_enabled;
};

static const osvgpu_device_extension_dependency osvgpu_device_extension_dependencies[] = {
    {VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME, &VkInstance_T::external_memory_capabilities_enabled},
    {VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME, &VkInstance_T::external_memory_capabilities_enabled},
    {VK_KHR_EXTERNAL_SEMAPHORE_EXTENSION_NAME, &VkInstance_T::external_semaphore_capabilities_enabled},
    {VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME, &VkInstance_T::external_semaphore_capabilities_enabled},
    {VK_KHR_DEVICE_GROUP_EXTENSION_NAME, &VkInstance_T::device_group_creation_enabled},
    {VK_EXT_PRIVATE_DATA_EXTENSION_NAME, &VkInstance_T::properties2_enabled},
    {VK_EXT_PCI_BUS_INFO_EXTENSION_NAME, &VkInstance_T::properties2_enabled},
    {VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME, &VkInstance_T::properties2_enabled},
    // Listed with graphics (vulkan/synchronization2.inc).
    {VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME, &VkInstance_T::properties2_enabled},
    // Listed with graphics (vulkan/host_query_reset.inc).
    {VK_EXT_HOST_QUERY_RESET_EXTENSION_NAME, &VkInstance_T::properties2_enabled},
    {"VK_EXT_memory_budget", &VkInstance_T::properties2_enabled},
    // vulkan/debug_marker.inc.
    {VK_EXT_DEBUG_MARKER_EXTENSION_NAME, &VkInstance_T::debug_report_enabled},
    {"VK_EXT_calibrated_timestamps", &VkInstance_T::properties2_enabled},
    {"VK_KHR_calibrated_timestamps", &VkInstance_T::properties2_enabled},
    {VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME, &VkInstance_T::properties2_enabled},
    {VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME, &VkInstance_T::properties2_enabled},
    // Listed by fixture builds only.
    {VK_KHR_MAINTENANCE3_EXTENSION_NAME, &VkInstance_T::properties2_enabled},
    {"VK_KHR_timeline_semaphore", &VkInstance_T::properties2_enabled},
    {"VK_EXT_extended_dynamic_state", &VkInstance_T::properties2_enabled},
    {"VK_EXT_extended_dynamic_state2", &VkInstance_T::properties2_enabled},
    {"VK_KHR_pipeline_executable_properties", &VkInstance_T::properties2_enabled},
    {"VK_EXT_pipeline_properties", &VkInstance_T::properties2_enabled},
    {"VK_EXT_pipeline_creation_cache_control", &VkInstance_T::properties2_enabled},
    {"VK_EXT_shader_module_identifier", &VkInstance_T::properties2_enabled},
    // Listed with attachment work (vulkan/fragment_restriction.inc).
    {"VK_EXT_extended_dynamic_state3", &VkInstance_T::properties2_enabled},
    {"VK_EXT_discard_rectangles", &VkInstance_T::properties2_enabled},
    {"VK_EXT_color_write_enable", &VkInstance_T::properties2_enabled},
    // Listed with attachment work (vulkan/draw_extensions.inc).
    // VK_KHR_draw_indirect_count and VK_AMD_draw_indirect_count have no
    // dependency.
    {VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME, &VkInstance_T::properties2_enabled},
    {VK_EXT_GLOBAL_PRIORITY_QUERY_EXTENSION_NAME, &VkInstance_T::properties2_enabled},
    {VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME, &VkInstance_T::properties2_enabled},
    {VK_EXT_DEPTH_CLIP_ENABLE_EXTENSION_NAME, &VkInstance_T::properties2_enabled},
    {VK_EXT_PRIMITIVE_TOPOLOGY_LIST_RESTART_EXTENSION_NAME, &VkInstance_T::properties2_enabled},
    {VK_EXT_INDEX_TYPE_UINT8_EXTENSION_NAME, &VkInstance_T::properties2_enabled},
    {VK_KHR_INDEX_TYPE_UINT8_EXTENSION_NAME, &VkInstance_T::properties2_enabled},
    {"VK_EXT_multi_draw", &VkInstance_T::properties2_enabled},
    {"VK_EXT_conditional_rendering", &VkInstance_T::properties2_enabled},
};

static bool device_extension_dependencies_met(const VkInstance_T *instance, const char *name)
{
    for (const auto &row : osvgpu_device_extension_dependencies)
        if (!std::strcmp(name, row.extension)) return instance->*row.instance_enabled;
    return true;
}
