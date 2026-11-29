// The set 0 a draw reads: bound or pushed, compatible with the pipeline's set
// layout and push constant ranges. `view` is a copy of it without layout flags,
// sharing its payloads. The caller holds sync_lock.
static VkResult graphics_set_zero(VkDevice device, const VkRecordedCommand &draw,
    const VkRecordedCommand *bind, VkDescriptorSet_T &view)
{
    const auto pipeline = draw.pipeline;
    if (!bind) return VK_ERROR_INITIALIZATION_FAILED;
    bool pushed = false;
    auto *set = recorded_set_zero(device, *bind, pushed);
    if (!set || pushed != pipeline->push_descriptor_layout)
        return VK_ERROR_INITIALIZATION_FAILED;
    const auto layout = find_pipeline_layout(device, bind->pipeline_layout);
    if (!layout || layout->generation != bind->descriptor_layout_generation)
        return VK_ERROR_INITIALIZATION_FAILED;
    osvgpu_graphics_push_layout push_layout{};
    copy_graphics_push_layout(push_layout, *layout);
    if (!graphics_push_layouts_match(push_layout, pipeline->graphics_push_layout))
        return VK_ERROR_INITIALIZATION_FAILED;
    osvgpu_pipeline_set_layout expected{};
    expected.binding_count = pipeline->uniform_layout_count;
    expected.bindings = pipeline->uniform_layout;
    // The comparison below is for allocated sets, which have no layout flags.
    view = *set;
    view.layout_flags = 0;
    if (!descriptor_set_layout_compatible(expected, &view))
        return VK_ERROR_INITIALIZATION_FAILED;
    return VK_SUCCESS;
}

// Resolve descriptors under sync_lock and keep the buffers pinned for the submission.
static VkResult resolve_graphics_uniforms(VkDevice device, osvgpu_submission &submission,
    const VkRecordedCommand &draw, const VkRecordedCommand *bind,
    osvgpu_submission_uniform_draw &resolved)
{
    const auto pipeline = draw.pipeline;
    const auto &vertex = pipeline->uniforms[0];
    const auto &fragment = pipeline->uniforms[1];
    const bool used = (vertex.bytes && !vertex.push_constant) ||
        (fragment.bytes && !fragment.push_constant);
    if (!used) return VK_SUCCESS;
    VkDescriptorSet_T view{};
    const VkResult compatible = graphics_set_zero(device, draw, bind, view);
    if (compatible != VK_SUCCESS) return compatible;
    VkDescriptorSet set = &view;
    for (uint32_t stage = 0; stage < 2; ++stage) {
        const auto &required = pipeline->uniforms[stage];
        if (!required.bytes || required.push_constant) continue;
        uint64_t index = 0;
        if (!descriptor_payload_index(set, required.binding, 0, index) || index >= set->payload_count)
            return VK_ERROR_INITIALIZATION_FAILED;
        const auto &payload = set->payloads[index];
        const auto &descriptor = payload.buffer;
        auto *buffer = device->owned_buffers;
        while (buffer && buffer != descriptor.buffer) buffer = buffer->next;
        if (!buffer || !payload.buffer_generation || buffer->generation != payload.buffer_generation ||
            !buffer->live || buffer->destroy_requested || buffer->destroying ||
            !buffer->memory || buffer->memory->freed || !buffer->allocation ||
            !(buffer->usage & VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT) ||
            descriptor.offset % OSVGPU_SPIRV_UNIFORM_ALIGNMENT || descriptor.offset >= buffer->size)
            return VK_ERROR_INITIALIZATION_FAILED;
        const VkDeviceSize remaining = buffer->size - descriptor.offset;
        const VkDeviceSize range = descriptor.range == VK_WHOLE_SIZE ? remaining : descriptor.range;
        // The reported maxUniformBufferRange bounds the range, not the buffer.
        if (range > remaining || range > OSVGPU_SPIRV_UNIFORM_MAX_BYTES ||
            required.offset > range || required.bytes > range - required.offset)
            return VK_ERROR_INITIALIZATION_FAILED;
        const VkResult pin = pin_submission_buffer(submission, buffer);
        if (pin != VK_SUCCESS) return pin;
        // The miniport binds a buffer in place when its size is at most the
        // range limit and in 16-byte units, and it has its own place in the
        // draw's allocation list. A range that ends inside such a unit, and
        // every other buffer, gets a copy of exactly the range, padded with
        // zeros to the unit.
        if (buffer->size <= OSVGPU_SPIRV_UNIFORM_MAX_BYTES && !(buffer->size % 16) &&
            !(range % 16) && ((pipeline->per_instance || pipeline->draw_ids) ||
                (buffer != draw.source && buffer != draw.draw_indices))) {
            resolved.bindings[stage] = {0, pipeline->uniform_slots[stage],
                static_cast<uint32_t>(descriptor.offset), static_cast<uint32_t>(range)};
            resolved.allocations[stage] = buffer->allocation;
        } else {
            if (!buffer->memory->backing) return VK_ERROR_INITIALIZATION_FAILED;
            resolved.bindings[stage] = {0, pipeline->uniform_slots[stage], 0,
                static_cast<uint32_t>((range + 15) & ~VkDeviceSize{15})};
            resolved.copies[stage] = {buffer, descriptor.offset, static_cast<uint32_t>(range),
                nullptr};
        }
    }
    return VK_SUCCESS;
}
