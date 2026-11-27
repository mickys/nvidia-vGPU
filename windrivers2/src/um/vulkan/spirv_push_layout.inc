static bool copy_graphics_push_layout(osvgpu_graphics_push_layout &out,
    const VkPipelineLayout_T &layout)
{
    if (layout.push_constant_range_count > osvgpu_max_push_ranges) return false;
    out.count = layout.push_constant_range_count;
    for (uint32_t i = 0; i < out.count; ++i)
        out.ranges[i] = layout.push_constant_ranges[i];
    std::sort(out.ranges, out.ranges + out.count,
        [](const VkPushConstantRange &a, const VkPushConstantRange &b) {
            return a.stageFlags < b.stageFlags;
        });
    return true;
}

static bool graphics_push_layouts_match(const osvgpu_graphics_push_layout &a,
    const osvgpu_graphics_push_layout &b)
{
    if (a.count != b.count) return false;
    for (uint32_t i = 0; i < a.count; ++i) {
        if (a.ranges[i].stageFlags != b.ranges[i].stageFlags ||
            a.ranges[i].offset != b.ranges[i].offset ||
            a.ranges[i].size != b.ranges[i].size)
            return false;
    }
    return true;
}
