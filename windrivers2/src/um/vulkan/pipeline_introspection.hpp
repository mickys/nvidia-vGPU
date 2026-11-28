// SPDX-License-Identifier: MIT
// State for pipeline introspection (VK_KHR_pipeline_executable_properties,
// VK_EXT_pipeline_properties, VK_EXT_shader_module_identifier) and
// VK_EXT_pipeline_creation_cache_control, which the identifier extension needs.
// All four are offered only when the adapter reports the graphics capability and
// the instance enabled VK_KHR_get_physical_device_properties2, which they need.
// They cover graphics pipelines and, on an adapter that also has the compute
// capability, compute pipelines.
#pragma once

// One compiled stage. `code` is a copy of the machine code without the program
// header, kept only for pipelines created with
// VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR.
struct osvgpu_pipeline_executable {
    uint32_t gprs, code_bytes, local_bytes;
    void *code;
};

// Part of VkPipeline_T. Written before the pipeline is published and constant
// afterwards.
struct osvgpu_pipeline_introspection {
    VkPipelineCreateFlags flags;
    // 2: vertex then fragment. 1: compute. 0: not recorded.
    uint32_t executable_count;
    uint8_t identifier[VK_UUID_SIZE];
    osvgpu_pipeline_executable executables[2];
};

struct osvgpu_introspection_device {
    bool executable_extension, properties_extension, identifier_extension,
        cache_control_extension;
    bool executable_feature, properties_feature, identifier_feature,
        cache_control_feature;
};

static inline void osvgpu_release_pipeline_introspection(
    osvgpu_pipeline_introspection &info, const VkAllocationCallbacks &allocator)
{
    for (auto &executable : info.executables) {
        if (!executable.code) continue;
        if (allocator.pfnFree) allocator.pfnFree(allocator.pUserData, executable.code);
        else std::free(executable.code);
        executable.code = nullptr;
    }
}

// Pipeline creation flags. The three core 1.0 flags are hints or describe
// derivation, which this compiler does not use.
static inline bool osvgpu_pipeline_flags_supported(
    const osvgpu_introspection_device &enabled, VkPipelineCreateFlags flags)
{
    VkPipelineCreateFlags allowed = VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT |
        VK_PIPELINE_CREATE_ALLOW_DERIVATIVES_BIT | VK_PIPELINE_CREATE_DERIVATIVE_BIT;
    if (enabled.executable_extension)
        allowed |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR |
            VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR;
    if (enabled.cache_control_feature)
        allowed |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT |
            VK_PIPELINE_CREATE_EARLY_RETURN_ON_FAILURE_BIT;
    return !(flags & ~allowed);
}

// This driver compiles every pipeline it creates, so a request that forbids
// compiling can only be answered with VK_PIPELINE_COMPILE_REQUIRED.
static inline bool osvgpu_pipeline_compile_forbidden(
    const osvgpu_introspection_device &enabled, VkPipelineCreateFlags flags)
{
    return enabled.cache_control_feature &&
        (flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT);
}

static inline bool osvgpu_pipeline_early_return(
    const osvgpu_introspection_device &enabled, VkPipelineCreateFlags flags)
{
    return enabled.cache_control_feature &&
        (flags & VK_PIPELINE_CREATE_EARLY_RETURN_ON_FAILURE_BIT);
}

static constexpr uint32_t osvgpu_introspection_extension_count = 4;

// Appends the introspection extensions to the base list when `offered` is true.
// Keeps the two-call idiom over the combined list.
static inline VkResult osvgpu_enumerate_with_introspection(
    PFN_vkEnumerateDeviceExtensionProperties base, bool offered,
    VkPhysicalDevice physical, const char *layer, uint32_t *count,
    VkExtensionProperties *out)
{
    if (!offered) return base(physical, layer, count, out);
    const VkExtensionProperties extra[osvgpu_introspection_extension_count] = {
        {VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME,
            VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_SPEC_VERSION},
        {VK_EXT_PIPELINE_PROPERTIES_EXTENSION_NAME,
            VK_EXT_PIPELINE_PROPERTIES_SPEC_VERSION},
        {VK_EXT_SHADER_MODULE_IDENTIFIER_EXTENSION_NAME,
            VK_EXT_SHADER_MODULE_IDENTIFIER_SPEC_VERSION},
        {VK_EXT_PIPELINE_CREATION_CACHE_CONTROL_EXTENSION_NAME,
            VK_EXT_PIPELINE_CREATION_CACHE_CONTROL_SPEC_VERSION},
    };
    uint32_t base_count = 0;
    VkResult result = base(physical, layer, &base_count, nullptr);
    if (result != VK_SUCCESS) return result;
    const uint32_t total = base_count + osvgpu_introspection_extension_count;
    if (!out) {
        *count = total;
        return VK_SUCCESS;
    }
    const uint32_t capacity = *count;
    uint32_t written = capacity < base_count ? capacity : base_count;
    result = base(physical, layer, &written, out);
    if (result != VK_SUCCESS && result != VK_INCOMPLETE) return result;
    for (uint32_t i = 0; i < osvgpu_introspection_extension_count && written < capacity; ++i)
        out[written++] = extra[i];
    *count = written;
    return written == total ? VK_SUCCESS : VK_INCOMPLETE;
}
