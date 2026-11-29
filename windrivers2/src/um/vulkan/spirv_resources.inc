static VkResult resolve_graphics_resources(VkDevice device, osvgpu_submission &submission,
    const VkRecordedCommand &draw, const VkRecordedCommand *bind,
    const osvgpu_graphics_push_state &push)
{
    osvgpu_submission_uniform_draw resolved{};
    resolved.command = &draw;
    VkResult result = snapshot_graphics_push(resolved, draw, push);
    if (result != VK_SUCCESS) return result;
    result = resolve_graphics_uniforms(device, submission, draw, bind, resolved);
    if (result != VK_SUCCESS) return result;
    if (!resolved.bindings[0].range && !resolved.bindings[1].range && !draw.pipeline->draw_ids)
        return VK_SUCCESS;

    auto *entry = static_cast<osvgpu_submission_uniform_draw *>(std::malloc(sizeof(resolved)));
    if (!entry) return VK_ERROR_OUT_OF_HOST_MEMORY;
    resolved.next = submission.uniform_draws;
    *entry = resolved;
    submission.uniform_draws = entry;
    return VK_SUCCESS;
}
