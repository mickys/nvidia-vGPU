// SPDX-License-Identifier: MIT

static bool d16_transfer_enabled(VkDevice device, bool readback)
{
    return depth_clear_image_enabled(device) && (readback ? device->transfer->backend.d16_readback :
        device->transfer->backend.d16_upload);
}

static void record_d16_transfer(VkCommandBuffer buffer, VkBuffer linear, VkImage image,
    VkImageLayout layout, uint32_t count, const VkBufferImageCopy *regions, bool readback)
{
    const auto &region = regions[0];
    const auto &subresource = region.imageSubresource;
    const auto &offset = region.imageOffset;
    const auto &extent = region.imageExtent;
    const uint64_t row_length = region.bufferRowLength ? region.bufferRowLength : extent.width;
    const bool packed = image->format == VK_FORMAT_D24_UNORM_S8_UINT;
    const bool stencil = subresource.aspectMask == VK_IMAGE_ASPECT_STENCIL_BIT;
    const uint32_t element = packed ? (stencil ? 1 : 4) : 2;
    const uint64_t row_pitch = row_length * element;
    const VkImageLayout transfer_layout = readback ?
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    if (!d16_transfer_enabled(buffer->owner, readback) || buffer->graphics_target || count != 1 ||
        (packed && (!readback || !buffer->owner->transfer->backend.d24s8)) ||
        image->destroy_requested || image->destroying || !linear->generation ||
        (layout != VK_IMAGE_LAYOUT_GENERAL && layout != transfer_layout) ||
        (subresource.aspectMask != VK_IMAGE_ASPECT_DEPTH_BIT && !(packed && stencil)) ||
        subresource.mipLevel ||
        subresource.baseArrayLayer >= image->array_layers || subresource.layerCount != 1 ||
        offset.x < 0 || offset.y < 0 || offset.z || extent.depth != 1 ||
        !extent.width || !extent.height ||
        uint64_t{static_cast<uint32_t>(offset.x)} + extent.width > image->extent.width ||
        uint64_t{static_cast<uint32_t>(offset.y)} + extent.height > image->extent.height ||
        row_length < extent.width || row_pitch > UINT32_MAX ||
        (region.bufferImageHeight && region.bufferImageHeight < extent.height) ||
        (region.bufferOffset & 3u) || region.bufferOffset > UINT32_MAX ||
        region.bufferOffset > linear->size ||
        (extent.height - 1) * row_pitch + uint64_t{extent.width} * element >
            linear->size - region.bufferOffset) {
        buffer->bad_command = true;
        return;
    }
    auto *command = allocate_recorded_command(buffer, readback ?
        osvgpu_recorded_command_type::readback_d16 : osvgpu_recorded_command_type::upload_d16);
    if (!command) return;
    if (readback) command->destination = linear;
    else command->source = linear;
    if (packed) {
        command->size = VkDeviceSize{4} * extent.width * extent.height;
        command->d24s8_read_aspect = subresource.aspectMask;
    }
    command->d16_buffer_generation = linear->generation;
    command->d16_image_id = image->graphics_id;
    command->d16_layer = subresource.baseArrayLayer;
    command->image_layout = layout;
    command->d16_transfer = {0, 0, 0, 0, static_cast<uint32_t>(region.bufferOffset),
        static_cast<uint32_t>(row_pitch), static_cast<uint32_t>(offset.x),
        static_cast<uint32_t>(offset.y), extent.width, extent.height};
}

// Called under sync_lock. Resolve the recorded identities before using either
// handle and pin both allocation owners through the completion wait.
static VkResult validate_d16_transfer(VkDevice device, osvgpu_submission &submission,
    const VkRecordedCommand &command)
{
    const bool readback = command.type == osvgpu_recorded_command_type::readback_d16;
    if (!d16_transfer_enabled(device, readback)) return VK_ERROR_INITIALIZATION_FAILED;
    VkBuffer linear = find_bound_buffer(device, readback ? command.destination : command.source,
        readback ? VK_BUFFER_USAGE_TRANSFER_DST_BIT : VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    VkImage image = find_d16_transfer_image(device, command.d16_image_id,
        readback ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        command.d24s8_read_aspect ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D16_UNORM);
    const VkBuffer storage = image ? image_layer_storage(image, command.d16_layer) : nullptr;
    if (!linear || linear->generation != command.d16_buffer_generation ||
        !linear->allocation || linear->destroying || !image || !storage ||
        !storage->live || storage->destroy_requested ||
        storage->destroying || !storage->allocation ||
        !image->memory || image->memory->freed)
        return VK_ERROR_INITIALIZATION_FAILED;
    if (linear->memory == image->memory) {
        // KMD rejects shared pages anywhere in the referenced allocations,
        // even when the texels being copied do not overlap.
        const auto buffer_start = linear->memory_offset;
        const auto buffer_bytes = (linear->size + 4095u) & ~VkDeviceSize{4095};
        const auto image_start = storage->memory_offset;
        if (buffer_start < image_start + storage->size && image_start < buffer_start + buffer_bytes)
            return VK_ERROR_INITIALIZATION_FAILED;
    }
    const auto *planned = submission_layout(submission, image, command.d16_layer);
    if (!planned) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (planned->layout != command.image_layout) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult result = pin_submission_buffer(submission, linear);
    if (result == VK_SUCCESS) result = pin_submission_image(submission, image);
    if (result == VK_SUCCESS) result = pin_submission_buffer(submission, storage);
    return result;
}

static NTSTATUS execute_d16_transfer(VkDevice device, const osvgpu_submission &submission,
    const VkRecordedCommand &command, osvgpu_submission_staging *staging)
{
    for (auto *pin = submission.resources; pin; pin = pin->next) {
        if (!pin->image) continue;
        const auto image = static_cast<VkImage>(pin->object);
        if (image->graphics_id != command.d16_image_id) continue;
        const bool readback = command.type == osvgpu_recorded_command_type::readback_d16;
        const auto storage = image_layer_storage(image, command.d16_layer);
        if (!storage) return STATUS_INVALID_HANDLE;
        const auto source = readback ? storage->allocation : command.source->allocation;
        const auto destination = readback ? command.destination->allocation : storage->allocation;
        if (command.d24s8_read_aspect) {
            if (!staging || !staging->allocation || !staging->backing ||
                command.size > staging->bytes || !command.destination->memory ||
                !command.destination->memory->backing) return STATUS_INVALID_HANDLE;
            auto region = command.d16_transfer;
            region.buffer_offset_bytes = 0;
            region.buffer_row_pitch_bytes = region.width * 4;
            const NTSTATUS status = osvgpu_submit_wddm_d16_transfer(device->transfer->backend,
                transfer_calls(), region, source, staging->allocation, true, false, true);
            if (status != STATUS_SUCCESS) return status;
            MemoryBarrier();
            const auto *pixels = static_cast<const uint32_t *>(staging->backing);
            auto *output = static_cast<uint8_t *>(command.destination->memory->backing) +
                command.destination->memory_offset + command.d16_transfer.buffer_offset_bytes;
            const bool stencil = command.d24s8_read_aspect == VK_IMAGE_ASPECT_STENCIL_BIT;
            for (uint32_t y = 0; y < region.height; ++y) {
                auto *row = output + static_cast<size_t>(y) * command.d16_transfer.buffer_row_pitch_bytes;
                for (uint32_t x = 0; x < region.width; ++x) {
                    const auto pixel = pixels[static_cast<size_t>(y) * region.width + x];
                    if (stencil) row[x] = static_cast<uint8_t>(pixel >> 24);
                    else {
                        const uint32_t depth = pixel & 0x00ffffffu;
                        std::memcpy(row + x * 4u, &depth, sizeof(depth));
                    }
                }
            }
            MemoryBarrier();
            return STATUS_SUCCESS;
        }
        return osvgpu_submit_wddm_d16_transfer(device->transfer->backend, transfer_calls(),
            command.d16_transfer, source, destination, readback);
    }
    return STATUS_INVALID_HANDLE;
}
