// SPDX-License-Identifier: MIT
// The formats of linear transfer images: VK_FORMAT_R8_UNORM,
// VK_FORMAT_R8G8B8A8_UNORM and VK_FORMAT_B8G8R8A8_UNORM. Included by
// osvgpu_vulkan_icd.cpp before the format queries.
//
// Such an image is a tightly packed array of texels in the application's
// host-coherent memory: rowPitch is width times the texel size, with no
// alignment padding. All three formats are 8-bit UNORM, so a conversion between
// any two of them moves, copies or inserts whole bytes and never rounds. The
// sRGB variants are not offered: a clear or a converting blit would have to
// apply the sRGB transfer function, which this driver does not do.
//
// A VK_FORMAT_R8G8B8A8_UNORM image can also be a color attachment. That image
// has its own allocation layout (osvgpu_wddm_rgba8_attachment_layout), is marked
// by a nonzero graphics_id, and is only ever read here, through a CPU lock.

// Bytes per texel, or 0 for a format without linear transfer images.
static constexpr uint32_t linear_texel_bytes(VkFormat format)
{
    return format == VK_FORMAT_R8_UNORM ? 1u :
        format == VK_FORMAT_R8G8B8A8_UNORM || format == VK_FORMAT_B8G8R8A8_UNORM ? 4u : 0u;
}

// A clear or transfer value of a UNORM component: clamped, scaled to 255 and
// rounded to nearest (ties to even). Infinities clamp like any other value. NaN
// has no defined conversion and becomes zero.
static uint8_t linear_unorm8(float component)
{
    const float value = std::isnan(component) ? 0.0f : component;
    const double scaled = static_cast<double>(value < 0.0f ? 0.0f :
        value > 1.0f ? 1.0f : value) * 255.0;
    const double lower = std::floor(scaled);
    const double fraction = scaled - lower;
    uint32_t converted = static_cast<uint32_t>(lower);
    if (fraction > 0.5 || (fraction == 0.5 && (converted & 1u))) ++converted;
    return static_cast<uint8_t>(converted & 0xffu);
}

// The bytes of one texel in memory order, as a little-endian word. rgba[] is in
// the order of VkClearColorValue.
static uint32_t linear_pack_texel(VkFormat format, const uint8_t rgba[4])
{
    if (format == VK_FORMAT_R8_UNORM) return rgba[0];
    const uint32_t first = format == VK_FORMAT_B8G8R8A8_UNORM ? rgba[2] : rgba[0];
    const uint32_t third = format == VK_FORMAT_B8G8R8A8_UNORM ? rgba[0] : rgba[2];
    return first | static_cast<uint32_t>(rgba[1]) << 8 | third << 16 |
        static_cast<uint32_t>(rgba[3]) << 24;
}

// Writes the texel at `source` in the destination format. Components the source
// format lacks read as 0, and alpha as 1; components the destination lacks are
// dropped.
static void linear_convert_texel(VkFormat source_format, const unsigned char *source,
    VkFormat destination_format, unsigned char *destination)
{
    if (source_format == destination_format) {
        std::memcpy(destination, source, linear_texel_bytes(source_format));
        return;
    }
    uint8_t rgba[4] = {0, 0, 0, 255};
    if (source_format == VK_FORMAT_R8_UNORM) {
        rgba[0] = source[0];
    } else {
        const bool swapped = source_format == VK_FORMAT_B8G8R8A8_UNORM;
        rgba[0] = source[swapped ? 2 : 0];
        rgba[1] = source[1];
        rgba[2] = source[swapped ? 0 : 2];
        rgba[3] = source[3];
    }
    const uint32_t packed = linear_pack_texel(destination_format, rgba);
    std::memcpy(destination, &packed, linear_texel_bytes(destination_format));
}
