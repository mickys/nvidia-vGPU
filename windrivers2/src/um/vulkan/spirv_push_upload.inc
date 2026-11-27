static osvgpu_submission_staging *allocate_submission_staging(
    osvgpu_submission &submission, VkRecordedCommand *command)
{
    auto *staging = static_cast<osvgpu_submission_staging *>(
        std::calloc(1, sizeof(osvgpu_submission_staging)));
    if (!staging) return nullptr;
    staging->pending = static_cast<osvgpu_pending_staging *>(
        std::calloc(1, sizeof(osvgpu_pending_staging)));
    if (!staging->pending) { std::free(staging); return nullptr; }
    staging->command = command;
    if (submission.tail) submission.tail->next = staging;
    else submission.head = staging;
    submission.tail = staging;
    return staging;
}

// The ordinary staging teardown retains any allocation whose destruction fails.
static VkResult upload_graphics_push(VkDevice device, osvgpu_submission &submission)
{
    for (auto *draw = submission.uniform_draws; draw; draw = draw->next) {
        const auto &uniforms = draw->command->pipeline->uniforms;
        if (!uniforms[0].push_constant && !uniforms[1].push_constant) continue;
        auto *staging = allocate_submission_staging(submission, nullptr);
        if (!staging) return VK_ERROR_OUT_OF_HOST_MEMORY;
        staging->bytes = 4096;
        staging->backing = VirtualAlloc(nullptr, staging->bytes, MEM_RESERVE | MEM_COMMIT,
            PAGE_READWRITE);
        if (!staging->backing) return VK_ERROR_OUT_OF_HOST_MEMORY;
        for (uint32_t stage = 0; stage < 2; ++stage) {
            const auto &binding = draw->bindings[stage];
            if (!uniforms[stage].push_constant) continue;
            std::memcpy(static_cast<uint8_t *>(staging->backing) + binding.offset,
                draw->push_values[stage], binding.range);
        }
        bool owned = false;
        const NTSTATUS status = osvgpu_create_wddm_buffer(device->transfer->backend.device,
            staging->backing, staging->bytes, staging->allocation, owned, transfer_calls(),
            nullptr, 2 * OSVGPU_SPIRV_UNIFORM_ALIGNMENT);
        if (!owned) staging->allocation = 0;
        if (status != STATUS_SUCCESS || !staging->allocation)
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        MemoryBarrier();
        for (uint32_t stage = 0; stage < 2; ++stage)
            if (uniforms[stage].push_constant) draw->allocations[stage] = staging->allocation;
    }
    return VK_SUCCESS;
}
