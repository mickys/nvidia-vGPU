// SPDX-License-Identifier: MIT
static constexpr VkImageUsageFlags optimal_color_usage =
    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
#include "optimal_texel.inc"

static uint32_t optimal_color_storage_format(VkFormat format)
{
    switch (optimal_texel_bytes(format)) {
    case 1: return OSVGPU_ESCAPE_FORMAT_R8_UNORM;
    case 2: return OSVGPU_STORAGE_FORMAT_TEXEL_2;
    case 4: return OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    case 8: return OSVGPU_STORAGE_FORMAT_TEXEL_8;
    case 16: return OSVGPU_STORAGE_FORMAT_TEXEL_16;
    default: return 0;
    }
}

static bool baseline_optimal_color(VkFormat format)
{
    return format == VK_FORMAT_R8_UNORM || format == VK_FORMAT_R8G8B8A8_UNORM;
}

static uint32_t optimal_color_max_extent(VkFormat format)
{
    const uint32_t bytes = optimal_texel_bytes(format);
    return bytes == 16 ? 1024 : bytes == 8 ? 1408 : 2048;
}

static bool physical_optimal_color(VkPhysicalDevice physical, VkFormat format)
{
    return physical_transfer_capabilities(physical, OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_COPY |
        OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128 |
        (baseline_optimal_color(format) ? 0u : OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_FORMATS));
}

static uint32_t transfer_texel_bytes(VkImage image)
{
    return image->optimal_color_layout.count ? image->optimal_color_layout.texel_bytes :
        linear_texel_bytes(image->format);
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
