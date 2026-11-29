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
    if (!index || index + 1 != pass->subpass_count || subpass.input_count > OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS ||
        subpass.color_count != 1) return false;
    uint32_t inputs = 0;
    for (uint32_t slot = 0; slot < subpass.input_count; ++slot) {
        const auto &input = subpass.inputs[slot];
        if (input.attachment == VK_ATTACHMENT_UNUSED) continue;
        if (input.attachment >= pass->attachment_count ||
            input.attachment == subpass.colors[0].attachment ||
            (inputs & (1u << input.attachment)) ||
            (input.layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
             input.layout != VK_IMAGE_LAYOUT_GENERAL) ||
            (subpass.input_aspects && subpass.input_aspects[slot] != VK_IMAGE_ASPECT_COLOR_BIT))
            return false;
        bool written = false;
        for (uint32_t earlier = 0; earlier < index; ++earlier) {
            const auto &producer = pass->subpasses[earlier];
            if (producer.color_count == 1 && producer.colors[0].attachment == input.attachment)
                written = true;
        }
        if (!written) return false;
        inputs |= 1u << input.attachment;
    }
    return true;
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

static bool rgba8_color_subpasses(VkRenderPass pass, bool allow_single)
{
    if (!pass || (!pass->subpass_count ||
            (!allow_single && pass->subpass_count == 1 && pass->subpasses[0].color_count <= 1)) ||
        pass->subpass_count > osvgpu_max_graphics_subpasses ||
        !pass->attachment_count || pass->attachment_count > osvgpu_max_graphics_subpasses)
        return false;
    uint32_t used = 0;
    for (uint32_t i = 0; i < pass->subpass_count; ++i) {
        const auto &subpass = pass->subpasses[i];
        if (subpass.flags || !subpass.color_count || subpass.color_count > osvgpu_graphics_color_slots ||
            !graphics_subpass_inputs_supported(pass, i) ||
            (subpass.depth_stencil && subpass.depth_stencil->attachment != VK_ATTACHMENT_UNUSED))
            return false;
        for (uint32_t slot = 0; slot < subpass.color_count; ++slot) {
            const auto &color = subpass.colors[slot];
            if (color.attachment >= pass->attachment_count ||
                color.layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL ||
                (subpass.resolves && subpass.resolves[slot].attachment != VK_ATTACHMENT_UNUSED))
                return false;
            used |= 1u << color.attachment;
        }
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
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    const bool dynamic = buffer->graphics_inherit.active ? buffer->graphics_inherit.dynamic_rendering :
        buffer->graphics_framebuffer == osvgpu_inherited_target;
    if (pipeline->dynamic_rendering != dynamic ||
        (dynamic && pipeline->rendering_samples != buffer->graphics_rendering_samples))
        return false;
#endif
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
        framebuffer->attachment_count != pass->attachment_count ||
        !graphics_rect_inside(info.renderArea, framebuffer->width, framebuffer->height))
        return false;
    osvgpu_graphics_pass next{};
    next.subpass_count = pass->subpass_count;
    next.framebuffer_layers = framebuffer->layers;
    uint32_t attachment_masks[osvgpu_max_graphics_subpasses]{};
    for (uint32_t i = 0; i < pass->subpass_count; ++i) {
        const auto &subpass = pass->subpasses[i];
        next.view_mask[i] = subpass.view_mask;
        next.color_count[i] = subpass.color_count;
        for (uint32_t slot = 0; slot < subpass.color_count; ++slot) {
            const uint32_t attachment = subpass.colors[slot].attachment;
            next.colors[i][slot] = attachment;
            attachment_masks[attachment] |= next.view_mask[i];
        }
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
        for (uint32_t slot = 0; slot < pass->subpasses[i].input_count; ++slot) {
            const auto &input = pass->subpasses[i].inputs[slot];
            if (input.attachment == VK_ATTACHMENT_UNUSED) continue;
            next.input[i][slot] = input.attachment + 1;
            attachment_masks[input.attachment] |= next.view_mask[i];
            next.input_layout[i][slot] = input.layout;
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
        if (!view || (view->type != VK_IMAGE_VIEW_TYPE_2D &&
                view->type != VK_IMAGE_VIEW_TYPE_2D_ARRAY) ||
            framebuffer->layers > view->range.layerCount ||
            (view->range.layerCount < 32 &&
                (attachment_masks[i] >> view->range.layerCount)) ||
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
        target.base_layer = view->range.baseArrayLayer;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
        target.layer_count = view->range.layerCount;
#endif
        target.initial_layout = description.initialLayout;
        target.final_layout = description.finalLayout;
        target.clear = clear;
        if (clear) target.clear_value = info.pClearValues[i].color;
    }
    state = next;
    framebuffer_id = framebuffer->graphics_id;
    return true;
}

// An ordinary pass uses every framebuffer layer for load/store operations.
// Multiview continues to use the view mask carried by a single record.
template <typename Work>
static void for_color_attachment_layers(VkCommandBuffer buffer, Work work)
{
    const uint32_t base = buffer->graphics_base_layer;
    const uint32_t layers = buffer->graphics_view_mask ? 1u :
        buffer->graphics_pass.framebuffer_layers;
    for (uint32_t layer = 0; layer < layers; ++layer) {
        buffer->graphics_base_layer = base + layer;
        work();
    }
    buffer->graphics_base_layer = base;
}

// A view first used as an input needs the same load operation as a view
// first used as a color output. Record it before the read-layout transition.
static void start_color_attachment(VkCommandBuffer buffer,
    osvgpu_graphics_pass::attachment &target, uint32_t mask)
{
    const uint32_t selected = mask ? mask : 1u;
    const uint32_t first_use = selected & ~target.started_views;
    buffer->graphics_target = target.image;
    buffer->graphics_base_layer = target.base_layer;
    buffer->graphics_view_mask = mask;
    if (!first_use) return;
    target.started_views |= first_use;
    buffer->graphics_view_mask = mask ? first_use : 0;
    for_color_attachment_layers(buffer, [&] {
        record_attachment_layout(buffer, target.initial_layout,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        if (target.clear)
            record_attachment_clear(buffer, buffer->graphics_render_area, target.clear_value);
    });
    buffer->graphics_view_mask = mask;
}

static void start_color_subpass(VkCommandBuffer buffer)
{
    auto &state = buffer->graphics_pass;
    const uint32_t mask = state.view_mask[state.subpass];
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    for (uint32_t slot = 0; slot < OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS; ++slot) {
        const uint32_t binding = state.input[state.subpass][slot];
        if (!binding) continue;
        auto &input = state.attachments[binding - 1];
        start_color_attachment(buffer, input, mask);
        input.read_layout = state.input_layout[state.subpass][slot];
        input.read_views = mask ? mask : 1u;
        for_color_attachment_layers(buffer, [&] {
            record_attachment_layout(buffer, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                input.read_layout);
        });
    }
#endif
    for (uint32_t slot = state.color_count[state.subpass]; slot-- > 0;) {
        const uint32_t index = state.colors[state.subpass][slot];
        start_color_attachment(buffer, state.attachments[index], mask);
    }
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
        const auto &target = state.attachments[i];
        if (!target.started_views) continue;
        buffer->graphics_target = target.image;
        buffer->graphics_base_layer = target.base_layer;
        const bool multiview = state.view_mask[0] != 0;
        uint32_t color_views = target.started_views;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
        if (target.read_views) {
            buffer->graphics_view_mask = multiview ? target.read_views : 0;
            for_color_attachment_layers(buffer, [&] {
                record_attachment_layout(buffer, target.read_layout, target.final_layout);
            });
            color_views &= ~target.read_views;
        }
#endif
        if (color_views) {
            buffer->graphics_view_mask = multiview ? color_views : 0;
            for_color_attachment_layers(buffer, [&] {
                record_attachment_layout(buffer, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    target.final_layout);
            });
        }
    }
    state = {};
    buffer->graphics_target = 0;
    buffer->graphics_view_mask = buffer->graphics_base_layer = 0;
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
    if (!graphics_enabled(device) || !attachment_work_enabled(device)) return false;
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    if (!info.renderPass && device_has_dynamic_rendering(device)) {
        const VkCommandBufferInheritanceRenderingInfo *rendering = nullptr;
        const VkResult walked = walk_create_info_chain(info.pNext, [&](const VkBaseInStructure &node) {
            if (node.sType != VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO)
                return VK_SUCCESS;
            if (rendering) return VK_ERROR_VALIDATION_FAILED;
            rendering = reinterpret_cast<const VkCommandBufferInheritanceRenderingInfo *>(&node);
            return VK_SUCCESS;
        });
        if (walked != VK_SUCCESS || !rendering ||
            !dynamic_rendering_view_mask(device, rendering->viewMask) ||
            (rendering->rasterizationSamples != VK_SAMPLE_COUNT_1_BIT
#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
                && !(rendering->rasterizationSamples == VK_SAMPLE_COUNT_4_BIT &&
                    !rendering->viewMask && (rendering->depthAttachmentFormat != VK_FORMAT_UNDEFINED ||
                        rendering->stencilAttachmentFormat != VK_FORMAT_UNDEFINED) &&
                    device->transfer->backend.rgba8_msaa4)
#endif
            ) ||
            rendering->colorAttachmentCount != 1 || !rendering->pColorAttachmentFormats ||
            rendering->pColorAttachmentFormats[0] != VK_FORMAT_R8G8B8A8_UNORM ||
            !dynamic_depth_signature(device, rendering->depthAttachmentFormat,
                rendering->stencilAttachmentFormat))
            return false;
        out.active = out.dynamic_rendering = true;
        out.rendering_flags = rendering->flags;
        out.rendering_samples = rendering->rasterizationSamples;
        out.subpass_count = 1;
        out.view_mask = rendering->viewMask;
        out.depth_format = rendering->depthAttachmentFormat != VK_FORMAT_UNDEFINED ?
            rendering->depthAttachmentFormat : rendering->stencilAttachmentFormat;
        out.depth = out.depth_format != VK_FORMAT_UNDEFINED;
        // As with render passes, only 1x colour-only or D16 work continues an
        // instance in a secondary: not the D24S8 or 4x profiles.
        if (out.rendering_samples != VK_SAMPLE_COUNT_1_BIT ||
            (out.depth && out.depth_format != VK_FORMAT_D16_UNORM)) {
            out = {};
            return false;
        }
        return true;
    }
#endif
    if (!info.renderPass) return false;
    osvgpu_graphics_inheritance next{};
    next.active = true;
    next.subpass = info.subpass;
    next.framebuffer = info.framebuffer;
    AcquireSRWLockShared(&device->sync_lock);
    const auto pass = find_render_pass(device, info.renderPass);
    bool valid = true;
    if (rgba8_color_subpasses(pass)) {
        next.subpass_count = pass->subpass_count;
        for (uint32_t i = 0; i < pass->subpass_count; ++i) {
            const auto &subpass = pass->subpasses[i];
            next.color_count[i] = subpass.color_count;
            for (uint32_t slot = 0; slot < subpass.color_count; ++slot)
                next.colors[i][slot] = subpass.colors[slot].attachment;
        }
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
    if (valid) {
        const auto &subpass = pass->subpasses[next.subpass];
        next.view_mask = subpass.view_mask;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
        for (uint32_t slot = 0; slot < subpass.input_count; ++slot) {
            const auto &input = subpass.inputs[slot];
            if (input.attachment == VK_ATTACHMENT_UNUSED) continue;
            next.input[slot] = input.attachment + 1;
            next.input_layout[slot] = input.layout;
        }
#endif
    }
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
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    buffer->graphics_rendering_samples = inherit.rendering_samples;
#endif
    buffer->graphics_target = osvgpu_inherited_target;
    buffer->graphics_framebuffer = osvgpu_inherited_target;
    buffer->graphics_depth = inherit.depth ? osvgpu_inherited_target : 0;
    buffer->graphics_depth_format = inherit.depth_format;
    buffer->graphics_msaa4 = inherit.msaa4;
    buffer->graphics_pass.subpass_count =
        inherit.color_count[inherit.subpass] ? inherit.subpass_count : 0;
    buffer->graphics_pass.subpass = inherit.subpass;
    buffer->graphics_pass.color_count[inherit.subpass] = inherit.color_count[inherit.subpass];
    buffer->graphics_view_mask = inherit.view_mask;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    for (uint32_t slot = 0; slot < OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS; ++slot) {
        if (!inherit.input[slot]) continue;
        buffer->graphics_pass.input[inherit.subpass][slot] = inherit.input[slot];
        auto &input = buffer->graphics_pass.attachments[inherit.input[slot] - 1];
        input.image = osvgpu_inherited_target;
        input.read_layout = inherit.input_layout[slot];
    }
#endif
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
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
        if (inherit.dynamic_rendering != (primary->graphics_framebuffer == osvgpu_inherited_target))
            return false;
        if (inherit.dynamic_rendering && (!primary->draw_state ||
            inherit.rendering_samples != primary->graphics_rendering_samples ||
            inherit.rendering_flags != (primary->draw_state->scope.flags &
                ~VkRenderingFlags(VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT))))
            return false;
#endif
        if (!inherit.active || inherit.subpass != pass.subpass ||
            inherit.subpass_count != subpass_count ||
            inherit.view_mask != primary->graphics_view_mask ||
            inherit.depth != (primary->graphics_depth != 0) ||
            (inherit.depth && inherit.depth_format != primary->graphics_depth_format) ||
            inherit.msaa4 != primary->graphics_msaa4)
            return false;
        for (uint32_t s = 0; s < pass.subpass_count; ++s) {
            if (inherit.color_count[s] != pass.color_count[s]) return false;
            for (uint32_t slot = 0; slot < pass.color_count[s]; ++slot)
                if (inherit.colors[s][slot] != pass.colors[s][slot]) return false;
        }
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

#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
static void record_color_outputs(const osvgpu_graphics_pass &pass, VkRecordedCommand &record)
{
    if (!pass.subpass_count) return;
    record.draw_color_count = pass.color_count[pass.subpass];
    for (uint32_t slot = 1; slot < record.draw_color_count; ++slot) {
        const auto &target = pass.attachments[pass.colors[pass.subpass][slot]];
        record.draw_extra_colors[slot - 1] = target.image;
        record.draw_extra_base_layers[slot - 1] = target.base_layer;
    }
}
#endif

// Stores in a primary's execute record what its secondaries inherit.
static void record_pass_execution(VkCommandBuffer primary, VkRecordedCommand &execute)
{
    if (!primary->graphics_target) return;
    execute.draw_image_id = primary->graphics_target;
    execute.draw_framebuffer_id = primary->graphics_framebuffer;
    execute.draw_depth_id = primary->graphics_depth;
    execute.draw_depth_reference_layout = primary->graphics_depth_reference_layout;
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    execute.draw_color_reference_layout = primary->graphics_color_reference_layout;
#endif
    execute.draw_view_mask = primary->graphics_view_mask;
    execute.draw_base_layer = primary->graphics_base_layer;
    execute.draw_depth_base_layer = primary->graphics_depth_base_layer;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    const auto &pass = primary->graphics_pass;
    record_color_outputs(pass, execute);
    if (pass.subpass_count) {
        for (uint32_t slot = 0; slot < OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS; ++slot) {
            if (!pass.input[pass.subpass][slot]) continue;
            const auto &input = pass.attachments[pass.input[pass.subpass][slot] - 1];
            execute.draw_inputs[slot] = {input.image, input.base_layer, input.layer_count, input.read_layout};
        }
    }
#endif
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
    placed.draw_depth_reference_layout = execute.draw_depth_reference_layout;
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    placed.draw_color_reference_layout = execute.draw_color_reference_layout;
#endif
    placed.draw_view_mask = execute.draw_view_mask;
    placed.draw_base_layer = execute.draw_base_layer;
    placed.draw_depth_base_layer = execute.draw_depth_base_layer;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    if (draw.pipeline && execute.draw_color_count > 1) {
        placed.draw_color_count = execute.draw_color_count;
        std::memcpy(placed.draw_extra_colors, execute.draw_extra_colors, sizeof(placed.draw_extra_colors));
        std::memcpy(placed.draw_extra_base_layers, execute.draw_extra_base_layers, sizeof(placed.draw_extra_base_layers));
    }
    if (draw.draw_input_mask)
        std::memcpy(placed.draw_inputs, execute.draw_inputs, sizeof(placed.draw_inputs));
#endif
    auto *scissor = placed.draw_state.scissor;
    const auto *area = execute.draw_state.scissor;
    scissor[0] = std::max(scissor[0], area[0]);
    scissor[1] = std::max(scissor[1], area[1]);
    scissor[2] = std::min(scissor[2], area[2]);
    scissor[3] = std::min(scissor[3], area[3]);
    return placed;
}
