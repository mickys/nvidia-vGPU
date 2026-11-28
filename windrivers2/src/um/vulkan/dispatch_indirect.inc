// SPDX-License-Identifier: MIT
// vkCmdDispatchIndirect on the compute gate of vulkan/spirv_compute.inc, with
// the buffer reads of vulkan/draw_indirect.inc. Included by
// osvgpu_vulkan_icd.cpp after both and before execute_command_stream.
//
// The VkDispatchIndirectCommand is not read while recording or while
// vkQueueSubmit validates the stream. As for indirect draws, execution has
// completed all earlier commands of the queue when it reaches the dispatch.

static VKAPI_ATTR void VKAPI_CALL cmd_dispatch_indirect(VkCommandBuffer buffer,
    VkBuffer arguments, VkDeviceSize offset)
{
    if (!command_buffer_recording(buffer)) return;
    osvgpu_buffer_read described{};
    if (!compute_enabled(buffer->owner) ||
        !describe_buffer_read(buffer->owner, arguments, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
            offset, sizeof(VkDispatchIndirectCommand), described)) {
        buffer->bad_command = true;
        return;
    }
    auto *deferred = allocate_deferred_read(buffer);
    if (!deferred) return;
    deferred->arguments = described;
    auto *command = record_compute_dispatch(buffer);
    if (!command) {
        free_command_storage(buffer->pool, deferred);
        return;
    }
    command->deferred = deferred;
}

static NTSTATUS execute_indirect_dispatch(VkDevice device, const osvgpu_submission &submission,
    const VkRecordedCommand &command)
{
    const osvgpu_buffer_read &arguments = command.deferred->arguments;
    MemoryBarrier(); // Pairs with the writes of the completed earlier work.
    const uint32_t x = read_buffer_word(arguments, offsetof(VkDispatchIndirectCommand, x));
    const uint32_t y = read_buffer_word(arguments, offsetof(VkDispatchIndirectCommand, y));
    const uint32_t z = read_buffer_word(arguments, offsetof(VkDispatchIndirectCommand, z));
    // A count above the limit is invalid usage. Direct dispatch refuses it while
    // recording; here nothing reaches the GPU and the submission fails.
    if (!compute_grid_within_limits(x, y, z)) return STATUS_INVALID_PARAMETER;
    if (compute_grid_empty(x, y, z)) return STATUS_SUCCESS;
    return launch_compute_dispatch(device, submission, command, x, y, z);
}
