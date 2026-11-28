// SPDX-License-Identifier: MIT
// The EXT and KHR names expose the same index type and feature structure.
static constexpr osvgpu_draw_extension index_type_uint8_extensions[] = {
    {VK_EXT_INDEX_TYPE_UINT8_EXTENSION_NAME, VK_EXT_INDEX_TYPE_UINT8_SPEC_VERSION, 1u},
    {VK_KHR_INDEX_TYPE_UINT8_EXTENSION_NAME, VK_KHR_INDEX_TYPE_UINT8_SPEC_VERSION, 2u},
};

static uint32_t index_type_uint8_extension_bit(const char *name)
{
    for (const auto &extension : index_type_uint8_extensions)
        if (!std::strcmp(name, extension.name)) return extension.bit;
    return 0;
}

static bool physical_index_type_uint8(VkPhysicalDevice physical)
{
    return (physical_shader_queue_flags(physical, true, true, true, true, true, true,
        false, false, nullptr, OSVGPU_UMD_FEATURE2_SPIRV_UINT8_INDEX) & VK_QUEUE_GRAPHICS_BIT) != 0;
}

static uint32_t index_element_bytes(VkDevice device, VkIndexType type)
{
    switch (type) {
    case VK_INDEX_TYPE_UINT16: return 2;
    case VK_INDEX_TYPE_UINT32: return 4;
    case VK_INDEX_TYPE_UINT8_KHR: return device->index_type_uint8_enabled ? 1 : 0;
    default: return 0;
    }
}
