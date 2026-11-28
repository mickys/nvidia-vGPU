// SPDX-License-Identifier: MIT
static constexpr VkImageUsageFlags optimal_color_usage =
    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
static constexpr uint32_t optimal_color_max_extent = 2048;

static uint32_t optimal_color_storage_format(VkFormat format)
{
    switch (format) {
    case VK_FORMAT_R8_UNORM: return OSVGPU_ESCAPE_FORMAT_R8_UNORM;
    case VK_FORMAT_R8G8B8A8_UNORM: return OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    default: return 0;
    }
}

static bool physical_optimal_color(VkPhysicalDevice physical)
{
    return physical_transfer_capabilities(physical, OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_COPY |
        OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128);
}

static bool color_row_span(VkImage image, uint32_t x, uint32_t y, uint32_t texel,
    VkDeviceSize &offset, uint32_t &width)
{
    if (!image || !image->optimal_color_layout.count) return true;
    uint32_t tiled_offset = 0;
    if (osvgpu_mip_texel_offset(&image->optimal_color_layout, 0, x, y, &tiled_offset))
        return false;
    offset = tiled_offset;
    const uint32_t sector_width = 16 / texel;
    const uint32_t span = sector_width - x % sector_width;
    if (span < width) width = span;
    return true;
}

static bool storage_ranges_overlap(VkBuffer a, VkBuffer b)
{
    return a->memory_offset < b->memory_offset + b->size &&
        b->memory_offset < a->memory_offset + a->size;
}
