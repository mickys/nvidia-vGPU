// SPDX-License-Identifier: MIT
// Which recording commands a device or instance resolves. Included by
// osvgpu_vulkan_icd.cpp just before vkGetDeviceProcAddr.
//
// Released builds resolve only the Vulkan 1.0 names: the device reports 1.0 and
// offers none of the extensions that add the other names. Those other entries
// need the push-descriptor recorders and the recording-fixture device.

#if defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_RECORDING_FIXTURE)
#if defined(OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING) && !defined(OSVGPU_RECORDING_FIXTURE)
static constexpr uint32_t OSVGPU_EXT_DYNAMIC_RENDERING = 1u << 4;
#endif
static constexpr uint32_t OSVGPU_EXT_CREATE_RENDERPASS2 = 1u << 2;
#endif

struct osvgpu_recording_command {
    const char *name;
    PFN_vkVoidFunction function;
    uint32_t core_version; // 0 for an extension name
    uint32_t extensions;   // all of these must be enabled for an extension name
};

#define OSVGPU_CORE(name, function, version) \
    {#name, reinterpret_cast<PFN_vkVoidFunction>(function), version, 0}
#define OSVGPU_EXTENSION(name, function, bits) \
    {#name, reinterpret_cast<PFN_vkVoidFunction>(function), 0, bits}
#define OSVGPU_SIGNATURE(name, function) \
    static_assert(std::is_same<decltype(&function), PFN_##name>::value, #name)

OSVGPU_SIGNATURE(vkCmdBindDescriptorSets, cmd_bind_descriptor_sets);
OSVGPU_SIGNATURE(vkCmdBindVertexBuffers, cmd_bind_vertex_buffers);
OSVGPU_SIGNATURE(vkCmdBindIndexBuffer, cmd_bind_index_buffer);
OSVGPU_SIGNATURE(vkCmdBeginRenderPass, cmd_begin_render_pass);
OSVGPU_SIGNATURE(vkCmdNextSubpass, cmd_next_subpass);
OSVGPU_SIGNATURE(vkCmdEndRenderPass, cmd_end_render_pass);
OSVGPU_SIGNATURE(vkCmdPushConstants, cmd_push_constants);
#ifdef OSVGPU_RECORDING_FIXTURE
OSVGPU_SIGNATURE(vkCreateRenderPass2, create_render_pass2);
OSVGPU_SIGNATURE(vkCmdBeginRenderPass2, cmd_begin_render_pass2);
OSVGPU_SIGNATURE(vkCmdNextSubpass2, cmd_next_subpass2);
OSVGPU_SIGNATURE(vkCmdEndRenderPass2, cmd_end_render_pass2);
OSVGPU_SIGNATURE(vkCmdBeginRendering, cmd_begin_rendering);
OSVGPU_SIGNATURE(vkCmdEndRendering, cmd_end_rendering);
OSVGPU_SIGNATURE(vkCmdBindVertexBuffers2, cmd_bind_vertex_buffers2);
OSVGPU_SIGNATURE(vkCmdBindIndexBuffer2, cmd_bind_index_buffer2);
OSVGPU_SIGNATURE(vkCmdBindDescriptorSets2, cmd_bind_descriptor_sets2);
OSVGPU_SIGNATURE(vkCmdPushConstants2, cmd_push_constants2);
OSVGPU_SIGNATURE(vkCmdPushDescriptorSet, cmd_push_descriptor_set);
OSVGPU_SIGNATURE(vkCmdPushDescriptorSet2, cmd_push_descriptor_set2);
OSVGPU_SIGNATURE(vkCmdPushDescriptorSetWithTemplate, cmd_push_descriptor_set_with_template);
OSVGPU_SIGNATURE(vkCmdPushDescriptorSetWithTemplate2, cmd_push_descriptor_set_with_template2);
OSVGPU_SIGNATURE(vkCreateDescriptorUpdateTemplate, create_descriptor_update_template);
OSVGPU_SIGNATURE(vkDestroyDescriptorUpdateTemplate, destroy_descriptor_update_template);
OSVGPU_SIGNATURE(vkUpdateDescriptorSetWithTemplate, update_descriptor_set_with_template);
OSVGPU_SIGNATURE(vkGetDescriptorSetLayoutSupport, get_descriptor_set_layout_support);
#endif

static const osvgpu_recording_command osvgpu_recording_commands[] = {
    OSVGPU_CORE(vkCmdBindDescriptorSets, cmd_bind_descriptor_sets, VK_API_VERSION_1_0),
    OSVGPU_CORE(vkCmdBindVertexBuffers, cmd_bind_vertex_buffers, VK_API_VERSION_1_0),
    OSVGPU_CORE(vkCmdBindIndexBuffer, cmd_bind_index_buffer, VK_API_VERSION_1_0),
    OSVGPU_CORE(vkCmdBeginRenderPass, cmd_begin_render_pass, VK_API_VERSION_1_0),
    OSVGPU_CORE(vkCmdNextSubpass, cmd_next_subpass, VK_API_VERSION_1_0),
    OSVGPU_CORE(vkCmdEndRenderPass, cmd_end_render_pass, VK_API_VERSION_1_0),
    OSVGPU_CORE(vkCmdPushConstants, cmd_push_constants, VK_API_VERSION_1_0),
#if defined(OSVGPU_RECORDING_FIXTURE) || (defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW))
    OSVGPU_EXTENSION(vkCreateRenderPass2KHR, create_render_pass2,
        OSVGPU_EXT_CREATE_RENDERPASS2),
    OSVGPU_EXTENSION(vkCmdBeginRenderPass2KHR, cmd_begin_render_pass2,
        OSVGPU_EXT_CREATE_RENDERPASS2),
    OSVGPU_EXTENSION(vkCmdNextSubpass2KHR, cmd_next_subpass2,
        OSVGPU_EXT_CREATE_RENDERPASS2),
    OSVGPU_EXTENSION(vkCmdEndRenderPass2KHR, cmd_end_render_pass2,
        OSVGPU_EXT_CREATE_RENDERPASS2),
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING) && !defined(OSVGPU_RECORDING_FIXTURE)
    OSVGPU_EXTENSION(vkCmdBeginRenderingKHR, cmd_begin_rendering,
        OSVGPU_EXT_DYNAMIC_RENDERING),
    OSVGPU_EXTENSION(vkCmdEndRenderingKHR, cmd_end_rendering,
        OSVGPU_EXT_DYNAMIC_RENDERING),
#endif
#ifdef OSVGPU_RECORDING_FIXTURE
    OSVGPU_CORE(vkCreateDescriptorUpdateTemplate, create_descriptor_update_template,
        VK_API_VERSION_1_1),
    OSVGPU_CORE(vkDestroyDescriptorUpdateTemplate, destroy_descriptor_update_template,
        VK_API_VERSION_1_1),
    OSVGPU_CORE(vkUpdateDescriptorSetWithTemplate, update_descriptor_set_with_template,
        VK_API_VERSION_1_1),
    OSVGPU_CORE(vkGetDescriptorSetLayoutSupport, get_descriptor_set_layout_support,
        VK_API_VERSION_1_1),
    OSVGPU_CORE(vkCreateRenderPass2, create_render_pass2, VK_API_VERSION_1_2),
    OSVGPU_CORE(vkCmdBeginRenderPass2, cmd_begin_render_pass2, VK_API_VERSION_1_2),
    OSVGPU_CORE(vkCmdNextSubpass2, cmd_next_subpass2, VK_API_VERSION_1_2),
    OSVGPU_CORE(vkCmdEndRenderPass2, cmd_end_render_pass2, VK_API_VERSION_1_2),
    OSVGPU_CORE(vkCmdBeginRendering, cmd_begin_rendering, VK_API_VERSION_1_3),
    OSVGPU_CORE(vkCmdEndRendering, cmd_end_rendering, VK_API_VERSION_1_3),
    OSVGPU_CORE(vkCmdBindVertexBuffers2, cmd_bind_vertex_buffers2, VK_API_VERSION_1_3),
    OSVGPU_CORE(vkCmdBindIndexBuffer2, cmd_bind_index_buffer2, VK_API_VERSION_1_4),
    OSVGPU_CORE(vkCmdBindDescriptorSets2, cmd_bind_descriptor_sets2, VK_API_VERSION_1_4),
    OSVGPU_CORE(vkCmdPushConstants2, cmd_push_constants2, VK_API_VERSION_1_4),
    OSVGPU_CORE(vkCmdPushDescriptorSet, cmd_push_descriptor_set, VK_API_VERSION_1_4),
    OSVGPU_CORE(vkCmdPushDescriptorSet2, cmd_push_descriptor_set2, VK_API_VERSION_1_4),
    OSVGPU_CORE(vkCmdPushDescriptorSetWithTemplate,
        cmd_push_descriptor_set_with_template, VK_API_VERSION_1_4),
    OSVGPU_CORE(vkCmdPushDescriptorSetWithTemplate2,
        cmd_push_descriptor_set_with_template2, VK_API_VERSION_1_4),
    OSVGPU_EXTENSION(vkCmdBeginRenderingKHR, cmd_begin_rendering,
        OSVGPU_EXT_DYNAMIC_RENDERING),
    OSVGPU_EXTENSION(vkCmdEndRenderingKHR, cmd_end_rendering,
        OSVGPU_EXT_DYNAMIC_RENDERING),
    OSVGPU_EXTENSION(vkCmdBindVertexBuffers2EXT, cmd_bind_vertex_buffers2,
        OSVGPU_EXT_EXTENDED_DYNAMIC_STATE),
    OSVGPU_EXTENSION(vkCmdBindIndexBuffer2KHR, cmd_bind_index_buffer2,
        OSVGPU_EXT_MAINTENANCE5),
    OSVGPU_EXTENSION(vkCmdBindDescriptorSets2KHR, cmd_bind_descriptor_sets2,
        OSVGPU_EXT_MAINTENANCE6),
    OSVGPU_EXTENSION(vkCmdPushConstants2KHR, cmd_push_constants2,
        OSVGPU_EXT_MAINTENANCE6),
    OSVGPU_EXTENSION(vkCmdPushDescriptorSetKHR, cmd_push_descriptor_set,
        OSVGPU_EXT_PUSH_DESCRIPTOR),
    OSVGPU_EXTENSION(vkCmdPushDescriptorSet2KHR, cmd_push_descriptor_set2,
        OSVGPU_EXT_PUSH_DESCRIPTOR | OSVGPU_EXT_MAINTENANCE6),
    OSVGPU_EXTENSION(vkCmdPushDescriptorSetWithTemplateKHR,
        cmd_push_descriptor_set_with_template, OSVGPU_EXT_PUSH_DESCRIPTOR),
    OSVGPU_EXTENSION(vkCmdPushDescriptorSetWithTemplate2KHR,
        cmd_push_descriptor_set_with_template2,
        OSVGPU_EXT_PUSH_DESCRIPTOR | OSVGPU_EXT_MAINTENANCE6),
#endif
};
#undef OSVGPU_CORE
#undef OSVGPU_EXTENSION
#undef OSVGPU_SIGNATURE

static const osvgpu_recording_command *find_recording_command(const char *name)
{
    for (const auto &command : osvgpu_recording_commands)
        if (!std::strcmp(command.name, name)) return &command;
    return nullptr;
}

// Returns true when the table decides the name; *out may then be null.
static bool recording_device_proc(VkDevice device, const char *name,
    PFN_vkVoidFunction *out)
{
    const osvgpu_recording_command *command = find_recording_command(name);
    if (!command) return false;
    bool available = command->core_version == VK_API_VERSION_1_0;
#ifdef OSVGPU_RECORDING_FIXTURE
    if (command->core_version)
        available = device->api_version >= command->core_version;
    else
        available = (device->profile_extensions & command->extensions) ==
            command->extensions;
    // The template push also needs descriptor update templates.
    if (available && !command->core_version &&
        !std::strncmp(name, "vkCmdPushDescriptorSetWithTemplate", 34))
        available = device->descriptor_update_template_enabled ||
            device->api_version >= VK_API_VERSION_1_1;
#elif defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW)
    if (command->extensions == OSVGPU_EXT_CREATE_RENDERPASS2)
        available = device->renderpass2_enabled;
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    if (command->extensions == OSVGPU_EXT_DYNAMIC_RENDERING)
        available = device->dynamic_rendering_extension;
#endif
#else
    (void)device;
#endif
    *out = available ? command->function : nullptr;
    return true;
}

static bool recording_instance_proc(VkInstance instance, const char *name,
    PFN_vkVoidFunction *out)
{
    const osvgpu_recording_command *command = find_recording_command(name);
    if (!command) return false;
    bool available = command->core_version == VK_API_VERSION_1_0;
#ifdef OSVGPU_RECORDING_FIXTURE
    // The fixture device offers every extension in the table.
    available = !command->core_version || instance->api_version >= command->core_version;
#elif defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2) && defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && (defined(OSVGPU_WDDM_FIXTURE) || defined(OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY))
    if (command->extensions == OSVGPU_EXT_CREATE_RENDERPASS2
#if defined(OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING) && defined(OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE)
        || command->extensions == OSVGPU_EXT_DYNAMIC_RENDERING
#endif
    ) {
        discovery_lock_guard guard(instance->discovery_lock);
        if (discover_instance_adapters(instance) == VK_SUCCESS)
            for (uint32_t i = 0; i < instance->physical_count; ++i) {
                auto physical = instance->physical_devices[i];
                if (physical->seen_generation == instance->adapter_generation &&
                    (command->extensions == OSVGPU_EXT_CREATE_RENDERPASS2 ?
                        physical_renderpass2_supported(physical) :
#if defined(OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING) && defined(OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE)
                        physical_depth_stencil_resolve_supported(physical)
#else
                        false
#endif
                    ))
                    available = true;
            }
    }
#else
    (void)instance;
#endif
    *out = available ? command->function : nullptr;
    return true;
}
