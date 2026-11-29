// SPDX-License-Identifier: MIT
// vkCmdBlitImage and vkCmdBlitImage2KHR for linear and optimal color images.
// Included by osvgpu_vulkan_icd.cpp after
// execute_clear_color_image.
//
// The copy engine cannot scale, mirror or convert. When a blit's turn comes in the
// queue, the driver picks the source texel of every destination texel on the CPU
// into a staging buffer, and the copy engine writes the staging rows into the
// destination. Every earlier packet has signalled completion by then (each
// submission is waited for), so the CPU reads what earlier commands wrote.

// A blit needs a graphics queue, and its destination rows can start at any byte,
// which needs a miniport with the copy fix. Format queries report BLIT_SRC and
// BLIT_DST for the linear transfer formats exactly where this holds.
static bool physical_blit_supported(VkPhysicalDevice physical)
{
    // vkCmdBlitImage is core 1.0: no instance extension is involved, only the
    // miniport (physical_copy_commands2_supported would add one).
    return physical_graphics_enabled(physical) && physical_copy_pitch128(physical);
}

static bool blit_recordable(VkCommandBuffer buffer)
{
    return command_buffer_recording(buffer) && graphics_enabled(buffer->owner) &&
        buffer->owner->transfer->backend.copy_pitch128 && !buffer->graphics_target;
}

static VKAPI_ATTR void VKAPI_CALL cmd_blit_image(VkCommandBuffer command_buffer,
    VkImage source, VkImageLayout source_layout, VkImage destination,
    VkImageLayout destination_layout, uint32_t count, const VkImageBlit *regions,
    VkFilter filter)
{
    if (!blit_recordable(command_buffer)) {
        if (command_buffer && command_buffer->state == osvgpu_command_state::recording)
            command_buffer->bad_command = true;
        return;
    }
    record_blit_image(command_buffer, source, source_layout, destination,
        destination_layout, count, regions, filter);
}

static VKAPI_ATTR void VKAPI_CALL cmd_blit_image2(VkCommandBuffer command_buffer,
    const VkBlitImageInfo2 *info)
{
    if (!blit_recordable(command_buffer)) {
        if (command_buffer && command_buffer->state == osvgpu_command_state::recording)
            command_buffer->bad_command = true;
        return;
    }
    convert_blit_image2(command_buffer, info, record_blit_image);
}

// floor(numerator / denominator) for either sign of both.
static int64_t blit_floor_divide(int64_t numerator, int64_t denominator)
{
    if (denominator < 0) { numerator = -numerator; denominator = -denominator; }
    return numerator >= 0 ? numerator / denominator :
        -((-numerator + denominator - 1) / denominator);
}

// The source texel of destination texel `at` along one axis: the specification's
// u = src0 + (at + 1/2 - dst0) * (src1 - src0) / (dst1 - dst0), rounded down.
// Offsets in either order give mirroring. For `at` between the destination
// offsets, u lies strictly between the source offsets.
static int64_t blit_source_coordinate(int32_t at, int32_t source0, int32_t source1,
    int32_t destination0, int32_t destination1)
{
    const int64_t numerator = (2 * (static_cast<int64_t>(at) - destination0) + 1) *
        (static_cast<int64_t>(source1) - source0);
    return source0 + blit_floor_divide(numerator,
        2 * (static_cast<int64_t>(destination1) - destination0));
}

// Clamp to edge. Only an empty source box at the far edge of the image can ask
// for a texel outside it.
static int64_t blit_clamp(int64_t coordinate, uint32_t extent)
{
    return coordinate < 0 ? 0 : coordinate >= extent ?
        static_cast<int64_t>(extent) - 1 : coordinate;
}

// The destination rectangle of a region, with the offsets in ascending order.
struct blit_rectangle { int32_t x, y; uint32_t width, height; };

static blit_rectangle blit_destination(const VkImageBlit &region)
{
    const VkOffset3D &a = region.dstOffsets[0], &b = region.dstOffsets[1];
    const int32_t x0 = a.x < b.x ? a.x : b.x, x1 = a.x < b.x ? b.x : a.x;
    const int32_t y0 = a.y < b.y ? a.y : b.y, y1 = a.y < b.y ? b.y : a.y;
    return {x0, y0, static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0)};
}

// The texels of one region's destination rectangle in the destination format,
// row by row without gaps. `texels` is the first byte of the source image.
struct blit_linear_axis { uint32_t texels[2]; double fraction; };

static blit_linear_axis blit_axis(int32_t at, int32_t src0, int32_t src1,
    int32_t dst0, int32_t dst1, uint32_t extent)
{
    const double coordinate = src0 + (at + 0.5 - dst0) *
        (static_cast<double>(src1) - src0) / (static_cast<double>(dst1) - dst0) - 0.5;
    const auto lower = static_cast<int64_t>(std::floor(coordinate));
    // Clamping at the source rectangle also keeps in-place disjoint blits
    // from reading across its boundary. A zero-width axis samples the edge.
    const int64_t lo = std::min(src0, src1), hi = std::max(src0, src1);
    const auto clamp = [&](int64_t texel) {
        if (lo < hi) texel = std::max(lo, std::min(hi - 1, texel));
        return static_cast<uint32_t>(blit_clamp(texel, extent));
    };
    return {{clamp(lower), clamp(lower + 1)}, coordinate - lower};
}

static bool resample_linear_blit_region(VkImage source, const unsigned char *texels,
    const VkImageBlit &region, VkFormat format, unsigned char *out, const blit_linear_axis &z)
{
    const auto target = blit_destination(region);
    const uint32_t mip = region.srcSubresource.mipLevel;
    const auto &level = source->optimal_color_layout.levels[mip];
    const uint32_t width = source->optimal_color_layout.count ? level.width : source->extent.width;
    const uint32_t height = source->optimal_color_layout.count ? level.height : source->extent.height;
    const uint32_t source_texel = transfer_texel_bytes(source);
    const uint32_t texel = optimal_texel_bytes(format);
    for (uint32_t row = 0; row < target.height; ++row) {
        const auto y = blit_axis(target.y + static_cast<int32_t>(row),
            region.srcOffsets[0].y, region.srcOffsets[1].y, region.dstOffsets[0].y,
            region.dstOffsets[1].y, height);
        for (uint32_t col = 0; col < target.width; ++col, out += texel) {
            const auto x = blit_axis(target.x + static_cast<int32_t>(col),
                region.srcOffsets[0].x, region.srcOffsets[1].x, region.dstOffsets[0].x,
                region.dstOffsets[1].x, width);
            double filtered[4]{};
            for (unsigned k = 0; k < 2; ++k) {
                const double z_weight = k ? z.fraction : 1 - z.fraction;
                if (!z_weight) continue;
                for (unsigned j = 0; j < 2; ++j) {
                    for (unsigned i = 0; i < 2; ++i) {
                        const auto sx = x.texels[i], sy = y.texels[j];
                        VkDeviceSize offset = VkDeviceSize{z.texels[k]} * source->plane_pitch +
                            sy * source->row_pitch + sx * source_texel;
                        uint32_t count = 1;
                        if (!color_row_span(source, sx, sy, source_texel, offset, count, mip, z.texels[k]))
                            return false;
                        double rgba[4] = {0, 0, 0, 1};
                        decode_color_texel(source->format, texels + offset, rgba);
                        const double weight = z_weight * (i ? x.fraction : 1 - x.fraction) *
                            (j ? y.fraction : 1 - y.fraction);
                        for (unsigned c = 0; c < 4; ++c) filtered[c] += rgba[c] * weight;
                    }
                }
            }
            encode_color_texel(format, filtered, out);
        }
    }
    return true;
}

static bool resample_blit_region(VkImage source, const unsigned char *texels,
    const VkImageBlit &region, VkFormat format, VkFilter filter, unsigned char *out,
    uint32_t plane)
{
    blit_linear_axis z{{region.srcSubresource.baseArrayLayer + plane, 0}, 0};
    if (source->type == VK_IMAGE_TYPE_3D) {
        const int32_t dz = std::min(region.dstOffsets[0].z, region.dstOffsets[1].z) + plane;
        const uint32_t depth = std::max(1u, source->extent.depth >> region.srcSubresource.mipLevel);
        if (filter == VK_FILTER_LINEAR)
            z = blit_axis(dz, region.srcOffsets[0].z, region.srcOffsets[1].z,
                region.dstOffsets[0].z, region.dstOffsets[1].z, depth);
        else
            z.texels[0] = static_cast<uint32_t>(blit_clamp(blit_source_coordinate(dz,
                region.srcOffsets[0].z, region.srcOffsets[1].z,
                region.dstOffsets[0].z, region.dstOffsets[1].z), depth));
    }
    if (filter == VK_FILTER_LINEAR)
        return resample_linear_blit_region(source, texels, region, format, out, z);
    const uint32_t mip = region.srcSubresource.mipLevel;
    const auto &level = source->optimal_color_layout.levels[mip];
    const uint32_t width = source->optimal_color_layout.count ? level.width : source->extent.width;
    const uint32_t height = source->optimal_color_layout.count ? level.height : source->extent.height;
    const uint32_t source_texel = transfer_texel_bytes(source);
    const uint32_t texel = optimal_texel_bytes(format);
    const blit_rectangle target = blit_destination(region);
    for (uint32_t row = 0; row < target.height; ++row, out += target.width * texel) {
        const int64_t y = blit_source_coordinate(target.y + static_cast<int32_t>(row),
            region.srcOffsets[0].y, region.srcOffsets[1].y,
            region.dstOffsets[0].y, region.dstOffsets[1].y);
        const uint32_t sy = static_cast<uint32_t>(blit_clamp(y, height));
        for (uint32_t column = 0; column < target.width; ++column) {
            const auto x = blit_source_coordinate(target.x + static_cast<int32_t>(column),
                region.srcOffsets[0].x, region.srcOffsets[1].x,
                region.dstOffsets[0].x, region.dstOffsets[1].x);
            const uint32_t sx = static_cast<uint32_t>(blit_clamp(x, width));
            VkDeviceSize offset = VkDeviceSize{z.texels[0]} * source->plane_pitch +
                sy * source->row_pitch + sx * source_texel;
            uint32_t count = 1;
            if (!color_row_span(source, sx, sy, source_texel, offset, count, mip, z.texels[0]))
                return false;
            convert_optimal_texel(source->format, texels + offset, format, out + column * texel);
        }
    }
    return true;
}

static NTSTATUS execute_image_blit(VkDevice device, VkRecordedCommand *command,
    osvgpu_submission_staging *staging)
{
    // Every destination box is empty: there is nothing to write.
    if (!command->size) return STATUS_SUCCESS;
    VkImage source_image = command->image;
    VkImage destination_image = command->image2;
    VkBuffer source = source_image ? source_image->storage : nullptr;
    VkBuffer destination = destination_image ? destination_image->storage : nullptr;
    if (!source || !destination || !source->allocation || !destination->allocation ||
        !source_image->memory || !source_image->memory->backing || !staging ||
        !staging->allocation || !staging->backing || command->size > staging->bytes)
        return STATUS_INVALID_HANDLE;
    auto *resampled = static_cast<unsigned char *>(staging->backing);
    VkBuffer_T rows{};
    rows.owner = device;
    rows.size = staging->bytes;
    rows.allocation = staging->allocation;
    const VkFormat format = destination_image->format;
    const VkDeviceSize texel = transfer_texel_bytes(destination_image);
    VkDeviceSize used = 0;
    for (uint32_t r = 0; r < command->region_count; ++r) {
        const VkImageBlit &region = command->image_blit_regions[r];
        const blit_rectangle target = blit_destination(region);
        const VkDeviceSize bytes = static_cast<VkDeviceSize>(target.width) * target.height *
            texel;
        const uint32_t planes = destination_image->type == VK_IMAGE_TYPE_3D ?
            static_cast<uint32_t>(std::abs(region.dstOffsets[1].z - region.dstOffsets[0].z)) :
            region.dstSubresource.layerCount;
        if (!bytes) continue;
        for (uint32_t plane = 0; plane < planes; ++plane) {
            const uint32_t dst_plane = region.dstSubresource.baseArrayLayer + plane +
                std::min(region.dstOffsets[0].z, region.dstOffsets[1].z);
            if (bytes > command->size - used) return STATUS_INVALID_PARAMETER;
            // One region at a time: resample, then write, so that the staging bytes
            // are complete before the GPU is asked to read them.
            MemoryBarrier();
            bool resample_ok = false;
            if (linear_graphics_attachment(source_image)) {
                VkImageBlit slice = region;
                slice.srcSubresource.baseArrayLayer = 0;
                const NTSTATUS status = read_color_attachment(device, source_image,
                    [&](const uint8_t *texels) {
                        resample_ok = resample_blit_region(source_image, texels, slice, format,
                            command->image_blit_filter, resampled + used, 0);
                    }, region.srcSubresource.baseArrayLayer + plane);
                if (status != STATUS_SUCCESS) return status;
            } else {
                resample_ok = resample_blit_region(source_image, static_cast<const unsigned char *>(
                        source_image->memory->backing) + source->memory_offset, region, format,
                    command->image_blit_filter, resampled + used, plane);
            }
            if (!resample_ok) return STATUS_INVALID_PARAMETER;
            MemoryBarrier();
            const UINT row_bytes = static_cast<UINT>(target.width * texel);
            for (uint32_t row = 0; row < target.height; ++row) {
                const uint32_t y = target.y + row;
                const NTSTATUS status = submit_image_row(device,
                    &rows, nullptr, 0, 0, used + static_cast<VkDeviceSize>(row) * row_bytes,
                    destination, destination_image, target.x, y,
                    VkDeviceSize{dst_plane} * destination_image->plane_pitch +
                        y * destination_image->row_pitch + target.x * texel,
                    target.width, texel, 0, region.dstSubresource.mipLevel, 0, dst_plane);
                if (status != STATUS_SUCCESS) return status;
            }
            used += bytes;
        }
    }
    return STATUS_SUCCESS;
}
