// SPDX-License-Identifier: MIT
static constexpr VkImageUsageFlags optimal_color_usage =
    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
#include "optimal_texel.inc"

static constexpr uint32_t optimal_2d_mip_levels = 12;
static constexpr uint32_t optimal_cube_mip_levels = 10;
static constexpr uint32_t optimal_volume_mip_levels = 8;

static bool physical_storage_images(VkPhysicalDevice physical)
{
    return test_compute_queue && physical_transfer_capabilities(physical,
        OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE | OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_COPY |
        OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128 | OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_FORMATS,
        OSVGPU_UMD_FEATURE3_COMPUTE_STORAGE_IMAGE);
}

static bool physical_storage_image_atomics(VkPhysicalDevice physical)
{
    return test_compute_queue && physical_transfer_capabilities(physical,
        OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE | OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_COPY |
        OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128 | OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_FORMATS,
        OSVGPU_UMD_FEATURE3_COMPUTE_IMAGE_ATOMICS);
}

static bool storage_atomic_format(VkFormat format)
{
    return format == VK_FORMAT_R32_UINT || format == VK_FORMAT_R32_SINT;
}

static unsigned storage_image_format(VkFormat format)
{
    switch (format) {
    case VK_FORMAT_R32G32B32A32_SFLOAT: return 1;
    case VK_FORMAT_R16G16B16A16_SFLOAT: return 2;
    case VK_FORMAT_R32_SFLOAT: return 3;
    case VK_FORMAT_R8G8B8A8_UNORM: return 4;
    case VK_FORMAT_R8G8B8A8_SNORM: return 5;
    case VK_FORMAT_R32G32_SFLOAT: return 6;
    case VK_FORMAT_R32G32B32A32_SINT: return 21;
    case VK_FORMAT_R16G16B16A16_SINT: return 22;
    case VK_FORMAT_R8G8B8A8_SINT: return 23;
    case VK_FORMAT_R32_SINT: return 24;
    case VK_FORMAT_R32G32_SINT: return 25;
    case VK_FORMAT_R32G32B32A32_UINT: return 30;
    case VK_FORMAT_R16G16B16A16_UINT: return 31;
    case VK_FORMAT_R8G8B8A8_UINT: return 32;
    case VK_FORMAT_R32_UINT: return 33;
    case VK_FORMAT_R32G32_UINT: return 35;
    default: return 0;
    }
}

static uint32_t optimal_color_storage_format(VkFormat format)
{
    if (format == VK_FORMAT_B8G8R8A8_UNORM)
        return OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    switch (optimal_texel_bytes(format)) {
    case 1: return OSVGPU_ESCAPE_FORMAT_R8_UNORM;
    case 2: return OSVGPU_STORAGE_FORMAT_TEXEL_2;
    case 4: return OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    case 8: return OSVGPU_STORAGE_FORMAT_TEXEL_8;
    case 16: return OSVGPU_STORAGE_FORMAT_TEXEL_16;
    default: return 0;
    }
}

// The typed allocation format selects the C997 target and byte order.
static uint32_t optimal_rgba8_target_format(VkFormat format)
{
    switch (format) {
    case VK_FORMAT_A8B8G8R8_UNORM_PACK32:
    case VK_FORMAT_R8G8B8A8_UNORM: return OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_A8B8G8R8_SRGB_PACK32:
    case VK_FORMAT_R8G8B8A8_SRGB: return OSVGPU_DXGI_FORMAT_RGBA8_SRGB;
    case VK_FORMAT_B8G8R8A8_UNORM: return OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    case VK_FORMAT_B8G8R8A8_SRGB: return OSVGPU_DXGI_FORMAT_BGRA8_SRGB;
    default: return 0;
    }
}

static uint32_t optimal_color_target_format(VkFormat format)
{
    switch (format) {
    case VK_FORMAT_R16_SFLOAT: return 54;
    case VK_FORMAT_R16_UINT: return 57;
    case VK_FORMAT_R16_SINT: return 59;
    case VK_FORMAT_R16G16_SFLOAT: return 34;
    case VK_FORMAT_R16G16_UINT: return 36;
    case VK_FORMAT_R16G16_SINT: return 38;
    case VK_FORMAT_R16G16B16A16_SFLOAT: return OSVGPU_DXGI_FORMAT_RGBA16_FLOAT;
    case VK_FORMAT_R16G16B16A16_UINT: return 12;
    case VK_FORMAT_R16G16B16A16_SINT: return 14;
    case VK_FORMAT_R32_SFLOAT: return OSVGPU_STORAGE_FORMAT_R32_FLOAT_TARGET;
    case VK_FORMAT_R32_UINT: return OSVGPU_STORAGE_FORMAT_R32_UINT_TARGET;
    case VK_FORMAT_R32_SINT: return OSVGPU_STORAGE_FORMAT_R32_SINT_TARGET;
    case VK_FORMAT_R32G32_SFLOAT: return OSVGPU_STORAGE_FORMAT_RG32_FLOAT_TARGET;
    case VK_FORMAT_R32G32_UINT: return OSVGPU_STORAGE_FORMAT_RG32_UINT_TARGET;
    case VK_FORMAT_R32G32_SINT: return OSVGPU_STORAGE_FORMAT_RG32_SINT_TARGET;
    case VK_FORMAT_R32G32B32A32_SFLOAT: return OSVGPU_STORAGE_FORMAT_RGBA32_FLOAT_TARGET;
    case VK_FORMAT_R32G32B32A32_UINT: return OSVGPU_STORAGE_FORMAT_RGBA32_UINT_TARGET;
    case VK_FORMAT_R32G32B32A32_SINT: return OSVGPU_STORAGE_FORMAT_RGBA32_SINT_TARGET;
    case VK_FORMAT_R5G6B5_UNORM_PACK16: return OSVGPU_STORAGE_FORMAT_RGB565_UNORM_TARGET;
    case VK_FORMAT_A1R5G5B5_UNORM_PACK16: return OSVGPU_STORAGE_FORMAT_A1RGB555_UNORM_TARGET;
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return OSVGPU_STORAGE_FORMAT_RGB10A2_UNORM_TARGET;
    case VK_FORMAT_A2B10G10R10_UINT_PACK32: return OSVGPU_STORAGE_FORMAT_RGB10A2_UINT_TARGET;
    case VK_FORMAT_R8_UNORM: return OSVGPU_STORAGE_FORMAT_R8_UNORM_TARGET;
    case VK_FORMAT_R8_UINT: return OSVGPU_STORAGE_FORMAT_R8_UINT_TARGET;
    case VK_FORMAT_R8_SINT: return OSVGPU_STORAGE_FORMAT_R8_SINT_TARGET;
    case VK_FORMAT_R8G8_UNORM: return OSVGPU_STORAGE_FORMAT_RG8_UNORM_TARGET;
    case VK_FORMAT_R8G8_UINT: return OSVGPU_STORAGE_FORMAT_RG8_UINT_TARGET;
    case VK_FORMAT_R8G8_SINT: return OSVGPU_STORAGE_FORMAT_RG8_SINT_TARGET;
    case VK_FORMAT_R8G8B8A8_UINT:
    case VK_FORMAT_A8B8G8R8_UINT_PACK32: return OSVGPU_STORAGE_FORMAT_RGBA8_UINT_TARGET;
    case VK_FORMAT_R8G8B8A8_SINT:
    case VK_FORMAT_A8B8G8R8_SINT_PACK32: return OSVGPU_STORAGE_FORMAT_RGBA8_SINT_TARGET;
    default: return optimal_rgba8_target_format(format);
    }
}

static uint32_t optimal_color_target_capability(VkFormat format)
{
    const uint32_t storage = optimal_color_target_format(format);
    if (!storage) return 0;
    if (osvgpu_color_target_packed(storage).method) return OSVGPU_UMD_FEATURE3_OPTIMAL_PACKED_TARGET;
    if (osvgpu_color_target_32bit(storage).method) return OSVGPU_UMD_FEATURE3_OPTIMAL_32BIT_TARGET;
    return osvgpu_color_target_16bit(storage).method ? OSVGPU_UMD_FEATURE3_OPTIMAL_16BIT_TARGET :
        OSVGPU_UMD_FEATURE3_OPTIMAL_RGBA8_TARGET;
}

static bool physical_optimal_color_target(VkPhysicalDevice physical, VkFormat format)
{
    const uint32_t capability = optimal_color_target_capability(format);
    return capability &&
        physical_transfer_capabilities(physical, OSVGPU_UMD_FEATURE2_SPIRV_OUTPUT_STATE, capability);
}

static bool device_optimal_color_target(const osvgpu_wddm_probe_state &backend, VkFormat format)
{
    return (backend.optimal_color_target_bits & optimal_color_target_capability(format)) != 0;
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

static uint32_t expanded_sample_selector(VkFormat format)
{
    const auto selector = OSVGPU_SPIRV_TYPED_SAMPLE_BASE + static_cast<uint32_t>(format);
    return osvgpu_spirv_expanded_sample_format(selector).texel_bytes ? selector : 0;
}

static uint32_t float_sample_selector(VkFormat format)
{
    const auto selector = OSVGPU_SPIRV_TYPED_SAMPLE_BASE + static_cast<uint32_t>(format);
    return osvgpu_spirv_float_sample_format(selector).texel_bytes ? selector : 0;
}

static uint32_t integer_sample_selector(VkFormat format)
{
    const auto selector = OSVGPU_SPIRV_TYPED_SAMPLE_BASE + static_cast<uint32_t>(format);
    return osvgpu_spirv_integer_sample_format(selector).texel_bytes ? selector : 0;
}

static uint32_t packed_float_sample_selector(VkFormat format)
{
    const auto selector = OSVGPU_SPIRV_TYPED_SAMPLE_BASE + static_cast<uint32_t>(format);
    return osvgpu_spirv_packed_float_sample_format(selector).texel_bytes ? selector : 0;
}

static uint32_t typed_sample_selector(VkDevice device, VkFormat format)
{
    if (!device->transfer) return 0;
    if (device->transfer->backend.packed_float_sampled && packed_float_sample_selector(format))
        return packed_float_sample_selector(format);
    if (device->transfer->backend.integer_sampled && integer_sample_selector(format))
        return integer_sample_selector(format);
    if (device->transfer->backend.float_sampled && float_sample_selector(format))
        return float_sample_selector(format);
    return device->transfer->backend.expanded_sampled ? expanded_sample_selector(format) : 0;
}

static bool optimal_sampled_format(VkFormat format)
{
    return baseline_optimal_color(format) || format == VK_FORMAT_B8G8R8A8_UNORM;
}

static bool optimal_sampled_linear_format(VkFormat format)
{
    switch (format) {
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
    case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32:
    case VK_FORMAT_R16_SFLOAT:
    case VK_FORMAT_R16G16_SFLOAT:
    case VK_FORMAT_R16G16B16A16_SFLOAT:
        return true;
    case VK_FORMAT_R8_SNORM:
    case VK_FORMAT_R8G8_SNORM:
    case VK_FORMAT_R8G8B8A8_SNORM:
    case VK_FORMAT_A8B8G8R8_SNORM_PACK32:
        return false;
    default:
        return optimal_sampled_format(format) || expanded_sample_selector(format);
    }
}

static VkImageUsageFlags optimal_image_usage(VkPhysicalDevice physical, VkFormat format)
{
    const bool legacy = optimal_sampled_format(format);
    const uint32_t capability = packed_float_sample_selector(format) ? OSVGPU_UMD_FEATURE3_PACKED_FLOAT_SAMPLED :
        integer_sample_selector(format) ? OSVGPU_UMD_FEATURE3_INTEGER_SAMPLED :
        float_sample_selector(format) ? OSVGPU_UMD_FEATURE3_FLOAT_SAMPLED :
        expanded_sample_selector(format) ? OSVGPU_UMD_FEATURE3_EXPANDED_SAMPLED : 0;
    if ((legacy || capability) &&
        physical_sampled_supported(physical) &&
        physical_transfer_capabilities(physical, OSVGPU_UMD_FEATURE2_SPIRV_OPTIMAL_SAMPLED,
            legacy ? 0 : capability))
        return optimal_color_usage | VK_IMAGE_USAGE_SAMPLED_BIT;
    return optimal_color_usage;
}

static VkImageUsageFlags optimal_image_usage(VkDevice device, VkFormat format)
{
    if (sampled_enabled(device) && device->transfer->backend.optimal_color_sampled &&
        (optimal_sampled_format(format) || typed_sample_selector(device, format)))
        return optimal_color_usage | VK_IMAGE_USAGE_SAMPLED_BIT;
    return optimal_color_usage;
}

static uint32_t transfer_texel_bytes(VkImage image)
{
    return image->optimal_color_layout.count ? image->optimal_color_layout.texel_bytes :
        linear_texel_bytes(image->format);
}

static bool color_row_span(VkImage image, uint32_t x, uint32_t y, uint32_t texel,
    VkDeviceSize &offset, uint32_t &width, uint32_t mip = 0, uint32_t plane = 0)
{
    if (!image || !image->optimal_color_layout.count) return true;
    uint32_t tiled_offset = 0;
    if (osvgpu_mip_texel_offset(&image->optimal_color_layout, mip, x, y, &tiled_offset))
        return false;
    const auto &layout = image->optimal_color_layout;
    if (image->type == VK_IMAGE_TYPE_3D) {
        const uint32_t depth = std::max(1u, image->extent.depth >> mip);
        if (plane >= depth) return false;
        offset = tiled_offset + VkDeviceSize{plane} * (layout.levels[mip].bytes / depth);
    } else {
        if (plane >= image->array_layers) return false;
        offset = tiled_offset + VkDeviceSize{plane} * layout.bytes;
    }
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
