// Snapshot layout compatibility by range rather than retaining a handle.
struct osvgpu_graphics_push_state {
    uint8_t values[2][128];
    const osvgpu_graphics_push_layout *layouts[2][32];
};

static constexpr VkShaderStageFlags graphics_push_stages[] = {
    VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_FRAGMENT_BIT
};

static void apply_graphics_push(osvgpu_graphics_push_state &state,
    const VkRecordedCommand &command)
{
    for (uint32_t stage = 0; stage < 2; ++stage) {
        if (!(command.push_stages & graphics_push_stages[stage])) continue;
        std::memcpy(&state.values[stage][command.push_offset], command.push_data,
            command.push_size);
        for (uint32_t word = command.push_offset / 4;
                word < (command.push_offset + command.push_size) / 4; ++word)
            state.layouts[stage][word] = &command.graphics_push_layout;
    }
}

static VkResult snapshot_graphics_push(osvgpu_submission_uniform_draw &resolved,
    const VkRecordedCommand &command, const osvgpu_graphics_push_state &state)
{
    const auto &pipeline = *command.pipeline;
    const auto &layout = pipeline.graphics_push_layout;
    for (uint32_t stage = 0; stage < 2; ++stage) {
        const auto &required = pipeline.uniforms[stage];
        if (!required.bytes || !required.push_constant) continue;
        const uint32_t end = required.offset + required.bytes;
        for (uint32_t word = required.offset / 4; word < (end + 3) / 4; ++word) {
            const auto *written = state.layouts[stage][word];
            if (!written || !graphics_push_layouts_match(*written, layout))
                return VK_ERROR_INITIALIZATION_FAILED;
        }
        std::memcpy(&resolved.push_values[stage][required.offset],
            &state.values[stage][required.offset], required.bytes);
        resolved.bindings[stage] = {0, pipeline.uniform_slots[stage],
            stage * OSVGPU_SPIRV_UNIFORM_ALIGNMENT, end};
    }
    return VK_SUCCESS;
}
