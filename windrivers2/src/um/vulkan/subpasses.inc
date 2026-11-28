// SPDX-License-Identifier: MIT
// Render passes with several subpasses on the WDDM graphics path. Included by
// spirv_graphics.inc.
//
// The profile: two to eight subpasses, each with exactly one RGBA8 color
// attachment and no input, resolve or depth/stencil attachment. Subpasses may
// share an attachment. The ICD submits one packet for each clear and draw and
// waits for it, so every subpass dependency is already satisfied when the next
// packet starts: no GPU command is needed between subpasses.
//
// A load operation runs when the first subpass that uses the attachment begins.
// Every attachment stays in the color attachment layout until the pass ends.

static bool rgba8_color_subpasses(VkRenderPass pass)
{
    if (!pass || pass->subpass_count < 2 ||
        pass->subpass_count > osvgpu_max_graphics_subpasses ||
        !pass->attachment_count || pass->attachment_count > osvgpu_max_graphics_subpasses)
        return false;
    uint32_t used = 0;
    for (uint32_t i = 0; i < pass->subpass_count; ++i) {
        const auto &subpass = pass->subpasses[i];
        if (subpass.flags || subpass.input_count || subpass.color_count != 1 ||
            subpass.colors[0].attachment == VK_ATTACHMENT_UNUSED ||
            subpass.colors[0].layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL ||
            (subpass.resolves && subpass.resolves[0].attachment != VK_ATTACHMENT_UNUSED) ||
            (subpass.depth_stencil &&
                subpass.depth_stencil->attachment != VK_ATTACHMENT_UNUSED))
            return false;
        used |= 1u << subpass.colors[0].attachment;
    }
    // An attachment that no subpass uses is not part of the profile.
    if (used != (1u << pass->attachment_count) - 1) return false;
    for (uint32_t i = 0; i < pass->attachment_count; ++i)
        if (pass->attachments[i].flags ||
            pass->attachments[i].format != VK_FORMAT_R8G8B8A8_UNORM ||
            pass->attachments[i].samples != VK_SAMPLE_COUNT_1_BIT)
            return false;
    return true;
}

// Whether a graphics pipeline may name this subpass of a color-only pass.
static bool graphics_color_subpass(VkDevice device, VkRenderPass pass, uint32_t subpass)
{
    if (rgba8_subpass(pass)) return !subpass;
    return attachment_work_enabled(device) && rgba8_color_subpasses(pass) &&
        subpass < pass->subpass_count;
}

// Whether a pipeline was created for the current subpass of a compatible pass.
static bool graphics_pipeline_in_subpass(VkCommandBuffer buffer, VkPipeline pipeline)
{
    const auto &state = buffer->graphics_pass;
    return pipeline->subpass_count == (state.subpass_count ? state.subpass_count : 1u) &&
        pipeline->subpass == state.subpass;
}

// Caller holds sync_lock. Fills "state" or returns false and leaves it alone.
static bool color_subpasses_targets(VkDevice device, VkRenderPass pass,
    const VkRenderPassBeginInfo &info, osvgpu_graphics_pass &state, uint64_t &framebuffer_id)
{
    const auto framebuffer = find_framebuffer(device, info.framebuffer);
    if (!framebuffer || !framebuffer->graphics_id || framebuffer->graphics_depth ||
        framebuffer->layers != 1 || framebuffer->attachment_count != pass->attachment_count ||
        !graphics_rect_inside(info.renderArea, framebuffer->width, framebuffer->height))
        return false;
    osvgpu_graphics_pass next{};
    next.subpass_count = pass->subpass_count;
    for (uint32_t i = 0; i < pass->subpass_count; ++i)
        next.color[i] = pass->subpasses[i].colors[0].attachment;
    const auto color_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    for (uint32_t i = 0; i < pass->attachment_count; ++i) {
        const auto &description = pass->attachments[i];
        const bool clear = description.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR;
        const bool load = description.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD;
        if ((!clear && !load) || description.storeOp != VK_ATTACHMENT_STORE_OP_STORE ||
            (description.initialLayout != VK_IMAGE_LAYOUT_UNDEFINED &&
                description.initialLayout != color_layout &&
                description.initialLayout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) ||
            (load && description.initialLayout == VK_IMAGE_LAYOUT_UNDEFINED) ||
            (description.finalLayout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL &&
                description.finalLayout != color_layout) ||
            (clear && (i >= info.clearValueCount || !info.pClearValues)))
            return false;
        const auto view = find_live_image_view(device, framebuffer->attachments[i]);
        if (!view || view->type != VK_IMAGE_VIEW_TYPE_2D ||
            view->format != VK_FORMAT_R8G8B8A8_UNORM)
            return false;
        const auto image = view->image;
        if (!image->live || image->destroy_requested || !image->graphics_id ||
            !(image->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
            framebuffer->width > image->extent.width ||
            framebuffer->height > image->extent.height)
            return false;
        // Two attachments in one image would need aliasing rules.
        for (uint32_t j = 0; j < i; ++j)
            if (next.attachments[j].image == image->graphics_id) return false;
        auto &target = next.attachments[i];
        target.image = image->graphics_id;
        target.initial_layout = description.initialLayout;
        target.final_layout = description.finalLayout;
        target.clear = clear;
        if (clear) target.clear_value = info.pClearValues[i].color;
    }
    state = next;
    framebuffer_id = framebuffer->graphics_id;
    return true;
}

// Makes the current subpass's attachment the draw target and, on its first use,
// records its layout transition and load operation.
static void start_color_subpass(VkCommandBuffer buffer)
{
    auto &state = buffer->graphics_pass;
    const uint32_t index = state.color[state.subpass];
    const auto &target = state.attachments[index];
    buffer->graphics_target = target.image;
    if (state.started & (1u << index)) return;
    state.started |= 1u << index;
    record_attachment_layout(buffer, target.initial_layout,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    if (target.clear)
        record_attachment_clear(buffer, buffer->graphics_render_area, target.clear_value);
}

static VKAPI_ATTR void VKAPI_CALL spirv_cmd_next_subpass(VkCommandBuffer buffer,
    VkSubpassContents contents)
{
    if (!command_buffer_recording(buffer)) return;
    auto &state = buffer->graphics_pass;
    // An occlusion query and a conditional rendering block end in the subpass
    // they began in.
    if (!buffer->graphics_target || !state.subpass_count ||
        state.subpass + 1 >= state.subpass_count || contents != VK_SUBPASS_CONTENTS_INLINE ||
        (buffer->query_pool && buffer->query_render_target) ||
        buffer->conditional == osvgpu_conditional_in_pass) {
        buffer->bad_command = true;
        return;
    }
    ++state.subpass;
    start_color_subpass(buffer);
}

// The end of a pass with several subpasses. False when it is not one.
static bool end_color_subpasses(VkCommandBuffer buffer)
{
    auto &state = buffer->graphics_pass;
    if (!state.subpass_count) return false;
    if (state.subpass + 1 != state.subpass_count) buffer->bad_command = true;
    for (uint32_t i = 0; i < osvgpu_max_graphics_subpasses; ++i) {
        if (!(state.started & (1u << i))) continue;
        buffer->graphics_target = state.attachments[i].image;
        record_attachment_layout(buffer, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            state.attachments[i].final_layout);
    }
    state = {};
    buffer->graphics_target = 0;
    return true;
}
