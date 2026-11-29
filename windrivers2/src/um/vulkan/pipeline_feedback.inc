// SPDX-License-Identifier: MIT
// VK_EXT_pipeline_creation_feedback. Included by osvgpu_vulkan_icd.cpp before
// the pipeline creation commands.
//
// Every pipeline is compiled while it is created: there is no application
// pipeline cache hit and no base pipeline acceleration to report. A pipeline's
// feedback is VALID with the time its creation took, in nanoseconds. Stages are
// not timed separately, so each stage entry keeps flags zero, which says that
// there is no feedback for it. A pipeline that a batch did not attempt keeps
// flags zero too.

// The structure in a pipeline create chain, or null. The walk is bounded: a
// chain with a loop is refused elsewhere.
static const VkPipelineCreationFeedbackCreateInfo *find_pipeline_feedback(const void *next)
{
    auto *node = static_cast<const VkBaseInStructure *>(next);
    for (uint32_t i = 0; node && i < 64; ++i, node = node->pNext)
        if (node->sType == VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO)
            return reinterpret_cast<const VkPipelineCreationFeedbackCreateInfo *>(node);
    return nullptr;
}

static void clear_pipeline_feedback(const void *next)
{
    const auto *info = find_pipeline_feedback(next);
    if (!info) return;
    if (info->pPipelineCreationFeedback) *info->pPipelineCreationFeedback = {};
    if (info->pPipelineStageCreationFeedbacks)
        for (uint32_t i = 0; i < info->pipelineStageCreationFeedbackCount; ++i)
            info->pPipelineStageCreationFeedbacks[i] = {};
}

// Times one pipeline from construction to destruction, on whatever path its
// creation leaves by.
struct osvgpu_pipeline_feedback_scope {
    VkPipelineCreationFeedback *out = nullptr;
    LARGE_INTEGER start{};

    osvgpu_pipeline_feedback_scope(bool enabled, const void *next)
    {
        const auto *info = enabled ? find_pipeline_feedback(next) : nullptr;
        if (!info || !info->pPipelineCreationFeedback) return;
        out = info->pPipelineCreationFeedback;
        QueryPerformanceCounter(&start);
    }
    ~osvgpu_pipeline_feedback_scope()
    {
        if (!out) return;
        LARGE_INTEGER end{}, frequency{};
        QueryPerformanceCounter(&end);
        QueryPerformanceFrequency(&frequency);
        const uint64_t ticks = static_cast<uint64_t>(end.QuadPart - start.QuadPart);
        const uint64_t rate = static_cast<uint64_t>(frequency.QuadPart);
        // Split so the product cannot overflow.
        out->duration = ticks / rate * 1000000000ull + ticks % rate * 1000000000ull / rate;
        out->flags = VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT;
    }
    osvgpu_pipeline_feedback_scope(const osvgpu_pipeline_feedback_scope &) = delete;
};
