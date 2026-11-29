// SPDX-License-Identifier: MIT
// Indirect draws, draw counts, multi draw and conditional rendering on the
// graphics path of vulkan/spirv_graphics.inc. Included by
// osvgpu_vulkan_icd.cpp before execute_command_stream.
//
// Every draw still reaches the miniport as a direct draw packet. Execution
// submits one packet at a time and waits for it, so when a draw executes all
// earlier commands of the queue have completed: the CPU then reads the same
// indirect parameters, count and predicate the GPU would. Nothing here is read
// while recording or while vkQueueSubmit validates the stream.

static VkResult pin_submission_buffer(osvgpu_submission &submission, VkBuffer buffer);

// A buffer word range that is read during execution. The buffer is identified
// by its address and its creation generation, as descriptor writes are.
struct osvgpu_buffer_read {
    VkBuffer buffer;
    uint64_t generation;
    VkDeviceSize offset, bytes;
};

struct osvgpu_deferred_read {
    // Indirect draws: arguments, then the optional draw count.
    // Conditional rendering begin: the predicate in "arguments".
    osvgpu_buffer_read arguments, count;
    uint32_t draw_count, stride; // draw_count is maxDrawCount with a count buffer.
    bool inverted;
};

// Describes a read at record time. Returns false unless the buffer is a live,
// bound buffer of this device with the usage, the offset is a multiple of 4 and
// the whole range is inside it. A read of no bytes accesses no memory, so its
// offset may lie anywhere; the buffer is still referenced.
static bool describe_buffer_read(VkDevice device, VkBuffer buffer, VkBufferUsageFlags usage,
    VkDeviceSize offset, VkDeviceSize bytes, osvgpu_buffer_read &out)
{
    AcquireSRWLockShared(&device->sync_lock);
    auto *found = device->owned_buffers;
    while (found && found != buffer) found = found->next;
    const bool valid = found && found->live && !found->destroy_requested && found->memory &&
        !found->memory->freed && (found->usage & usage) && !(offset % 4) &&
        (!bytes || (offset <= found->size && bytes <= found->size - offset));
    if (valid) out = {found, found->generation, offset, bytes};
    ReleaseSRWLockShared(&device->sync_lock);
    return valid;
}

// Caller holds sync_lock. Checks that the described buffer is still the one
// recorded and keeps it for the submission.
static VkResult pin_buffer_read(VkDevice device, osvgpu_submission &submission,
    const osvgpu_buffer_read &read)
{
    if (!read.buffer) return VK_SUCCESS;
    auto *found = device->owned_buffers;
    while (found && found != read.buffer) found = found->next;
    if (!found || found->generation != read.generation || !found->live ||
        found->destroy_requested || !found->memory || found->memory->freed ||
        !found->memory->backing) return VK_ERROR_INITIALIZATION_FAILED;
    return pin_submission_buffer(submission, found);
}

static VkResult pin_deferred_reads(VkDevice device, osvgpu_submission &submission,
    const VkRecordedCommand &command)
{
    const VkResult result = pin_buffer_read(device, submission, command.deferred->arguments);
    return result == VK_SUCCESS ?
        pin_buffer_read(device, submission, command.deferred->count) : result;
}

// Only for a pinned read, during execution.
static uint32_t read_buffer_word(const osvgpu_buffer_read &read, VkDeviceSize relative)
{
    uint32_t value;
    std::memcpy(&value, static_cast<const unsigned char *>(read.buffer->memory->backing) +
        read.buffer->memory_offset + read.offset + relative, sizeof(value));
    return value;
}

static osvgpu_deferred_read *allocate_deferred_read(VkCommandBuffer buffer)
{
    auto *deferred = static_cast<osvgpu_deferred_read *>(allocate_command_storage(
        buffer->pool, sizeof(osvgpu_deferred_read), alignof(osvgpu_deferred_read)));
    if (!deferred) {
        buffer->bad_command = true;
        buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        return nullptr;
    }
    return new (deferred) osvgpu_deferred_read{};
}

// ---------------------------------------------------------------------------
// Indirect draws.

static void record_indirect_draw(VkCommandBuffer buffer, bool indexed, VkBuffer arguments,
    VkDeviceSize offset, VkBuffer count_buffer, VkDeviceSize count_offset,
    uint32_t draw_count, uint32_t stride)
{
    if (!command_buffer_recording(buffer)) return;
    const uint32_t record = indexed ? sizeof(VkDrawIndexedIndirectCommand) :
        sizeof(VkDrawIndirectCommand);
    const bool counted = count_buffer != VK_NULL_HANDLE;
    // The count forms require a valid stride always (VUID 03110, 03142); the
    // direct forms only above one record (00476, 00528).
    const bool stride_used = counted || draw_count > 1;
    if (!attachment_work_enabled(buffer->owner) || !buffer->graphics_target ||
        (indexed && !buffer->graphics_indices) ||
        (!counted && draw_count > osvgpu_max_draw_indirect_count) ||
        // Without multiDrawIndirect the direct forms take 0 or 1.
        (!counted && draw_count > 1 &&
            !(buffer->owner->draw_features & osvgpu_draw_feature_multi_draw_indirect)) ||
        (stride_used && (stride % 4 || stride < record))) {
        buffer->bad_command = true;
        return;
    }
    const VkDeviceSize bytes = !draw_count ? 0 :
        VkDeviceSize(stride_used ? stride : 0) * (draw_count - 1) + record;
    osvgpu_buffer_read described{}, described_count{};
    if (!describe_buffer_read(buffer->owner, arguments, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
            offset, bytes, described) ||
        (counted && !describe_buffer_read(buffer->owner, count_buffer,
            VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, count_offset, sizeof(uint32_t),
            described_count))) {
        buffer->bad_command = true;
        return;
    }
    // A call that can draw nothing is recorded too: it refers to its buffers,
    // which must still be the same ones when it is submitted.
    auto *deferred = allocate_deferred_read(buffer);
    if (!deferred) return;
    deferred->arguments = described;
    deferred->count = described_count;
    deferred->draw_count = draw_count;
    deferred->stride = stride;
    // Records the bound state exactly as a direct draw does. The vertex or index
    // range is checked when the parameters are known.
    auto *command = record_graphics_draw(buffer, 0, 1, 0, 0,
        indexed ? buffer->graphics_indices : VK_NULL_HANDLE, 0, true);
    if (!command) {
        free_command_storage(buffer->pool, deferred);
        return;
    }
    command->deferred = deferred;
}

static VKAPI_ATTR void VKAPI_CALL cmd_draw_indirect(VkCommandBuffer buffer, VkBuffer arguments,
    VkDeviceSize offset, uint32_t draw_count, uint32_t stride)
{
    record_indirect_draw(buffer, false, arguments, offset, VK_NULL_HANDLE, 0, draw_count, stride);
}

static VKAPI_ATTR void VKAPI_CALL cmd_draw_indexed_indirect(VkCommandBuffer buffer,
    VkBuffer arguments, VkDeviceSize offset, uint32_t draw_count, uint32_t stride)
{
    record_indirect_draw(buffer, true, arguments, offset, VK_NULL_HANDLE, 0, draw_count, stride);
}

static VKAPI_ATTR void VKAPI_CALL cmd_draw_indirect_count(VkCommandBuffer buffer,
    VkBuffer arguments, VkDeviceSize offset, VkBuffer count_buffer, VkDeviceSize count_offset,
    uint32_t max_draw_count, uint32_t stride)
{
    if (!count_buffer) {
        if (command_buffer_recording(buffer)) buffer->bad_command = true;
        return;
    }
    record_indirect_draw(buffer, false, arguments, offset, count_buffer, count_offset,
        max_draw_count, stride);
}

static VKAPI_ATTR void VKAPI_CALL cmd_draw_indexed_indirect_count(VkCommandBuffer buffer,
    VkBuffer arguments, VkDeviceSize offset, VkBuffer count_buffer, VkDeviceSize count_offset,
    uint32_t max_draw_count, uint32_t stride)
{
    if (!count_buffer) {
        if (command_buffer_recording(buffer)) buffer->bad_command = true;
        return;
    }
    record_indirect_draw(buffer, true, arguments, offset, count_buffer, count_offset,
        max_draw_count, stride);
}

// Executes one recorded indirect command as its direct draws.
// "values" equals "record", or is a copy that names the target of a secondary
// executed inside a render pass.
static NTSTATUS execute_indirect_draw(VkDevice device, osvgpu_submission &submission,
    const VkRecordedCommand *record, const VkRecordedCommand &values)
{
    const auto &deferred = *record->deferred;
    MemoryBarrier(); // Pairs with the writes of the completed earlier work.
    uint32_t draws = deferred.draw_count;
    if (deferred.count.buffer)
        draws = std::min(read_buffer_word(deferred.count, 0), deferred.draw_count);
    // A larger count in the buffer is invalid usage; bound the work anyway.
    draws = std::min(draws, osvgpu_max_draw_indirect_count);
    const bool indexed = record->draw_indices != VK_NULL_HANDLE;
    for (uint32_t i = 0; i < draws; ++i) {
        const VkDeviceSize at = VkDeviceSize(deferred.stride) * i;
        // Both layouts start with {count, instanceCount, first}.
        const uint32_t count = read_buffer_word(deferred.arguments, at);
        const uint32_t instances = read_buffer_word(deferred.arguments, at + 4);
        const uint32_t first = read_buffer_word(deferred.arguments, at + 8);
        if (!count || !instances) continue;
        VkRecordedCommand draw = values;
        draw.deferred = nullptr;
        draw.draw_state.vertex_count = count;
        draw.draw_state.first_vertex = first;
        draw.draw_instances = instances;
        draw.draw_ordinal = i;
        draw.draw_first_instance = read_buffer_word(deferred.arguments, at + (indexed ? 16 : 12));
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
        if (!input_attachment_draw_supported(record->pipeline->input_attachment, false, 0,
                draw.draw_first_instance))
            return STATUS_INVALID_PARAMETER;
#endif
        if (!d24s8_draw_supported(record->pipeline->depth_format == VK_FORMAT_D24_UNORM_S8_UINT,
                record->pipeline->per_instance, record->pipeline->draw_ids,
                draw.draw_first_instance, instances))
            return STATUS_INVALID_PARAMETER;
        const uint64_t instance_end = uint64_t(draw.draw_first_instance) + instances;
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
        if (draw.draw_view_mask && instance_end > uint64_t(osvgpu_multiview_instance_limit) + 1)
            return STATUS_INVALID_PARAMETER;
#endif
        if (instance_end > uint64_t(UINT32_MAX) + 1 ||
            (record->pipeline->per_instance &&
                !graphics_vertex_range_fits(instance_end, record->draw_vertex_stride,
                    record->draw_vertex_bytes)))
            return STATUS_INVALID_PARAMETER;
        if (indexed)
            draw.draw_index.vertex_offset =
                static_cast<int32_t>(read_buffer_word(deferred.arguments, at + 12));
        const uint64_t end = uint64_t(first) + count;
        // Nothing reaches the GPU for a range outside the bound buffer.
        if (indexed ? record->draw_index.offset + end * record->draw_index.element_bytes >
                          record->draw_indices->size
                    : !record->pipeline->per_instance &&
                          !graphics_vertex_range_fits(end, record->draw_vertex_stride,
                          record->draw_vertex_bytes))
            return STATUS_INVALID_PARAMETER;
        const NTSTATUS status = submit_graphics_draw(device, submission, record, draw);
        if (status != STATUS_SUCCESS) return status;
    }
    return STATUS_SUCCESS;
}

// ---------------------------------------------------------------------------
// VK_EXT_multi_draw: the array is read while recording, as the call requires.

static void record_multi_draw(VkCommandBuffer buffer, bool indexed, uint32_t draw_count,
    const void *draws, uint32_t instances, uint32_t first_instance, uint32_t stride,
    const int32_t *vertex_offset)
{
    if (!command_buffer_recording(buffer)) return;
    const size_t element = indexed ? sizeof(VkMultiDrawIndexedInfoEXT) :
        sizeof(VkMultiDrawInfoEXT);
    // The stride rules apply only above one element (VUID 09628, 09629).
    if (!attachment_work_enabled(buffer->owner) || !buffer->graphics_target ||
        (indexed && !buffer->graphics_indices) || draw_count > osvgpu_max_multi_draw_count ||
        !(buffer->owner->draw_features & osvgpu_draw_feature_multi_draw) ||
        (draw_count > 1 && (stride % 4 || stride < element)) || (draw_count && !draws)) {
        buffer->bad_command = true;
        return;
    }
    for (uint32_t i = 0; i < draw_count && !buffer->bad_command; ++i) {
        // Only the elements that are read are addressed: with one element the
        // stride is any value.
        const unsigned char *bytes = static_cast<const unsigned char *>(draws) +
            static_cast<size_t>(stride) * i;
        VkRecordedCommand *record;
        if (indexed) {
            VkMultiDrawIndexedInfoEXT info;
            std::memcpy(&info, bytes, sizeof(info));
            record = record_graphics_draw(buffer, info.indexCount, instances, info.firstIndex,
                first_instance, buffer->graphics_indices,
                vertex_offset ? *vertex_offset : info.vertexOffset);
        } else {
            VkMultiDrawInfoEXT info;
            std::memcpy(&info, bytes, sizeof(info));
            record = record_graphics_draw(buffer, info.vertexCount, instances, info.firstVertex,
                first_instance, VK_NULL_HANDLE, 0);
        }
        if (record) record->draw_ordinal = i;
    }
}

static VKAPI_ATTR void VKAPI_CALL cmd_draw_multi_ext(VkCommandBuffer buffer,
    uint32_t draw_count, const VkMultiDrawInfoEXT *draws, uint32_t instances,
    uint32_t first_instance, uint32_t stride)
{
    record_multi_draw(buffer, false, draw_count, draws, instances, first_instance, stride, nullptr);
}

static VKAPI_ATTR void VKAPI_CALL cmd_draw_multi_indexed_ext(VkCommandBuffer buffer,
    uint32_t draw_count, const VkMultiDrawIndexedInfoEXT *draws, uint32_t instances,
    uint32_t first_instance, uint32_t stride, const int32_t *vertex_offset)
{
    record_multi_draw(buffer, true, draw_count, draws, instances, first_instance, stride,
        vertex_offset);
}

// ---------------------------------------------------------------------------
// VK_EXT_conditional_rendering. inheritedConditionalRendering is not offered,
// so a block never covers vkCmdExecuteCommands and begin and end are in the
// same command buffer. The predicate is read when the begin record executes.

static VKAPI_ATTR void VKAPI_CALL cmd_begin_conditional_rendering_ext(VkCommandBuffer buffer,
    const VkConditionalRenderingBeginInfoEXT *info)
{
    if (!command_buffer_recording(buffer)) return;
    osvgpu_buffer_read predicate{};
    if (!attachment_work_enabled(buffer->owner) ||
        !(buffer->owner->draw_features & osvgpu_draw_feature_conditional) ||
        buffer->conditional != osvgpu_conditional_inactive || !info ||
        info->sType != VK_STRUCTURE_TYPE_CONDITIONAL_RENDERING_BEGIN_INFO_EXT ||
        (info->flags & ~VK_CONDITIONAL_RENDERING_INVERTED_BIT_EXT) ||
        !describe_buffer_read(buffer->owner, info->buffer,
            VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT, info->offset, sizeof(uint32_t),
            predicate)) {
        buffer->bad_command = true;
        return;
    }
    auto *deferred = allocate_deferred_read(buffer);
    if (!deferred) return;
    deferred->arguments = predicate;
    deferred->inverted = (info->flags & VK_CONDITIONAL_RENDERING_INVERTED_BIT_EXT) != 0;
    auto *command = allocate_recorded_command(buffer,
        osvgpu_recorded_command_type::conditional_begin);
    if (!command) {
        free_command_storage(buffer->pool, deferred);
        return;
    }
    command->deferred = deferred;
    buffer->conditional = buffer->graphics_target ?
        osvgpu_conditional_in_pass : osvgpu_conditional_outside_pass;
}

static VKAPI_ATTR void VKAPI_CALL cmd_end_conditional_rendering_ext(VkCommandBuffer buffer)
{
    if (!command_buffer_recording(buffer)) return;
    // A block ends where it began: inside the same render pass instance, or
    // outside any.
    if (buffer->conditional != (buffer->graphics_target ?
            osvgpu_conditional_in_pass : osvgpu_conditional_outside_pass)) {
        buffer->bad_command = true;
        return;
    }
    if (allocate_recorded_command(buffer, osvgpu_recorded_command_type::conditional_end))
        buffer->conditional = osvgpu_conditional_inactive;
}

// True when rendering commands of this block are to be discarded.
static bool conditional_discards(const VkRecordedCommand &begin)
{
    MemoryBarrier();
    const bool zero = !read_buffer_word(begin.deferred->arguments, 0);
    return zero != begin.deferred->inverted;
}

// ---------------------------------------------------------------------------
// Dispatch.

static PFN_vkVoidFunction osvgpu_draw_proc(const char *name, bool core, uint32_t extensions)
{
#define DRAW_PROC(group, vk_name, function) \
    if ((group) && !std::strcmp(name, #vk_name)) \
        return reinterpret_cast<PFN_vkVoidFunction>(function)
    DRAW_PROC(core, vkCmdDrawIndirect, cmd_draw_indirect);
    DRAW_PROC(core, vkCmdDrawIndexedIndirect, cmd_draw_indexed_indirect);
    DRAW_PROC(extensions & osvgpu_draw_ext_indirect_count, vkCmdDrawIndirectCountKHR,
        cmd_draw_indirect_count);
    DRAW_PROC(extensions & osvgpu_draw_ext_indirect_count, vkCmdDrawIndexedIndirectCountKHR,
        cmd_draw_indexed_indirect_count);
    DRAW_PROC(extensions & osvgpu_draw_ext_indirect_count_amd, vkCmdDrawIndirectCountAMD,
        cmd_draw_indirect_count);
    DRAW_PROC(extensions & osvgpu_draw_ext_indirect_count_amd, vkCmdDrawIndexedIndirectCountAMD,
        cmd_draw_indexed_indirect_count);
    DRAW_PROC(extensions & osvgpu_draw_ext_multi_draw, vkCmdDrawMultiEXT, cmd_draw_multi_ext);
    DRAW_PROC(extensions & osvgpu_draw_ext_multi_draw, vkCmdDrawMultiIndexedEXT,
        cmd_draw_multi_indexed_ext);
    DRAW_PROC(extensions & osvgpu_draw_ext_conditional, vkCmdBeginConditionalRenderingEXT,
        cmd_begin_conditional_rendering_ext);
    DRAW_PROC(extensions & osvgpu_draw_ext_conditional, vkCmdEndConditionalRenderingEXT,
        cmd_end_conditional_rendering_ext);
#undef DRAW_PROC
    return nullptr;
}

// Whether vkGetInstanceProcAddr resolves "name" (one of the names above) for
// this physical device: the core commands wherever the draw profile is; an
// extension's commands where, besides, the instance enables the extension's
// instance dependencies.
static bool osvgpu_draw_command_available(VkPhysicalDevice physical, const char *name)
{
    if (!osvgpu_draw_capable(physical)) return false;
    if (osvgpu_draw_proc(name, true, 0)) return true;
    for (const auto &extension : osvgpu_draw_extension_table)
        if (osvgpu_draw_proc(name, false, extension.bit))
            return device_extension_dependencies_met(physical->instance, extension.name);
    return false;
}
