// Resolve descriptors under sync_lock and keep the buffers pinned for the submission.
static VkResult resolve_graphics_uniforms(VkDevice device, osvgpu_submission &submission,
    const VkRecordedCommand &draw, const VkRecordedCommand *bind)
{
    const auto pipeline = draw.pipeline;
    const bool used = pipeline->uniforms[0].bytes || pipeline->uniforms[1].bytes;
    if (!used) return VK_SUCCESS;
    if (!bind || bind->first_set || bind->descriptor_set_count != 1 ||
        bind->dynamic_offset_count) return VK_ERROR_INITIALIZATION_FAILED;
    auto *set = find_device_descriptor_set(device, bind->descriptor_sets[0]);
    osvgpu_pipeline_set_layout expected{};
    expected.binding_count = pipeline->uniform_layout_count;
    expected.bindings = pipeline->uniform_layout;
    if (!descriptor_set_layout_compatible(expected, set) || set->layout_flags)
        return VK_ERROR_INITIALIZATION_FAILED;
    osvgpu_submission_uniform_draw resolved{};
    resolved.command = &draw;
    for (uint32_t stage = 0; stage < 2; ++stage) {
        const auto &required = pipeline->uniforms[stage];
        if (!required.bytes) continue;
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
            buffer->size > OSVGPU_SPIRV_UNIFORM_MAX_BYTES || buffer->size % 16 ||
            descriptor.offset % OSVGPU_SPIRV_UNIFORM_ALIGNMENT || descriptor.offset >= buffer->size ||
            buffer == draw.source || buffer == draw.draw_indices)
            return VK_ERROR_INITIALIZATION_FAILED;
        const VkDeviceSize remaining = buffer->size - descriptor.offset;
        const VkDeviceSize range = descriptor.range == VK_WHOLE_SIZE ? remaining : descriptor.range;
        if (range > remaining || required.offset > range || required.bytes > range - required.offset)
            return VK_ERROR_INITIALIZATION_FAILED;
        const VkResult pin = pin_submission_buffer(submission, buffer);
        if (pin != VK_SUCCESS) return pin;
        resolved.bindings[stage] = {0, pipeline->uniform_slots[stage],
            static_cast<uint32_t>(descriptor.offset), static_cast<uint32_t>(range)};
        resolved.allocations[stage] = buffer->allocation;
    }
    auto *entry = static_cast<osvgpu_submission_uniform_draw *>(std::malloc(sizeof(resolved)));
    if (!entry) return VK_ERROR_OUT_OF_HOST_MEMORY;
    resolved.next = submission.uniform_draws;
    *entry = resolved;
    submission.uniform_draws = entry;
    return VK_SUCCESS;
}
