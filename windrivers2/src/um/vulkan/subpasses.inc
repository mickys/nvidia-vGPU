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

static bool graphics_subpass_inputs_supported(VkRenderPass pass, uint32_t index)
{
    const auto &subpass = pass->subpasses[index];
    if (!subpass.input_count) return true;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    // An earlier, distinct RGBA8 color write supplies input attachment zero.
    if (pass->subpass_count != 2 || index != 1 || subpass.input_count != 1 ||
        pass->subpasses[0].color_count != 1 || subpass.color_count != 1)
        return false;
    const auto &input = subpass.inputs[0];
    return input.attachment != VK_ATTACHMENT_UNUSED &&
        input.attachment == pass->subpasses[0].colors[0].attachment &&
        input.attachment != subpass.colors[0].attachment &&
        (input.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
         input.layout == VK_IMAGE_LAYOUT_GENERAL) &&
        (!subpass.input_aspects || subpass.input_aspects[0] == VK_IMAGE_ASPECT_COLOR_BIT);
#else
    return false;
#endif
}

static bool valid_subpass_contents(VkSubpassContents contents)
{
    return contents == VK_SUBPASS_CONTENTS_INLINE ||
        contents == VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS;
}

// False in a primary's subpass whose contents come from secondary buffers.
static bool pass_takes_inline_work(VkCommandBuffer buffer)
{
    return buffer->graphics_contents == VK_SUBPASS_CONTENTS_INLINE;
}

static bool rgba8_color_subpasses(VkRenderPass pass)
{
    if (!pass || pass->subpass_count < 2 ||
        pass->subpass_count > osvgpu_max_graphics_subpasses ||
        !pass->attachment_count || pass->attachment_count > osvgpu_max_graphics_subpasses)
        return false;
    uint32_t used = 0;
    for (uint32_t i = 0; i < pass->subpass_count; ++i) {
        const auto &subpass = pass->subpasses[i];
        if (subpass.flags || !graphics_subpass_inputs_supported(pass, i) || subpass.color_count != 1 ||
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
    if (rgba8_msaa4_subpass(pass))
        return !subpass && device->transfer && device->transfer->backend.rgba8_msaa4;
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
    for (uint32_t i = 0; i < pass->subpass_count; ++i) {
        next.color[i] = pass->subpasses[i].colors[0].attachment;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
        if (pass->subpasses[i].input_count) {
            const auto &input = pass->subpasses[i].inputs[0];
            next.input[i] = input.attachment + 1;
            next.input_layout[i] = input.layout;
        }
#endif
    }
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
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    if (state.input[state.subpass]) {
        auto &input = state.attachments[state.input[state.subpass] - 1];
        input.read_layout = state.input_layout[state.subpass];
        buffer->graphics_target = input.image;
        record_attachment_layout(buffer, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            input.read_layout);
    }
#endif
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
    if (!buffer->graphics_target || buffer->graphics_inherit.active || !state.subpass_count ||
        state.subpass + 1 >= state.subpass_count || !valid_subpass_contents(contents) ||
        (buffer->query_pool && buffer->query_render_target) ||
        buffer->conditional == osvgpu_conditional_in_pass) {
        buffer->bad_command = true;
        return;
    }
    ++state.subpass;
    // The load operation of an attachment's first subpass is the primary's.
    start_color_subpass(buffer);
    buffer->graphics_contents = contents;
}

// The end of a pass with several subpasses. False when it is not one.
static bool end_color_subpasses(VkCommandBuffer buffer)
{
    auto &state = buffer->graphics_pass;
    if (!state.subpass_count) return false;
    if (state.subpass + 1 != state.subpass_count) buffer->bad_command = true;
    for (uint32_t i = 0; i < osvgpu_max_graphics_subpasses; ++i) {
        if (!(state.started & (1u << i))) continue;
        const auto &target = state.attachments[i];
        buffer->graphics_target = target.image;
        VkImageLayout last_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
        if (target.read_layout) last_layout = target.read_layout;
#endif
        record_attachment_layout(buffer, last_layout, target.final_layout);
    }
    state = {};
    buffer->graphics_target = 0;
    return true;
}

// ------------------------------------------ secondary buffers inside a pass ---
//
// A secondary recorded with VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT
// holds draws and attachment clears for one subpass without knowing their
// target: the framebuffer of its inheritance info may be null, and one
// recording may execute with several framebuffers. Its records name
// osvgpu_inherited_target. The primary's execute record holds the target and
// the render area, and submission applies them to a copy of each draw
// (inherited_draw).

static bool graphics_inheritance(VkDevice device,
    const VkCommandBufferInheritanceInfo &info, osvgpu_graphics_inheritance &out)
{
    if (!graphics_enabled(device) || !attachment_work_enabled(device) || !info.renderPass)
        return false;
    osvgpu_graphics_inheritance next{};
    next.active = true;
    next.subpass = info.subpass;
    next.framebuffer = info.framebuffer;
    AcquireSRWLockShared(&device->sync_lock);
    const auto pass = find_render_pass(device, info.renderPass);
    bool valid = true;
    if (rgba8_color_subpasses(pass)) {
        next.subpass_count = pass->subpass_count;
        for (uint32_t i = 0; i < pass->subpass_count; ++i)
            next.color[i] = pass->subpasses[i].colors[0].attachment;
    } else if (rgba8_subpass(pass)) {
        next.subpass_count = 1;
    } else if (rgba8_subpass(pass, true) && pass->attachment_count == 2 &&
        pass->attachments[0].samples == VK_SAMPLE_COUNT_1_BIT &&
        pass->attachments[1].format == VK_FORMAT_D16_UNORM &&
        pass->attachments[1].samples == VK_SAMPLE_COUNT_1_BIT &&
        device->transfer->backend.spirv_depth_draw) {
        // Only the 1x D16 depth pass: not the D24S8 or 4x ones.
        next.subpass_count = 1;
        next.depth = true;
        next.depth_format = VK_FORMAT_D16_UNORM;
    } else {
        valid = false;
    }
    valid = valid && next.subpass < next.subpass_count;
    if (valid && info.framebuffer) {
        const auto framebuffer = find_framebuffer(device, info.framebuffer);
        valid = framebuffer && framebuffer->graphics_id &&
            framebuffer->graphics_depth == next.depth &&
            framebuffer->attachment_count == pass->attachment_count;
    }
    ReleaseSRWLockShared(&device->sync_lock);
    if (valid) out = next;
    return valid;
}

static void start_inherited_recording(VkCommandBuffer buffer,
    const osvgpu_graphics_inheritance &inherit)
{
    buffer->graphics_inherit = inherit;
    buffer->graphics_target = osvgpu_inherited_target;
    buffer->graphics_framebuffer = osvgpu_inherited_target;
    buffer->graphics_depth = inherit.depth ? osvgpu_inherited_target : 0;
    buffer->graphics_depth_format = inherit.depth_format;
    buffer->graphics_pass.subpass_count =
        inherit.subpass_count > 1 ? inherit.subpass_count : 0;
    buffer->graphics_pass.subpass = inherit.subpass;
    // Submission clips every draw to the executing primary's render area.
    buffer->graphics_render_area = {{0, 0}, {INT32_MAX, INT32_MAX}};
}

// Before vkEndCommandBuffer's own checks. Such a buffer may hold only binds,
// push data, draws and attachment clears; queries, barriers and conditional
// rendering blocks inside it are not supported.
static void finish_inherited_recording(VkCommandBuffer buffer)
{
    if (!buffer->graphics_inherit.active) return;
    for (auto *command = buffer->commands; command; command = command->next) {
        switch (command->type) {
        case osvgpu_recorded_command_type::bind_pipeline:
        case osvgpu_recorded_command_type::bind_descriptor_sets:
        case osvgpu_recorded_command_type::bind_descriptor_buffers:
        case osvgpu_recorded_command_type::set_descriptor_buffer_offsets:
        case osvgpu_recorded_command_type::push_constants:
        case osvgpu_recorded_command_type::push_descriptor_set:
        case osvgpu_recorded_command_type::draw:
            break;
        default:
            buffer->bad_command = true;
        }
    }
    buffer->graphics_target = 0;
    buffer->graphics_depth = 0;
    buffer->graphics_depth_format = VK_FORMAT_UNDEFINED;
    buffer->graphics_pass = {};
}

// Inside a pass, vkCmdExecuteCommands needs secondary contents and secondaries
// that continue this subpass. Outside one, no secondary may continue a pass.
// The caller has checked that every secondary is executable.
static bool admit_pass_execution(VkCommandBuffer primary, uint32_t count,
    const VkCommandBuffer *secondaries)
{
    if (!primary->graphics_target) {
        for (uint32_t i = 0; i < count; ++i)
            if (secondaries[i]->graphics_inherit.active) return false;
        return true;
    }
    // The inheritedQueries feature is not offered.
    // No secondary continues a 4x pass.
    if (primary->graphics_contents != VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS ||
        primary->graphics_msaa4 || primary->query_pool)
        return false;
    const auto &pass = primary->graphics_pass;
    const uint32_t subpass_count = pass.subpass_count ? pass.subpass_count : 1;
    osvgpu_spirv_draw area{};
    graphics_scissor(primary->graphics_render_area, area);
    for (uint32_t i = 0; i < count; ++i) {
        const auto &inherit = secondaries[i]->graphics_inherit;
        if (!inherit.active || inherit.subpass != pass.subpass ||
            inherit.subpass_count != subpass_count ||
            inherit.depth != (primary->graphics_depth != 0) ||
            (inherit.depth && inherit.depth_format != primary->graphics_depth_format))
            return false;
        for (uint32_t s = 0; s < pass.subpass_count; ++s)
            if (inherit.color[s] != pass.color[s]) return false;
        if (inherit.framebuffer) {
            AcquireSRWLockShared(&primary->owner->sync_lock);
            const auto framebuffer = find_framebuffer(primary->owner, inherit.framebuffer);
            const bool same = framebuffer &&
                framebuffer->graphics_id == primary->graphics_framebuffer;
            ReleaseSRWLockShared(&primary->owner->sync_lock);
            if (!same) return false;
        }
        // An attachment clear (a record without a pipeline) must lie in the
        // render area: its rectangle could not be checked while recording.
        for (auto *command = secondaries[i]->commands; command; command = command->next) {
            if (command->type != osvgpu_recorded_command_type::draw || command->pipeline)
                continue;
            const auto *rect = command->draw_state.scissor;
            if (rect[0] < area.scissor[0] || rect[1] < area.scissor[1] ||
                rect[2] > area.scissor[2] || rect[3] > area.scissor[3])
                return false;
        }
    }
    return true;
}

// Stores in a primary's execute record what its secondaries inherit.
static void record_pass_execution(VkCommandBuffer primary, VkRecordedCommand &execute)
{
    if (!primary->graphics_target) return;
    execute.draw_image_id = primary->graphics_target;
    execute.draw_framebuffer_id = primary->graphics_framebuffer;
    execute.draw_depth_id = primary->graphics_depth;
    graphics_scissor(primary->graphics_render_area, execute.draw_state);
    primary->graphics_drew = true;
}

// A draw or clear of a secondary that continues a pass, as the primary's
// execute record places it.
static VkRecordedCommand inherited_draw(const VkRecordedCommand &draw,
    const VkRecordedCommand &execute)
{
    VkRecordedCommand placed = draw;
    placed.draw_image_id = execute.draw_image_id;
    placed.draw_framebuffer_id = execute.draw_framebuffer_id;
    placed.draw_depth_id = execute.draw_depth_id;
    auto *scissor = placed.draw_state.scissor;
    const auto *area = execute.draw_state.scissor;
    scissor[0] = std::max(scissor[0], area[0]);
    scissor[1] = std::max(scissor[1], area[1]);
    scissor[2] = std::min(scissor[2], area[2]);
    scissor[3] = std::min(scissor[3], area[3]);
    return placed;
}
