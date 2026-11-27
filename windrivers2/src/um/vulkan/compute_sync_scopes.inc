// SPDX-License-Identifier: MIT

static constexpr VkPipelineStageFlags transfer_wait_stages =
    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT | VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT |
    VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
static constexpr VkPipelineStageFlags graphics_shader_stages =
    VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
static constexpr VkPipelineStageFlags depth_test_stages =
    VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
static constexpr VkPipelineStageFlags graphics_stages =
    VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT |
    graphics_shader_stages | depth_test_stages | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
static constexpr VkPipelineStageFlags compute_stages =
    VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;

// The optional tessellation and geometry features are disabled on this device.
static bool wait_scope_valid(VkPipelineStageFlags stages, bool compute, bool graphics)
{
    auto supported = transfer_wait_stages;
    if (compute) supported |= compute_stages;
    if (compute && graphics) supported |= graphics_stages | VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT;
    return stages && !(stages & ~supported);
}

static bool compute_barrier_access_valid(VkAccessFlags access, VkPipelineStageFlags stages,
    bool graphics)
{
    const auto graphics_scope = graphics ? graphics_stages : VkPipelineStageFlags{0};
    if (stages & VK_PIPELINE_STAGE_ALL_COMMANDS_BIT)
        stages |= compute_stages | graphics_scope | VK_PIPELINE_STAGE_TRANSFER_BIT;
    if (stages & VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT)
        stages |= graphics_scope;
    VkAccessFlags allowed = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    if (stages & VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT) allowed |= VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
    if (stages & VK_PIPELINE_STAGE_VERTEX_INPUT_BIT)
        allowed |= VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
    if (stages & (graphics_shader_stages | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT))
        allowed |= VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    if (stages & VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT) allowed |= VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
    if (stages & depth_test_stages)
        allowed |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    if (stages & VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT)
        allowed |= VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    if (stages & VK_PIPELINE_STAGE_TRANSFER_BIT) allowed |= VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    if (stages & VK_PIPELINE_STAGE_HOST_BIT) allowed |= VK_ACCESS_HOST_READ_BIT | VK_ACCESS_HOST_WRITE_BIT;
    return !(access & ~allowed);
}
