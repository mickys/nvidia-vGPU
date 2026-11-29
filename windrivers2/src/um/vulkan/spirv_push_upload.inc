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

// One private allocation for each uniform range that is copied, of the padded
// size. VirtualAlloc zeroes it, so the bytes past the range stay zero.
static VkResult prepare_uniform_copies(VkDevice device, osvgpu_submission &submission)
{
    for (auto *draw = submission.uniform_draws; draw; draw = draw->next) {
        for (uint32_t stage = 0; stage < 2; ++stage) {
            if (!draw->copies[stage].bytes) continue;
            const uint32_t width = draw->bindings[stage].range;
            auto *staging = allocate_submission_staging(submission, nullptr);
            if (!staging) return VK_ERROR_OUT_OF_HOST_MEMORY;
            staging->bytes = (width + 4095u) & ~4095u;
            staging->backing = VirtualAlloc(nullptr, staging->bytes, MEM_RESERVE | MEM_COMMIT,
                PAGE_READWRITE);
            if (!staging->backing) return VK_ERROR_OUT_OF_HOST_MEMORY;
            bool owned = false;
            const NTSTATUS status = osvgpu_create_wddm_buffer(device->transfer->backend.device,
                staging->backing, staging->bytes, staging->allocation, owned, transfer_calls(),
                nullptr, width);
            if (!owned) staging->allocation = 0;
            if (status != STATUS_SUCCESS || !staging->allocation)
                return VK_ERROR_OUT_OF_DEVICE_MEMORY;
            draw->allocations[stage] = staging->allocation;
            draw->copies[stage].target = staging->backing;
        }
    }
    return VK_SUCCESS;
}

// At the draw's turn: every earlier packet of the queue has completed, so the
// buffer holds what the draw must see, including GPU writes before it.
static void copy_uniform_ranges(const osvgpu_submission_uniform_draw &draw)
{
    bool copied = false;
    for (uint32_t stage = 0; stage < 2; ++stage) {
        const auto &copy = draw.copies[stage];
        if (!copy.bytes) continue;
        std::memcpy(copy.target, static_cast<const uint8_t *>(copy.source->memory->backing) +
            copy.source->memory_offset + copy.offset, copy.bytes);
        copied = true;
    }
    if (copied) MemoryBarrier();
}

// The ordinary staging teardown retains any allocation whose destruction fails.
static VkResult upload_graphics_push(VkDevice device, osvgpu_submission &submission)
{
    for (auto *draw = submission.uniform_draws; draw; draw = draw->next) {
        const auto &uniforms = draw->command->pipeline->uniforms;
        const bool ids = draw->command->pipeline->draw_ids != 0;
        if (ids) {
            auto *params = allocate_submission_staging(submission, nullptr);
            if (!params) return VK_ERROR_OUT_OF_HOST_MEMORY;
            params->bytes = 4096;
            params->backing = VirtualAlloc(nullptr, params->bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            if (!params->backing) return VK_ERROR_OUT_OF_HOST_MEMORY;
            bool owned = false;
            const NTSTATUS status = osvgpu_create_wddm_buffer(device->transfer->backend.device,
                params->backing, params->bytes, params->allocation, owned, transfer_calls(),
                nullptr, OSVGPU_SPIRV_UNIFORM_ALIGNMENT);
            if (!owned) params->allocation = 0;
            if (status != STATUS_SUCCESS || !params->allocation) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
            MemoryBarrier();
            draw->draw_ids = params->allocation;
            draw->draw_id_backing = params->backing;
        }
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
