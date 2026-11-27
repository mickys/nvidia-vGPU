// SPDX-License-Identifier: MIT
// OSVGPU_RECORDING_FIXTURE: an offline test device on which command recording
// is valid API usage. The released device is transfer-only and reports
// Vulkan 1.0, so render and bind commands cannot be called validly on it. This
// fixture build reports one graphics+compute+transfer family, Vulkan 1.4, the
// extensions below and the features in osvgpu_profile_offered.
// vkCreateDevice accepts only what the queries report, checks extension
// dependencies, and the recorders use only what the device enabled.
//
// It is a mock, not a Vulkan 1.4 implementation: it has no graphics backend,
// offers none of the mandatory features it does not list here, and resolves
// only the commands under test from the extensions it advertises. Never define
// this in a shipped ICD.
#ifdef OSVGPU_RECORDING_FIXTURE
#ifndef OSVGPU_WDDM_FIXTURE
#error "OSVGPU_RECORDING_FIXTURE needs OSVGPU_WDDM_FIXTURE"
#endif

enum : uint32_t {
    OSVGPU_EXT_MAINTENANCE2 = 1u << 0,
    OSVGPU_EXT_MULTIVIEW = 1u << 1,
    OSVGPU_EXT_CREATE_RENDERPASS2 = 1u << 2,
    OSVGPU_EXT_DEPTH_STENCIL_RESOLVE = 1u << 3,
    OSVGPU_EXT_DYNAMIC_RENDERING = 1u << 4,
    OSVGPU_EXT_PUSH_DESCRIPTOR = 1u << 5,
    OSVGPU_EXT_MAINTENANCE5 = 1u << 6,
    OSVGPU_EXT_MAINTENANCE6 = 1u << 7,
    OSVGPU_EXT_EXTENDED_DYNAMIC_STATE = 1u << 8,
};

struct osvgpu_profile_extension {
    const char *name;
    uint32_t spec_version;
    uint32_t bit;
};
static const osvgpu_profile_extension osvgpu_profile_extensions[] = {
    {VK_KHR_MAINTENANCE_2_EXTENSION_NAME, VK_KHR_MAINTENANCE_2_SPEC_VERSION,
        OSVGPU_EXT_MAINTENANCE2},
    {VK_KHR_MULTIVIEW_EXTENSION_NAME, VK_KHR_MULTIVIEW_SPEC_VERSION,
        OSVGPU_EXT_MULTIVIEW},
    {VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME,
        VK_KHR_CREATE_RENDERPASS_2_SPEC_VERSION, OSVGPU_EXT_CREATE_RENDERPASS2},
    {VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME,
        VK_KHR_DEPTH_STENCIL_RESOLVE_SPEC_VERSION, OSVGPU_EXT_DEPTH_STENCIL_RESOLVE},
    {VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME,
        VK_KHR_DYNAMIC_RENDERING_SPEC_VERSION, OSVGPU_EXT_DYNAMIC_RENDERING},
    {VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME, VK_KHR_PUSH_DESCRIPTOR_SPEC_VERSION,
        OSVGPU_EXT_PUSH_DESCRIPTOR},
    {VK_KHR_MAINTENANCE_5_EXTENSION_NAME, VK_KHR_MAINTENANCE_5_SPEC_VERSION,
        OSVGPU_EXT_MAINTENANCE5},
    {VK_KHR_MAINTENANCE_6_EXTENSION_NAME, VK_KHR_MAINTENANCE_6_SPEC_VERSION,
        OSVGPU_EXT_MAINTENANCE6},
    {VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME,
        VK_EXT_EXTENDED_DYNAMIC_STATE_SPEC_VERSION, OSVGPU_EXT_EXTENDED_DYNAMIC_STATE},
};
static constexpr uint32_t osvgpu_profile_extension_count =
    sizeof(osvgpu_profile_extensions) / sizeof(osvgpu_profile_extensions[0]);

static uint32_t osvgpu_profile_extension_bit(const char *name)
{
    for (const auto &extension : osvgpu_profile_extensions)
        if (!std::strcmp(extension.name, name)) return extension.bit;
    return 0;
}

// The extension dependencies of vk.xml. api is the device's API version.
static bool osvgpu_profile_dependencies_met(uint32_t enabled, uint32_t api,
    bool properties2)
{
    const auto has = [enabled](uint32_t bit) { return (enabled & bit) != 0; };
    const bool v11 = api >= VK_API_VERSION_1_1;
    const bool v12 = api >= VK_API_VERSION_1_2;
    const bool v13 = api >= VK_API_VERSION_1_3;
    const bool query = properties2 || v11;
    return (!has(OSVGPU_EXT_MULTIVIEW) || query) &&
        (!has(OSVGPU_EXT_CREATE_RENDERPASS2) || v11 ||
            (has(OSVGPU_EXT_MULTIVIEW) && has(OSVGPU_EXT_MAINTENANCE2))) &&
        (!has(OSVGPU_EXT_DEPTH_STENCIL_RESOLVE) || v12 ||
            has(OSVGPU_EXT_CREATE_RENDERPASS2)) &&
        (!has(OSVGPU_EXT_DYNAMIC_RENDERING) || v12 ||
            (query && has(OSVGPU_EXT_DEPTH_STENCIL_RESOLVE))) &&
        (!has(OSVGPU_EXT_PUSH_DESCRIPTOR) || query) &&
        (!has(OSVGPU_EXT_MAINTENANCE5) || v13 ||
            (v11 && has(OSVGPU_EXT_DYNAMIC_RENDERING))) &&
        (!has(OSVGPU_EXT_MAINTENANCE6) || v11) &&
        (!has(OSVGPU_EXT_EXTENDED_DYNAMIC_STATE) || query);
}

struct osvgpu_profile_features {
    bool dynamic_rendering, maintenance5, maintenance6, push_descriptor,
        extended_dynamic_state;
};
// What the physical device offers. Every other member of these structures, and
// every VkPhysicalDeviceFeatures member, is reported VK_FALSE.
static constexpr osvgpu_profile_features osvgpu_profile_offered{
    true, true, true, true, true};

// The VkBool32 members of a feature structure the fixture negotiates, as byte
// offsets of the first and last one.
struct osvgpu_profile_struct {
    VkStructureType type;
    size_t first, last, size;
};
#define OSVGPU_FEATURES(type, structure, first, last) \
    {type, offsetof(structure, first), offsetof(structure, last), sizeof(structure)}
static const osvgpu_profile_struct osvgpu_profile_structs[] = {
    OSVGPU_FEATURES(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES,
        VkPhysicalDeviceDynamicRenderingFeatures, dynamicRendering, dynamicRendering),
    OSVGPU_FEATURES(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES,
        VkPhysicalDeviceMaintenance5Features, maintenance5, maintenance5),
    OSVGPU_FEATURES(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_6_FEATURES,
        VkPhysicalDeviceMaintenance6Features, maintenance6, maintenance6),
    OSVGPU_FEATURES(
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT,
        VkPhysicalDeviceExtendedDynamicStateFeaturesEXT, extendedDynamicState,
        extendedDynamicState),
    OSVGPU_FEATURES(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        VkPhysicalDeviceVulkan13Features, robustImageAccess, maintenance4),
    OSVGPU_FEATURES(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES,
        VkPhysicalDeviceVulkan14Features, globalPriorityQuery, pushDescriptor),
    // Core 1.1. Nothing in it is offered, but asking for nothing is valid.
    OSVGPU_FEATURES(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES,
        VkPhysicalDeviceShaderDrawParametersFeatures, shaderDrawParameters,
        shaderDrawParameters),
};
#undef OSVGPU_FEATURES

static const osvgpu_profile_struct *osvgpu_profile_feature_struct(VkStructureType type)
{
    for (const auto &item : osvgpu_profile_structs)
        if (item.type == type) return &item;
    return nullptr;
}

// Writes a negotiated structure's booleans from a feature set. The structure's
// sType and pNext are left alone.
static void osvgpu_profile_write_features(void *structure,
    const osvgpu_profile_struct &layout, const osvgpu_profile_features &features)
{
    std::memset(static_cast<uint8_t *>(structure) + layout.first, 0,
        layout.last + sizeof(VkBool32) - layout.first);
    switch (layout.type) {
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES:
        static_cast<VkPhysicalDeviceDynamicRenderingFeatures *>(structure)
            ->dynamicRendering = features.dynamic_rendering;
        break;
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES:
        static_cast<VkPhysicalDeviceMaintenance5Features *>(structure)
            ->maintenance5 = features.maintenance5;
        break;
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_6_FEATURES:
        static_cast<VkPhysicalDeviceMaintenance6Features *>(structure)
            ->maintenance6 = features.maintenance6;
        break;
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT:
        static_cast<VkPhysicalDeviceExtendedDynamicStateFeaturesEXT *>(structure)
            ->extendedDynamicState = features.extended_dynamic_state;
        break;
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES:
        static_cast<VkPhysicalDeviceVulkan13Features *>(structure)
            ->dynamicRendering = features.dynamic_rendering;
        break;
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES: {
        auto *core = static_cast<VkPhysicalDeviceVulkan14Features *>(structure);
        core->maintenance5 = features.maintenance5;
        core->maintenance6 = features.maintenance6;
        core->pushDescriptor = features.push_descriptor;
        break;
    }
    default:
        break;
    }
}

// Checks the features vkCreateDevice asks for against what the queries report
// and against the device's version and extensions, and returns the enabled set.
static VkResult osvgpu_profile_negotiate(const VkDeviceCreateInfo *info, uint32_t api,
    uint32_t extensions, osvgpu_profile_features *enabled)
{
    *enabled = {};
    uint32_t seen = 0; // one bit per osvgpu_profile_structs entry
    bool features2 = false, vulkan13 = false, vulkan14 = false;
    bool dynamic_rendering = false, maintenance = false, push_in_vulkan14 = false;
    for (auto *chain = static_cast<const VkBaseInStructure *>(info->pNext); chain;
         chain = chain->pNext) {
        if (chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) {
            const VkPhysicalDeviceFeatures none{};
            const auto *core = reinterpret_cast<const VkPhysicalDeviceFeatures2 *>(chain);
            if (features2 || info->pEnabledFeatures) return VK_ERROR_INITIALIZATION_FAILED;
            if (std::memcmp(&core->features, &none, sizeof(none)))
                return VK_ERROR_FEATURE_NOT_PRESENT;
            features2 = true;
            continue;
        }
        const osvgpu_profile_struct *layout = osvgpu_profile_feature_struct(chain->sType);
        if (!layout) continue; // the caller has refused other structures
        const uint32_t bit = 1u << (layout - osvgpu_profile_structs);
        if (seen & bit) return VK_ERROR_INITIALIZATION_FAILED;
        seen |= bit;
        // Every requested member must be one the query reports.
        alignas(VkPhysicalDeviceVulkan14Features)
        unsigned char reported[sizeof(VkPhysicalDeviceVulkan14Features) +
            sizeof(VkPhysicalDeviceVulkan13Features)]{};
        osvgpu_profile_write_features(reported, *layout, osvgpu_profile_offered);
        for (size_t at = layout->first; at <= layout->last; at += sizeof(VkBool32)) {
            VkBool32 asked, offered;
            std::memcpy(&asked, reinterpret_cast<const uint8_t *>(chain) + at,
                sizeof(asked));
            std::memcpy(&offered, reported + at, sizeof(offered));
            if (asked != VK_FALSE && (asked != VK_TRUE || offered != VK_TRUE))
                return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        // The structure must come from this version or an enabled extension.
        switch (chain->sType) {
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES: {
            if (api < VK_API_VERSION_1_3 && !(extensions & OSVGPU_EXT_DYNAMIC_RENDERING))
                return VK_ERROR_FEATURE_NOT_PRESENT;
            dynamic_rendering = true;
            enabled->dynamic_rendering = reinterpret_cast<
                const VkPhysicalDeviceDynamicRenderingFeatures *>(chain)->dynamicRendering;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES:
            if (api < VK_API_VERSION_1_4 && !(extensions & OSVGPU_EXT_MAINTENANCE5))
                return VK_ERROR_FEATURE_NOT_PRESENT;
            maintenance = true;
            enabled->maintenance5 = reinterpret_cast<
                const VkPhysicalDeviceMaintenance5Features *>(chain)->maintenance5;
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_6_FEATURES:
            if (api < VK_API_VERSION_1_4 && !(extensions & OSVGPU_EXT_MAINTENANCE6))
                return VK_ERROR_FEATURE_NOT_PRESENT;
            maintenance = true;
            enabled->maintenance6 = reinterpret_cast<
                const VkPhysicalDeviceMaintenance6Features *>(chain)->maintenance6;
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT:
            if (!(extensions & OSVGPU_EXT_EXTENDED_DYNAMIC_STATE))
                return VK_ERROR_FEATURE_NOT_PRESENT;
            enabled->extended_dynamic_state = reinterpret_cast<
                const VkPhysicalDeviceExtendedDynamicStateFeaturesEXT *>(chain)
                    ->extendedDynamicState;
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES:
            if (api < VK_API_VERSION_1_3) return VK_ERROR_FEATURE_NOT_PRESENT;
            vulkan13 = true;
            if (reinterpret_cast<const VkPhysicalDeviceVulkan13Features *>(chain)
                    ->dynamicRendering) enabled->dynamic_rendering = true;
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES: {
            if (api < VK_API_VERSION_1_4) return VK_ERROR_FEATURE_NOT_PRESENT;
            vulkan14 = true;
            const auto *core =
                reinterpret_cast<const VkPhysicalDeviceVulkan14Features *>(chain);
            if (core->maintenance5) enabled->maintenance5 = true;
            if (core->maintenance6) enabled->maintenance6 = true;
            push_in_vulkan14 = core->pushDescriptor;
            enabled->push_descriptor = push_in_vulkan14;
            break;
        }
        default:
            break;
        }
    }
    // A core-version structure excludes the structures it absorbed.
    if ((vulkan13 && dynamic_rendering) || (vulkan14 && maintenance))
        return VK_ERROR_INITIALIZATION_FAILED;
    // VUID-VkDeviceCreateInfo-ppEnabledExtensionNames-10858
    if (vulkan14 && (extensions & OSVGPU_EXT_PUSH_DESCRIPTOR) && !push_in_vulkan14)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    return VK_SUCCESS;
}
#endif
