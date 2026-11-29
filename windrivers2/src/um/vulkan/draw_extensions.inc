// SPDX-License-Identifier: MIT
// Capability reporting, feature negotiation and synchronization scopes for the
// draw commands of vulkan/draw_indirect.inc. Included by osvgpu_vulkan_icd.cpp
// after physical_graphics_enabled.
//
// All of them need the miniport profile with indexed draws and ordered
// attachment work. They add no GPU packet: the ICD submits one packet per draw
// and waits for it, so it reads indirect parameters, draw counts and the
// conditional rendering predicate when the command that uses them executes.

static constexpr uint32_t osvgpu_draw_ext_indirect_count = 1u;
static constexpr uint32_t osvgpu_draw_ext_multi_draw = 2u;
static constexpr uint32_t osvgpu_draw_ext_conditional = 4u;
static constexpr uint32_t osvgpu_draw_ext_indirect_count_amd = 8u;
static constexpr uint32_t osvgpu_draw_ext_shader_parameters = 16u;

static constexpr uint32_t osvgpu_max_draw_indirect_count = 65535;
static constexpr uint32_t osvgpu_max_multi_draw_count = 2048;

// Device features, as vkCreateDevice enabled them (VkDevice_T::draw_features).
// The recorders require the feature each use needs.
static constexpr uint32_t osvgpu_draw_feature_multi_draw_indirect = 1u;
static constexpr uint32_t osvgpu_draw_feature_multi_draw = 2u;
static constexpr uint32_t osvgpu_draw_feature_conditional = 4u;
static constexpr uint32_t osvgpu_draw_feature_shader_parameters = 8u;

// VkCommandBuffer_T::conditional while recording.
enum : uint8_t {
    osvgpu_conditional_inactive,
    osvgpu_conditional_outside_pass,
    osvgpu_conditional_in_pass,
};

// The two EXT extensions also have an instance dependency:
// vulkan/device_extension_dependencies.inc has their rows, and the listing,
// vkCreateDevice and the instance lookup all ask it.
struct osvgpu_draw_extension {
    const char *name;
    uint32_t spec_version, bit;
};

static constexpr osvgpu_draw_extension osvgpu_draw_extension_table[] = {
    {VK_KHR_SHADER_DRAW_PARAMETERS_EXTENSION_NAME, VK_KHR_SHADER_DRAW_PARAMETERS_SPEC_VERSION,
        osvgpu_draw_ext_shader_parameters},
    {VK_KHR_DRAW_INDIRECT_COUNT_EXTENSION_NAME, VK_KHR_DRAW_INDIRECT_COUNT_SPEC_VERSION,
        osvgpu_draw_ext_indirect_count},
    {VK_EXT_MULTI_DRAW_EXTENSION_NAME, VK_EXT_MULTI_DRAW_SPEC_VERSION,
        osvgpu_draw_ext_multi_draw},
    {VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME, VK_EXT_CONDITIONAL_RENDERING_SPEC_VERSION,
        osvgpu_draw_ext_conditional},
    // Its two commands are aliases of the KHR ones: same recorders, own gate.
    {VK_AMD_DRAW_INDIRECT_COUNT_EXTENSION_NAME, VK_AMD_DRAW_INDIRECT_COUNT_SPEC_VERSION,
        osvgpu_draw_ext_indirect_count_amd},
};
static constexpr uint32_t osvgpu_draw_extension_total =
    static_cast<uint32_t>(sizeof(osvgpu_draw_extension_table) /
        sizeof(osvgpu_draw_extension_table[0]));

static bool osvgpu_draw_capable(VkPhysicalDevice physical)
{
    return physical_graphics_enabled(physical, true, true, true);
}
static_assert(osvgpu_max_draw_indirect_count == 65535,
    "get_properties reports the limit before this file is included");

static const osvgpu_draw_extension *osvgpu_find_draw_extension(const char *name)
{
    for (const auto &extension : osvgpu_draw_extension_table)
        if (!std::strcmp(name, extension.name)) return &extension;
    return nullptr;
}

// The only core 1.0 feature of this profile: indirect draws with drawCount > 1.
static void osvgpu_draw_features(VkPhysicalDevice physical, VkPhysicalDeviceFeatures *out)
{
    if (osvgpu_draw_capable(physical)) out->multiDrawIndirect = VK_TRUE;
}

// Reads core features a vkCreateDevice asks for, through pEnabledFeatures or
// VkPhysicalDeviceFeatures2: false if one is not offered. The offered one is
// added to "requested".
static bool osvgpu_read_core_features(VkPhysicalDevice physical,
    const VkPhysicalDeviceFeatures &wanted, uint32_t &requested)
{
    VkPhysicalDeviceFeatures supported{};
    osvgpu_draw_features(physical, &supported);
    // VkPhysicalDeviceFeatures is an array of VkBool32 members.
    constexpr size_t count = sizeof(VkPhysicalDeviceFeatures) / sizeof(VkBool32);
    VkBool32 request[count], offered[count];
    std::memcpy(request, &wanted, sizeof(request));
    std::memcpy(offered, &supported, sizeof(offered));
    for (size_t i = 0; i < count; ++i)
        if (request[i] && (request[i] != VK_TRUE || !offered[i])) return false;
    if (wanted.multiDrawIndirect) requested |= osvgpu_draw_feature_multi_draw_indirect;
    return true;
}

// Feature structures of the two extensions that have one. Returns false for a
// structure this function does not handle.
static bool osvgpu_draw_feature_query(VkPhysicalDevice physical, VkBaseOutStructure *chain)
{
    if (chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES) {
        auto *out = reinterpret_cast<VkPhysicalDeviceShaderDrawParametersFeatures *>(chain);
        out->shaderDrawParameters = physical_shader_draw_parameters(physical);
        return true;
    }
    if (chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT) {
        auto *out = reinterpret_cast<VkPhysicalDeviceConditionalRenderingFeaturesEXT *>(chain);
        out->conditionalRendering = osvgpu_draw_capable(physical);
        out->inheritedConditionalRendering = VK_FALSE;
        return true;
    }
    if (chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_FEATURES_EXT) {
        auto *out = reinterpret_cast<VkPhysicalDeviceMultiDrawFeaturesEXT *>(chain);
        out->multiDraw = osvgpu_draw_capable(physical);
        return true;
    }
    return false;
}

static bool osvgpu_draw_property_query(VkPhysicalDevice physical, VkBaseOutStructure *chain)
{
    if (chain->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_PROPERTIES_EXT) return false;
    auto *out = reinterpret_cast<VkPhysicalDeviceMultiDrawPropertiesEXT *>(chain);
    out->maxMultiDrawCount = osvgpu_draw_capable(physical) ? osvgpu_max_multi_draw_count : 0;
    return true;
}

static bool osvgpu_is_draw_feature_struct(VkStructureType type)
{
    return type == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT ||
        type == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_FEATURES_EXT ||
        type == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES;
}

// Reads one of the two feature structures of a vkCreateDevice chain: false for
// inheritedConditionalRendering, which is not offered. Declaring it VK_FALSE
// is valid.
static bool osvgpu_read_draw_features(const VkBaseInStructure &node, uint32_t &requested)
{
    if (node.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES) {
        const auto wanted = reinterpret_cast<const VkPhysicalDeviceShaderDrawParametersFeatures &>(
            node).shaderDrawParameters;
        if (wanted == VK_TRUE) requested |= osvgpu_draw_feature_shader_parameters;
        return wanted == VK_FALSE || wanted == VK_TRUE;
    }
    if (node.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT) {
        const auto &in = reinterpret_cast<
            const VkPhysicalDeviceConditionalRenderingFeaturesEXT &>(node);
        if (in.inheritedConditionalRendering != VK_FALSE) return false;
        if (in.conditionalRendering) requested |= osvgpu_draw_feature_conditional;
    } else if (reinterpret_cast<const VkPhysicalDeviceMultiDrawFeaturesEXT &>(node).multiDraw) {
        requested |= osvgpu_draw_feature_multi_draw;
    }
    return true;
}

// Each of the two features needs its extension.
static bool osvgpu_draw_feature_request_valid(uint32_t requested, uint32_t extensions)
{
    return (!(requested & osvgpu_draw_feature_conditional) ||
            (extensions & osvgpu_draw_ext_conditional)) &&
        (!(requested & osvgpu_draw_feature_multi_draw) ||
            (extensions & osvgpu_draw_ext_multi_draw));
}

static void osvgpu_fill_draw_features(VkPhysicalDevice physical, void *chain)
{
    const bool draw_capable = osvgpu_draw_capable(physical);
    for (auto *item = static_cast<VkBaseOutStructure *>(chain); item; item = item->pNext)
        if (draw_capable || item->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES)
            osvgpu_draw_feature_query(physical, item);
}

#ifdef _WIN32
static bool osvgpu_draw_device(VkDevice device)
{
    return device && device->transfer && device->transfer->backend.spirv_render_pass &&
        device->transfer->backend.spirv_attachment_work;
}

static VkBufferUsageFlags osvgpu_draw_buffer_usage(VkDevice device)
{
    if (!osvgpu_draw_device(device)) return 0;
    return VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
        ((device->draw_extensions & osvgpu_draw_ext_conditional) ?
            VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT : 0);
}

// ---- Synchronization -------------------------------------------------------
// From the <sync> section of vk.xml: DRAW_INDIRECT and CONDITIONAL_RENDERING
// are stages of graphics and compute queues, ALL_GRAPHICS contains both,
// INDIRECT_COMMAND_READ belongs to DRAW_INDIRECT and
// CONDITIONAL_RENDERING_READ to CONDITIONAL_RENDERING. CONDITIONAL_RENDERING
// may be named only with the conditionalRendering feature
// (VUID-VkSubmitInfo-pWaitDstStageMask-04092 and its barrier and event twins).
//
// These add to what a device with this draw profile accepts at semaphore waits,
// events and pipeline barriers. On any other device they add nothing, and the
// validators of the transfer and compute profiles answer as before.
static VkPipelineStageFlags osvgpu_draw_sync_stages(VkDevice device)
{
    if (!osvgpu_draw_device(device)) return 0;
    return VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT |
        ((device->draw_features & osvgpu_draw_feature_conditional) ?
            VK_PIPELINE_STAGE_CONDITIONAL_RENDERING_BIT_EXT : 0);
}

// Removes the draw accesses of this profile from "access". False if one of them
// is named with a stage mask that does not have it.
static bool osvgpu_take_draw_access(VkDevice device, VkAccessFlags &access,
    VkPipelineStageFlags stages)
{
    const VkPipelineStageFlags aggregate = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT |
        VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT;
    const VkPipelineStageFlags added = osvgpu_draw_sync_stages(device);
    if (!added) return true;
    if ((access & VK_ACCESS_CONDITIONAL_RENDERING_READ_BIT_EXT) &&
        (added & VK_PIPELINE_STAGE_CONDITIONAL_RENDERING_BIT_EXT)) {
        if (!(stages & (VK_PIPELINE_STAGE_CONDITIONAL_RENDERING_BIT_EXT | aggregate)))
            return false;
        access &= ~static_cast<VkAccessFlags>(VK_ACCESS_CONDITIONAL_RENDERING_READ_BIT_EXT);
    }
    if (access & VK_ACCESS_INDIRECT_COMMAND_READ_BIT) {
        if (!(stages & (VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | aggregate))) return false;
        access &= ~static_cast<VkAccessFlags>(VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
    }
    return true;
}
#endif
