// SPDX-License-Identifier: MIT
// vkCmdClearDepthStencilImage for the D16_UNORM images of the WDDM graphics
// path. Included by osvgpu_vulkan_icd.cpp after vulkan/spirv_graphics.inc.
//
// The only depth/stencil format is D16_UNORM with one mip level and one array
// layer: the depth aspect is cleared, and no image has a stencil aspect. Every
// valid range names the same subresource, so a command is one clear of the
// whole image with the packet that attachment clears use. Conditional
// rendering does not apply to this command.

// Submission bookkeeping, defined later in osvgpu_vulkan_icd.cpp.
static osvgpu_submission_layout *submission_layout(osvgpu_submission &submission, VkImage image);
static VkResult pin_submission_image(osvgpu_submission &submission, VkImage image);
static VkResult pin_submission_buffer(osvgpu_submission &submission, VkBuffer buffer);

static bool depth_clear_image_enabled(VkDevice device)
{
    return graphics_enabled(device) && device->transfer->backend.spirv_depth_draw;
}

// Caller holds sync_lock. A recorded clear keeps the image ID, so a destroyed
// image is rejected without reading its old handle.
static VkImage find_d16_transfer_image(VkDevice device, uint64_t id, VkImageUsageFlags usage, VkFormat format = VK_FORMAT_D16_UNORM)
{
    for (VkImage image = device->images; image; image = image->next)
        if (image->graphics_id == id)
            return image->live && !image->destroy_requested && !image->destroying &&
                image->format == format &&
                (image->usage & usage) ? image : VK_NULL_HANDLE;
    return VK_NULL_HANDLE;
}

static bool valid_depth_clear_range(const VkImageSubresourceRange &range)
{
    return range.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT &&
        !range.baseMipLevel && !range.baseArrayLayer &&
        (range.levelCount == 1 || range.levelCount == VK_REMAINING_MIP_LEVELS) &&
        (range.layerCount == 1 || range.layerCount == VK_REMAINING_ARRAY_LAYERS);
}

static VKAPI_ATTR void VKAPI_CALL cmd_clear_depth_stencil_image(VkCommandBuffer buffer,
    VkImage image, VkImageLayout layout, const VkClearDepthStencilValue *value,
    uint32_t range_count, const VkImageSubresourceRange *ranges)
{
    if (!command_buffer_recording(buffer)) return;
    bool valid = depth_clear_image_enabled(buffer->owner) && !buffer->graphics_target &&
        image && image->owner == buffer->owner && image->live && !image->destroy_requested &&
        image->format == VK_FORMAT_D16_UNORM &&
        (image->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) &&
        (layout == VK_IMAGE_LAYOUT_GENERAL ||
            layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) &&
        value && valid_depth_clear(value->depth) && range_count && ranges;
    for (uint32_t i = 0; valid && i < range_count; ++i)
        valid = valid_depth_clear_range(ranges[i]);
    if (!valid) {
        buffer->bad_command = true;
        return;
    }
    auto *command = allocate_recorded_command(buffer,
        osvgpu_recorded_command_type::clear_depth_image);
    if (!command) return;
    command->draw_depth_id = image->graphics_id;
    command->image_layout = layout;
    command->draw_depth_value = graphics_float_bits(value->depth == 0.0f ? 0.0f : value->depth);
}

// Caller holds sync_lock. The image must be bound and in the recorded layout at
// this point of the submission. Pins the image and its backing.
static VkResult validate_depth_image_clear(VkDevice device, osvgpu_submission &submission,
    const VkRecordedCommand &command)
{
    VkImage image = depth_clear_image_enabled(device) ?
        find_d16_transfer_image(device, command.draw_depth_id, VK_IMAGE_USAGE_TRANSFER_DST_BIT) : VK_NULL_HANDLE;
    if (!image || !image->storage || !image->storage->live ||
        image->storage->destroy_requested || !image->storage->allocation ||
        !image->memory || image->memory->freed) return VK_ERROR_INITIALIZATION_FAILED;
    const auto *planned = submission_layout(submission, image);
    if (!planned) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (planned->layout != command.image_layout) return VK_ERROR_INITIALIZATION_FAILED;
    const VkResult result = pin_submission_image(submission, image);
    return result == VK_SUCCESS ? pin_submission_buffer(submission, image->storage) : result;
}

static NTSTATUS execute_depth_image_clear(VkDevice device, osvgpu_submission &submission,
    const VkRecordedCommand &command)
{
    for (auto *pin = submission.resources; pin; pin = pin->next) {
        if (!pin->image) continue;
        auto image = static_cast<VkImage>(pin->object);
        if (image->graphics_id != command.draw_depth_id) continue;
        const int32_t bounds[4] = {0, 0, static_cast<int32_t>(image->extent.width),
            static_cast<int32_t>(image->extent.height)};
        return osvgpu_submit_wddm_depth_clear(device->transfer->backend, transfer_calls(),
            image->storage->allocation, command.draw_depth_value, bounds);
    }
    return STATUS_INVALID_HANDLE;
}
