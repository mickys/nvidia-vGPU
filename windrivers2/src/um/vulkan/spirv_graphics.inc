static bool attachment_work_enabled(VkDevice device)
{
    return graphics_enabled(device) && device->transfer->backend.spirv_attachment_work;
}

static bool graphics_color_subpass(VkDevice device, VkRenderPass pass, uint32_t subpass); // subpasses.inc

static uint32_t graphics_float_bits(float value)
{
    uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static bool graphics_viewport_axis(float origin, float size, double lowest, double highest)
{
    // Whether [origin, origin + size], with size >= 0, lies in the bounds.
    // Subtract the larger operand from the bound. This also catches an
    // arbitrarily small positive operand when the larger equals the bound.
    return origin >= lowest && origin <= highest &&
        double(std::min(origin, size)) <= highest - std::max(origin, size);
}

// What the device and miniport let a viewport be.
struct osvgpu_viewport_rules {
    bool negative_height; // VK_KHR_maintenance1: height may be zero or negative.
    bool depth_range;     // The raster profile: any minDepth and maxDepth.
    bool large_bounds;    // Large render targets: viewportBoundsRange is [-2d, 2d - 1].
};

static osvgpu_viewport_rules graphics_viewport_rules(VkDevice device, bool raster)
{
    return {raster && (device->maintenance1_enabled ||
        osvgpu_device_api_version >= VK_API_VERSION_1_1), raster,
        device->transfer && device->transfer->backend.spirv_extended &&
        device->transfer->backend.large_render_target};
}

// Every viewport that is valid for the device within the reported limits. A
// zero height leaves a zero Y scale, which produces no fragments.
static bool graphics_viewport(const VkViewport &vp, VkExtent3D extent,
    const osvgpu_viewport_rules &rules, osvgpu_spirv_draw &state, osvgpu_depth_range &depth)
{
    // The reported viewport coordinate bounds are shared by both axes.
    const double lowest = rules.large_bounds ? -2.0 * extent.width : 0.0;
    const double highest = rules.large_bounds ? 2.0 * extent.width - 1 : extent.width;
    const float tall = std::fabs(vp.height);
    if (!(vp.width > 0) || vp.width > extent.width || !(tall <= extent.height) ||
        !graphics_viewport_axis(vp.x, vp.width, lowest, highest))
        return false;
    if (vp.height > 0) {
        if (!graphics_viewport_axis(vp.y, vp.height, lowest, highest)) return false;
    } else if (!rules.negative_height ||
        // [y + height, y] in the bounds, seen with the axis reversed.
        !graphics_viewport_axis(-vp.y, tall, -highest, -lowest)) {
        return false;
    }
    if (rules.depth_range ?
            !(vp.minDepth >= 0 && vp.minDepth <= 1 && vp.maxDepth >= 0 && vp.maxDepth <= 1) :
            vp.minDepth != 0 || vp.maxDepth != 1)
        return false;
    // Adding zero turns a negative zero into zero.
    const float near_depth = vp.minDepth + 0.0f, far_depth = vp.maxDepth + 0.0f;
    state.scale[0] = graphics_float_bits(vp.width / 2);
    state.scale[1] = graphics_float_bits(vp.height / 2);
    state.scale[2] = graphics_float_bits(far_depth - near_depth);
    state.offset[0] = graphics_float_bits(vp.x + vp.width / 2);
    state.offset[1] = graphics_float_bits(vp.y + vp.height / 2);
    state.offset[2] = graphics_float_bits(near_depth);
    depth = {graphics_float_bits(std::min(near_depth, far_depth)),
        graphics_float_bits(std::max(near_depth, far_depth))};
    return true;
}

// Whether the transform is the one the operations without raster state have.
static bool graphics_fixed_transform(const osvgpu_spirv_draw &state)
{
    return !(state.scale[1] & 0x80000000u) && state.scale[2] == graphics_float_bits(1) &&
        !state.offset[2];
}

static bool graphics_scissor(const VkRect2D &sc, osvgpu_spirv_draw &state)
{
    const auto right = uint64_t(sc.offset.x) + sc.extent.width;
    const auto bottom = uint64_t(sc.offset.y) + sc.extent.height;
    if (sc.offset.x < 0 || sc.offset.y < 0 || right > INT32_MAX || bottom > INT32_MAX)
        return false;
    state.scissor[0] = sc.offset.x;
    state.scissor[1] = sc.offset.y;
    state.scissor[2] = static_cast<int32_t>(right);
    state.scissor[3] = static_cast<int32_t>(bottom);
    return true;
}

static bool graphics_pipeline_state(const VkGraphicsPipelineCreateInfo &info,
    bool extended, const osvgpu_pipeline_gates &gates,
    const osvgpu_viewport_rules &viewport_rules, osvgpu_wddm_spirv_draw &packet,
    bool &dynamic_viewport, bool &dynamic_scissor, osvgpu_pipeline_raster &fixed,
    bool restrict_draws, uint32_t restriction_enabled, osvgpu_pipeline_fragment_state &fragment,
    bool instancing = false, bool msaa4 = false, bool vertex_index_draw = false)
{
    const auto *v = info.pVertexInputState;
    const bool no_fetch = v && vertex_index_draw && !v->vertexBindingDescriptionCount && !v->vertexAttributeDescriptionCount;
    const auto *i = info.pInputAssemblyState;
    const auto *p = info.pViewportState;
    const auto *r = info.pRasterizationState;
    const auto *m = info.pMultisampleState;
    const auto *b = info.pColorBlendState;
    const bool raster = gates.raster;
    // create_spirv_pipeline judges the subpass against the render pass.
    // Shader admission excludes tessellation stages, so the tessellation
    // state is ignored even when the application supplies a pointer.
    if (!skip_create_info_chain(info.pNext) || info.subpass >= osvgpu_max_graphics_subpasses ||
        !v || !skip_create_info_chain(v->pNext) || v->flags || (!no_fetch && (v->vertexBindingDescriptionCount != 1 ||
        v->vertexAttributeDescriptionCount != 1 || !v->pVertexBindingDescriptions || !v->pVertexAttributeDescriptions)) || !i || !skip_create_info_chain(i->pNext) || i->flags ||
        !r || !skip_create_info_chain(r->pNext) || r->flags || r->depthClampEnable)
        return false;
    // Without the output state profile this state is fixed.
    // Without a depth attachment depth bias has nothing to change. A D16 draw
    // applies it, which needs the miniport's depth bias capability.
    if (!gates.output && (i->primitiveRestartEnable || r->rasterizerDiscardEnable ||
            r->polygonMode != VK_POLYGON_MODE_FILL ||
            (r->depthBiasEnable && !raster && !gates.depth_bias) ||
            !b || b->flags || b->logicOpEnable ||
            b->attachmentCount != 1 || !b->pAttachments || b->pAttachments[0].blendEnable))
        return false;
    fixed.output = output_default_pipeline();
    raster_depth_bias_values(*r, fixed);
    if ((info.pDynamicState && !extended) ||
        !raster_dynamic_states(info, gates, dynamic_viewport, dynamic_scissor, fixed,
            restriction_enabled, fragment) ||
        !raster_pipeline_values(*i, *r, raster, fixed) ||
        (gates.output && !output_pipeline_values(info, gates, fixed)))
        return false;
    // A dynamic line width makes the static one ignored. Without wideLines a
    // static width is one.
    if (!fixed.is_dynamic(OSVGPU_DYN_LINE_WIDTH) && r->lineWidth != 1.0f) return false;
    // Static rasterizer discard: the viewport, multisample and colour blend
    // state are ignored and a fragment shader is optional.
    const bool discard = fixed.output.discard;
    if (info.stageCount != 2 && !(discard && info.stageCount == 1)) return false;
    if (!discard && (!p || !skip_create_info_chain(p->pNext) || p->flags || !m || !skip_create_info_chain(m->pNext) || m->flags ||
            (m->rasterizationSamples != VK_SAMPLE_COUNT_1_BIT &&
                !(msaa4 && m->rasterizationSamples == VK_SAMPLE_COUNT_4_BIT)) ||
            m->sampleShadingEnable ||
            m->alphaToCoverageEnable || m->alphaToOneEnable))
        return false;
    if (!discard && (gates.features & osvgpu_output_depth_clip_control)) {
        if (walk_create_info_chain(p->pNext, [&](const VkBaseInStructure &node) {
                if (node.sType != VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT)
                    return VK_SUCCESS;
                const auto &clip = reinterpret_cast<
                    const VkPipelineViewportDepthClipControlCreateInfoEXT &>(node);
                if (clip.negativeOneToOne > VK_TRUE) return VK_ERROR_FEATURE_NOT_PRESENT;
                fixed.output.negative_one_to_one = clip.negativeOneToOne == VK_TRUE;
                return VK_SUCCESS;
            }) != VK_SUCCESS)
            return false;
    }
    // Raster state treats zero stride as coincident vertices for an actual
    // attribute. A generated-position draw never fetches an attribute.
    packet.state.stride = fixed.stride = 16;
    if (!no_fetch) {
        const auto &binding = v->pVertexBindingDescriptions[0];
        const auto &attr = v->pVertexAttributeDescriptions[0];
        // A static stride up to maxVertexInputBindingStride makes a legal pipeline;
        // its alignment matters only to a draw.
        if (binding.binding || (!fixed.is_dynamic(osvgpu_raster_binding_stride) &&
                (raster ? binding.stride > 16 : binding.stride != 16)) ||
            (binding.inputRate != VK_VERTEX_INPUT_RATE_VERTEX &&
                (!instancing || binding.inputRate != VK_VERTEX_INPUT_RATE_INSTANCE)) ||
            attr.binding || attr.location || attr.offset || attr.format != VK_FORMAT_R32G32B32A32_SFLOAT)
            return false;
        fixed.stride = binding.stride;
    }
    if (discard) return true;
    if (!restriction_pipeline_state(info, restriction_enabled, restrict_draws,
            gates.output, fragment)) return false;
    // A count that is dynamic must be zero in the create info.
    if (p->viewportCount != (fixed.is_dynamic(OSVGPU_DYN_VIEWPORT_COUNT) ? 0u : 1u) ||
        p->scissorCount != (fixed.is_dynamic(OSVGPU_DYN_SCISSOR_COUNT) ? 0u : 1u))
        return false;
    const auto extent = graphics_color_extent(extended, viewport_rules.large_bounds);
    if ((!dynamic_viewport && (!p->pViewports || !graphics_viewport(p->pViewports[0], extent,
            viewport_rules, packet.state, fixed.depth))) ||
        (!dynamic_scissor && (!p->pScissors || !graphics_scissor(p->pScissors[0], packet.state))))
        return false;
    if (!extended && (packet.state.scissor[2] > static_cast<int32_t>(extent.width) ||
        packet.state.scissor[3] > static_cast<int32_t>(extent.height) ||
        packet.state.scissor[0] == packet.state.scissor[2] ||
        packet.state.scissor[1] == packet.state.scissor[3]))
        return false;
    return true;
}

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" bool osvgpu_vulkan_fixture_graphics_pipeline_state(const VkGraphicsPipelineCreateInfo &info)
{
    osvgpu_wddm_spirv_draw packet{};
    bool dynamic_viewport = false, dynamic_scissor = false;
    osvgpu_pipeline_fragment_state fragment{};
    osvgpu_pipeline_raster fixed{};
    return !info.flags && graphics_pipeline_state(info, true, {}, {}, packet, dynamic_viewport, dynamic_scissor, fixed, false, 0, fragment);
}
#endif

static NTSTATUS upload_graphics_program(VkDevice device, const osvgpu_compiled_program &program,
    osvgpu_pending_staging *&storage)
{
    VkDeviceSize bytes;
    if (!round_buffer_requirements(uint64_t{OSVGPU_SHADER_HEADER_BYTES} + program.code_bytes, bytes))
        return STATUS_INVALID_PARAMETER;
    storage = static_cast<osvgpu_pending_staging *>(std::calloc(1, sizeof(*storage)));
    if (!storage) return STATUS_NO_MEMORY;
    storage->backing = VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!storage->backing) return STATUS_NO_MEMORY;
    size_t used_bytes = 0;
    if (osvgpu_shader_image_pack(program.sph, program.code, program.code_bytes,
            storage->backing, bytes, &used_bytes)) return STATUS_INVALID_PARAMETER;
    bool owned = false;
    return osvgpu_create_wddm_shader_image(device->transfer->backend.device,
        storage->backing, bytes, program.code_bytes, storage->allocation, owned, transfer_calls());
}

// Pipeline creation reads immutable objects that the caller keeps live.
// Lock their registries while resolving handles, then compile outside the lock.
static VkResult graphics_shader_requests(VkDevice device, VkPipelineCache cache,
    const VkGraphicsPipelineCreateInfo &info, osvgpu_spirv_request (&requests)[2],
    VkDescriptorSetLayoutBinding (&uniform_layout)[osvgpu_max_graphics_bindings],
    VkSampler (&layout_immutables)[osvgpu_max_graphics_bindings],
    uint32_t &uniform_layout_count,
    osvgpu_graphics_push_layout &push_layout, bool &push_descriptor_layout,
    VkDescriptorSetLayoutBinding *input_bindings, uint32_t &input_count)
{
    push_descriptor_layout = false;
    VkPipelineLayout layout = find_pipeline_layout(device, info.layout);
    if (!layout ||
        (cache && !find_pipeline_cache(device, cache)))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    if (layout->push_constant_range_count) {
        if (!device->transfer->backend.spirv_graphics_uniform || layout->flags ||
            !copy_graphics_push_layout(push_layout, *layout))
            return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    if (layout->set_layout_count) {
        if (!device->transfer->backend.spirv_graphics_uniform ||
            layout->set_layout_count != 1 || layout->flags)
            return VK_ERROR_FEATURE_NOT_PRESENT;
        const auto &set = layout->set_layouts[0];
        const bool sampled = sampled_enabled(device);
        if ((set.flags & ~VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT) ||
            !set.binding_count ||
            set.binding_count > (sampled ? osvgpu_max_graphics_bindings :
                input_bindings ? OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS : 2u))
            return VK_ERROR_FEATURE_NOT_PRESENT;
        push_descriptor_layout = set.flags != 0;
        // At most one uniform buffer per stage; textures and samplers belong
        // to the fragment stage.
        VkShaderStageFlags occupied = 0;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
        if (input_bindings) {
            if (set.flags || layout->push_constant_range_count)
                return VK_ERROR_FEATURE_NOT_PRESENT;
            for (uint32_t i = 0; i < set.binding_count; ++i) {
                const auto &binding = set.bindings[i];
                if (binding.descriptorType != VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT ||
                    binding.descriptorCount != 1 ||
                    binding.stageFlags != VK_SHADER_STAGE_FRAGMENT_BIT)
                    return VK_ERROR_FEATURE_NOT_PRESENT;
                input_bindings[i] = binding;
            }
            input_count = set.binding_count;
        } else
#endif
        {
            (void)input_bindings;
            (void)input_count;
        for (uint32_t i = 0; i < set.binding_count; ++i) {
            const auto &binding = set.bindings[i];
            if (sampled && sampled_descriptor_type(binding.descriptorType)) {
                if (binding.descriptorCount != 1 ||
                    binding.stageFlags != VK_SHADER_STAGE_FRAGMENT_BIT)
                    return VK_ERROR_FEATURE_NOT_PRESENT;
            } else if (binding.descriptorType != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
                binding.descriptorCount != 1 || (occupied & binding.stageFlags) ||
                (binding.stageFlags & ~(VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT))) {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            } else {
                occupied |= binding.stageFlags;
            }
            uniform_layout[i] = binding;
            uniform_layout[i].pImmutableSamplers = nullptr;
            if (binding.pImmutableSamplers) {
                layout_immutables[i] = binding.pImmutableSamplers[0];
                uniform_layout[i].pImmutableSamplers = &layout_immutables[i];
            }
        }
            uniform_layout_count = set.binding_count;
        }
    }
    if (input_bindings && !input_count)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    for (uint32_t i = 0; i < 2; ++i) {
        const auto &stage = info.pStages[i];
        const bool vertex = stage.stage == VK_SHADER_STAGE_VERTEX_BIT;
        VkShaderModule module = find_shader_module(device, stage.module);
        if ((!vertex && stage.stage != VK_SHADER_STAGE_FRAGMENT_BIT) || !module ||
            !validation_cache_chain(device, stage.pNext) || stage.flags || stage.pSpecializationInfo ||
            !stage.pName)
            return VK_ERROR_FEATURE_NOT_PRESENT;
        if (module->declares_draw_parameters &&
            !(device->draw_features & osvgpu_draw_feature_shader_parameters))
            return VK_ERROR_FEATURE_NOT_PRESENT;
        const size_t name_bytes = std::strlen(stage.pName);
        if (!name_bytes || name_bytes > 255 || module->code_size / 4 > UINT32_MAX)
            return VK_ERROR_INVALID_SHADER_NV;
        requests[vertex ? 0 : 1] = {sizeof(osvgpu_spirv_request), OSVGPU_SPIRV_ABI,
            vertex ? OSVGPU_SPIRV_VERTEX : OSVGPU_SPIRV_FRAGMENT, 89,
            static_cast<uint32_t>(module->code_size / 4), static_cast<uint32_t>(name_bytes),
            module->code, stage.pName};
    }
    if (!requests[0].code || !requests[1].code) return VK_ERROR_INVALID_SHADER_NV;
    return VK_SUCCESS;
}

// No draw with this pipeline is submitted, so no shader is compiled. A push
// constant or descriptor layout is accepted as for any pipeline.
static VkResult create_discard_pipeline(VkDevice device, VkPipelineCache cache,
    const VkGraphicsPipelineCreateInfo &info, const VkAllocationCallbacks *allocator,
    const osvgpu_pipeline_raster &fixed, VkPipeline *out)
{
    const VkPipelineShaderStageCreateInfo *vertex = nullptr;
    for (uint32_t i = 0; i < info.stageCount; ++i)
        if (info.pStages[i].stage == VK_SHADER_STAGE_VERTEX_BIT) vertex = &info.pStages[i];
    if (!vertex || !vertex->pName) return VK_ERROR_FEATURE_NOT_PRESENT;
    const size_t name_bytes = std::strlen(vertex->pName);
    uint8_t identifier[VK_UUID_SIZE]{};
    AcquireSRWLockShared(&device->sync_lock);
    const auto layout = find_pipeline_layout(device, info.layout);
    const auto module = find_shader_module(device, vertex->module);
    const auto discard_pass = find_render_pass(device, info.renderPass);
    const uint32_t subpass_count = discard_pass ? discard_pass->subpass_count : 0;
    const bool discard_msaa4 = rgba8_msaa4_subpass(discard_pass);
    const bool objects = graphics_color_subpass(device, discard_pass, info.subpass) &&
        layout && module && (!cache || find_pipeline_cache(device, cache));
    const bool enabled = objects && (!module->declares_draw_parameters ||
        (device->draw_features & osvgpu_draw_feature_shader_parameters));
    const bool valid_shader = enabled && name_bytes && name_bytes <= UINT32_MAX &&
        module->code_size / 4 <= UINT32_MAX;
    if (valid_shader) {
        const osvgpu_spirv_request request{sizeof(osvgpu_spirv_request), OSVGPU_SPIRV_ABI,
            OSVGPU_SPIRV_VERTEX, 89, static_cast<uint32_t>(module->code_size / 4),
            static_cast<uint32_t>(name_bytes), module->code, vertex->pName};
        identify_discard_pipeline(*layout, request, fixed, identifier);
    }
    ReleaseSRWLockShared(&device->sync_lock);
    if (!enabled) return VK_ERROR_FEATURE_NOT_PRESENT;
    if (!valid_shader) return VK_ERROR_INVALID_SHADER_NV;
    auto effective = effective_pipeline_cache_allocator(device, allocator);
    auto *pipeline = allocate_vulkan_object<VkPipeline_T>(effective.pfnAllocation ? &effective : nullptr,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!pipeline) return VK_ERROR_OUT_OF_HOST_MEMORY;
    pipeline->owner = device;
    pipeline->allocator = effective;
    pipeline->has_explicit_allocator = allocator != nullptr;
    pipeline->graphics = true;
    pipeline->msaa4 = discard_msaa4;
    pipeline->subpass = info.subpass;
    pipeline->subpass_count = subpass_count;
    pipeline->raster = fixed;
    pipeline->introspection.flags = info.flags;
    std::memcpy(pipeline->introspection.identifier, identifier, VK_UUID_SIZE);
    // The viewport and fragment output state of this pipeline are ignored, so
    // binding it must leave the command buffer's dynamic values alone.
    pipeline->dynamic_viewport = pipeline->dynamic_scissor = true;
    pipeline->raster.dynamic |= (uint64_t{1} << OSVGPU_DYN_BLEND_CONSTANTS) |
        (uint64_t{1} << osvgpu_raster_color_blend_enable) |
        (uint64_t{1} << osvgpu_raster_color_blend_equation) |
        (uint64_t{1} << osvgpu_raster_color_write_mask);
    AcquireSRWLockExclusive(&device->sync_lock);
    pipeline->next = device->pipelines;
    device->pipelines = pipeline;
    ReleaseSRWLockExclusive(&device->sync_lock);
    *out = pipeline;
    return VK_SUCCESS;
}

#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
static bool dynamic_depth_signature(VkDevice device, VkFormat depth, VkFormat stencil)
{
    if (stencil != VK_FORMAT_UNDEFINED &&
        (stencil != VK_FORMAT_D24_UNORM_S8_UINT || !device->transfer->backend.d24s8 ||
         (depth != VK_FORMAT_UNDEFINED && depth != stencil))) return false;
    return depth == VK_FORMAT_UNDEFINED ||
        (depth == VK_FORMAT_D16_UNORM && device->transfer->backend.spirv_depth_draw) ||
        (depth == VK_FORMAT_D24_UNORM_S8_UINT && device->transfer->backend.d24s8);
}
#endif

static VkResult create_spirv_pipeline(VkDevice device, VkPipelineCache cache,
    const VkGraphicsPipelineCreateInfo &info, const VkAllocationCallbacks *allocator, VkPipeline *out)
{
    // graphics_pipeline_state reads the pipeline chain for discard rectangles.
    osvgpu_wddm_spirv_draw packet{};
    bool dynamic_viewport = false, dynamic_scissor = false;
    osvgpu_pipeline_fragment_state fragment{};
    osvgpu_pipeline_raster fixed{};
    const VkGraphicsPipelineCreateInfo *fixed_info = &info;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    VkGraphicsPipelineCreateInfo single_color{};
    VkPipelineColorBlendStateCreateInfo fixed_blend{};
    const uint32_t color_count = info.pColorBlendState ? info.pColorBlendState->attachmentCount : 0;
    if (color_count > 1) {
        if (color_count > osvgpu_graphics_color_slots || !info.pColorBlendState->pAttachments ||
            info.pDynamicState || info.pDepthStencilState)
            return VK_ERROR_FEATURE_NOT_PRESENT;
        for (uint32_t i = 0; i < color_count; ++i) {
            const auto &attachment = info.pColorBlendState->pAttachments[i];
            if (attachment.blendEnable || attachment.colorWriteMask != 15)
                return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        single_color = info;
        fixed_blend = *info.pColorBlendState;
        fixed_blend.attachmentCount = 1;
        single_color.pColorBlendState = &fixed_blend;
        fixed_info = &single_color;
    }
#endif
    if (!info.pStages || !osvgpu_pipeline_flags_supported(device->introspection, info.flags &
            ~(device->device_group_enabled ? VK_PIPELINE_CREATE_VIEW_INDEX_FROM_DEVICE_INDEX_BIT : 0)) ||
        !graphics_pipeline_state(*fixed_info, device->transfer->backend.spirv_extended,
            pipeline_gates(device), graphics_viewport_rules(device, raster_enabled(device)),
            packet, dynamic_viewport, dynamic_scissor, fixed,
            attachment_work_enabled(device), device->fragment_restriction, fragment,
            device->transfer->backend.spirv_instancing,
            device->transfer->backend.rgba8_msaa4, device->transfer->backend.vertex_index_draw))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    // A pipeline whose rasterizer discard is static never reaches the GPU.
    if (fixed.output.discard)
        return create_discard_pipeline(device, cache, info, allocator, fixed, out);
    osvgpu_spirv_request requests[2]{};
    VkDescriptorSetLayoutBinding uniform_layout[osvgpu_max_graphics_bindings]{};
    VkSampler layout_immutables[osvgpu_max_graphics_bindings]{};
    uint32_t uniform_layout_count = 0;
    osvgpu_graphics_push_layout push_layout{};
    bool push_descriptor_layout = false;
    uint8_t identifier[VK_UUID_SIZE]{};
    AcquireSRWLockShared(&device->sync_lock);
    const auto pass = find_render_pass(device, info.renderPass);
    bool dynamic_pipeline = false;
    bool dynamic_depth = false;
    VkFormat dynamic_depth_format = VK_FORMAT_UNDEFINED;
    [[maybe_unused]] uint32_t dynamic_view_mask = 0;
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    if (!pass && !info.renderPass && !info.subpass && device_has_dynamic_rendering(device)) {
        const VkPipelineRenderingCreateInfo *rendering = nullptr;
        const VkResult walked = walk_create_info_chain(info.pNext, [&](const VkBaseInStructure &node) {
            if (node.sType != VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO)
                return VK_SUCCESS;
            if (rendering) return VK_ERROR_VALIDATION_FAILED;
            rendering = reinterpret_cast<const VkPipelineRenderingCreateInfo *>(&node);
            return VK_SUCCESS;
        });
        dynamic_pipeline = walked == VK_SUCCESS && rendering &&
            dynamic_rendering_view_mask(device, rendering->viewMask) &&
            rendering->colorAttachmentCount == 1 && rendering->pColorAttachmentFormats &&
            rendering->pColorAttachmentFormats[0] == VK_FORMAT_R8G8B8A8_UNORM &&
            dynamic_depth_signature(device, rendering->depthAttachmentFormat,
                rendering->stencilAttachmentFormat);
        if (dynamic_pipeline) {
            dynamic_depth_format = rendering->depthAttachmentFormat != VK_FORMAT_UNDEFINED ?
                rendering->depthAttachmentFormat : rendering->stencilAttachmentFormat;
            dynamic_depth = dynamic_depth_format != VK_FORMAT_UNDEFINED;
        }
        if (dynamic_pipeline) dynamic_view_mask = rendering->viewMask;
    }
#endif
    uint32_t views = 1;
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
    const uint32_t view_mask = pass && info.subpass < pass->subpass_count ?
        pass->subpasses[info.subpass].view_mask : dynamic_view_mask;
    if (view_mask) views = view_mask;
#endif
    const bool depth = dynamic_depth || (!info.subpass && rgba8_subpass(pass, true) &&
        device->transfer->backend.spirv_depth_draw);
    // Four rasterization samples exactly where the subpass has four.
    const bool color_msaa4 = !info.subpass && rgba8_msaa4_subpass(pass);
    bool four_samples = color_msaa4 || rgba8_d24s8_msaa4_subpass(pass);
#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
    four_samples |= rgba8_depth_resolve_subpass(pass) ||
        (dynamic_pipeline && dynamic_depth && !dynamic_view_mask &&
         device->transfer->backend.rgba8_msaa4 && info.pMultisampleState &&
         info.pMultisampleState->rasterizationSamples == VK_SAMPLE_COUNT_4_BIT);
#endif
    if (!fixed.output.discard && info.pMultisampleState &&
        (info.pMultisampleState->rasterizationSamples == VK_SAMPLE_COUNT_4_BIT) != four_samples) {
        ReleaseSRWLockShared(&device->sync_lock);
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    // The 4x colour profile draws every sample, and a colour write mask must be
    // carried out by the draw itself: masked channels are otherwise preserved
    // by a copy through host memory, which cannot read 4x storage.
    if (four_samples && !fixed.output.discard &&
        (fragment.dynamic_sample_mask || (fragment.sample_mask & 0xfu) != 0xfu ||
            fragment.dynamic_color_write || !fragment.color_write ||
            fragment.color_write_mask != (VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT))) {
        ReleaseSRWLockShared(&device->sync_lock);
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    const VkFormat depth_format = dynamic_pipeline ? dynamic_depth_format :
        depth ? pass->attachments[1].format : VK_FORMAT_UNDEFINED;
    const bool packed = depth_format == VK_FORMAT_D24_UNORM_S8_UINT;
    const uint32_t subpass_count = pass ? pass->subpass_count : uint32_t(dynamic_pipeline);
    const auto *ds = info.pDepthStencilState;
    const bool dynamic_depth_test = fixed.is_dynamic(OSVGPU_DYN_DEPTH_TEST_ENABLE);
    const bool dynamic_depth_compare = fixed.is_dynamic(OSVGPU_DYN_DEPTH_COMPARE_OP);
    const bool dynamic_depth_write = fixed.is_dynamic(OSVGPU_DYN_DEPTH_WRITE_ENABLE);
    const bool can_test_depth = depth && ds && (dynamic_depth_test || ds->depthTestEnable);
    const bool valid_depth_state = depth ? ds &&
        ds->sType == VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO &&
        skip_create_info_chain(ds->pNext) && !ds->flags &&
        !ds->depthBoundsTestEnable && (!ds->stencilTestEnable || packed) &&
        (!packed || device->transfer->backend.d24s8) &&
        (!can_test_depth || dynamic_depth_compare || (ds->depthCompareOp >= VK_COMPARE_OP_NEVER &&
            ds->depthCompareOp <= VK_COMPARE_OP_ALWAYS)) : true;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    VkDescriptorSetLayoutBinding input_bindings[OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS]{};
#endif
    VkDescriptorSetLayoutBinding *input = nullptr;
    uint32_t input_count = 0;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    uint32_t subpass_inputs = 0;
    if (pass && info.subpass < subpass_count && pass->subpasses[info.subpass].input_count) {
        input = input_bindings;
        const auto &subpass = pass->subpasses[info.subpass];
        for (uint32_t slot = 0; slot < subpass.input_count && slot < OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS; ++slot)
            if (subpass.inputs[slot].attachment != VK_ATTACHMENT_UNUSED) subpass_inputs |= 1u << slot;
    }
#endif
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    if (color_count > 1 && (!pass || info.subpass >= subpass_count ||
            color_count != pass->subpasses[info.subpass].color_count || input)) {
        ReleaseSRWLockShared(&device->sync_lock);
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
#endif
    VkResult lookup = VK_ERROR_FEATURE_NOT_PRESENT;
    if ((depth || ((dynamic_pipeline || graphics_color_subpass(device, pass, info.subpass)) &&
            (!ds || raster_enabled(device)))) && valid_depth_state)
        lookup = graphics_shader_requests(device, cache, info, requests,
            uniform_layout, layout_immutables, uniform_layout_count, push_layout,
            push_descriptor_layout, input, input_count);
    if (lookup == VK_SUCCESS)
        identify_graphics_pipeline(requests, uniform_layout, uniform_layout_count,
            push_layout, packet, dynamic_viewport, dynamic_scissor, depth,
            can_test_depth && !dynamic_depth_compare ? static_cast<uint32_t>(ds->depthCompareOp) + 1 : 0,
            can_test_depth && !dynamic_depth_write && ds->depthWriteEnable,
            depth && !dynamic_depth_test && ds->depthTestEnable,
            depth && dynamic_depth_test, depth && dynamic_depth_write,
            depth && dynamic_depth_compare, fixed, fragment, identifier);
    ReleaseSRWLockShared(&device->sync_lock);
    if (lookup != VK_SUCCESS) return lookup;
    bool sampled_layout = false;
    for (uint32_t i = 0; i < uniform_layout_count; ++i)
        sampled_layout |= sampled_descriptor_type(uniform_layout[i].descriptorType);
    if (sampled_layout && depth && (!device->transfer->backend.sampled_d16 ||
        dynamic_pipeline || depth_format != VK_FORMAT_D16_UNORM ||
        pass->attachments[0].format != VK_FORMAT_B8G8R8A8_UNORM || !ds || !ds->depthTestEnable ||
        push_layout.count || fixed.depth_bias_enable ||
        dynamic_depth_test || !info.pColorBlendState ||
        info.pColorBlendState->attachmentCount != 1 || !info.pColorBlendState->pAttachments ||
        info.pColorBlendState->pAttachments[0].colorWriteMask != 15 ||
        info.pColorBlendState->pAttachments[0].blendEnable))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    // Nor, like the input-attachment packet, any instance fetch state.
    const bool no_fetch = !info.pVertexInputState->vertexBindingDescriptionCount;
    if (no_fetch && (depth || sampled_layout || input || uniform_layout_count || push_layout.count ||
            color_msaa4 || fixed.is_dynamic(osvgpu_raster_binding_stride)))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    const bool instance_rate = !no_fetch && info.pVertexInputState->pVertexBindingDescriptions[0].inputRate ==
        VK_VERTEX_INPUT_RATE_INSTANCE;
    if ((sampled_layout && instance_rate) ||
        !input_attachment_draw_supported(input != nullptr, instance_rate, 0, 0))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    if (!d24s8_draw_supported(packed,
            instance_rate, 0, 0, 1))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    if (packed && (uniform_layout_count || push_layout.count))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    if (can_test_depth && !sampled_layout && !device->transfer->backend.spirv_depth_uniform_draw &&
        (uniform_layout_count || push_layout.count))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    auto effective = effective_pipeline_cache_allocator(device, allocator);
    auto *pipeline = allocate_vulkan_object<VkPipeline_T>(effective.pfnAllocation ? &effective : nullptr,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!pipeline) return VK_ERROR_OUT_OF_HOST_MEMORY;
    pipeline->owner = device;
    pipeline->allocator = effective;
    pipeline->has_explicit_allocator = allocator != nullptr;
    pipeline->graphics = true;
    pipeline->per_instance = instance_rate;
    pipeline->depth_attachment = depth;
    pipeline->msaa4 = color_msaa4;
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    pipeline->dynamic_rendering = dynamic_pipeline;
    pipeline->rendering_samples = info.pMultisampleState ?
        info.pMultisampleState->rasterizationSamples : VK_SAMPLE_COUNT_1_BIT;
#endif
    pipeline->subpass = info.subpass;
    pipeline->subpass_count = subpass_count;
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
    pipeline->pipeline_view_mask = view_mask;
#endif
    if (depth) {
        pipeline->depth_format = depth_format;
        if (packed && !fixed.is_dynamic(OSVGPU_DYN_FRONT_FACE))
            fixed.front_face = info.pRasterizationState->frontFace;
        pipeline->stencil_test = packed && ds->stencilTestEnable;
        if (pipeline->stencil_test) {
            pipeline->stencil[0] = ds->front;
            pipeline->stencil[1] = ds->back;
        }
        pipeline->depth_test = !dynamic_depth_test && ds->depthTestEnable;
        if (can_test_depth && !dynamic_depth_compare) pipeline->depth_compare = ds->depthCompareOp;
        pipeline->depth_write = can_test_depth && !dynamic_depth_write && ds->depthWriteEnable;
    }
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    pipeline->input_attachment = input != nullptr;
    pipeline->input_binding_count = input_count;
    std::copy_n(input_bindings, input_count, pipeline->input_bindings);
#endif
    pipeline->uniform_layout_count = uniform_layout_count;
    pipeline->push_descriptor_layout = push_descriptor_layout;
    std::memcpy(pipeline->layout_immutables, layout_immutables, sizeof(layout_immutables));
    pipeline->graphics_push_layout = push_layout;
    std::memcpy(pipeline->uniform_layout, uniform_layout, sizeof(uniform_layout));
    for (uint32_t i = 0; i < uniform_layout_count; ++i)
        if (pipeline->uniform_layout[i].pImmutableSamplers)
            pipeline->uniform_layout[i].pImmutableSamplers = &pipeline->layout_immutables[i];
    pipeline->compiler_module = load_pipeline_compiler();
    VkResult result = VK_ERROR_INITIALIZATION_FAILED;
    if (pipeline->compiler_module) {
        using compile_fn = int (*)(const osvgpu_spirv_request *, const osvgpu_spirv_request *,
            osvgpu_spirv_graphics *, char *, uint32_t);
        auto compile_address = GetProcAddress(pipeline->compiler_module,
            "osvgpu_compiler_compile_spirv_graphics");
        auto free_address = GetProcAddress(pipeline->compiler_module, "osvgpu_compiler_free");
        compile_fn compile;
        std::memcpy(&compile, &compile_address, sizeof(compile));
        std::memcpy(&pipeline->compiler_free, &free_address, sizeof(free_address));
        for (uint32_t view = 0; compile && pipeline->compiler_free &&
            view < osvgpu_color_attachment_layers; ++view) {
            if (!(views & (1u << view))) continue;
            const osvgpu_spirv_request *vertex_request = &requests[0];
            const osvgpu_spirv_request *fragment_request = &requests[1];
            bool specialized = false;
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
            osvgpu_spirv_view_request vertex_view{requests[0], view};
            osvgpu_spirv_view_request fragment_view{requests[1], view};
            if (view_mask) {
                specialized = true;
                vertex_view.base.size = sizeof(vertex_view);
                fragment_view.base.size = sizeof(fragment_view);
                vertex_request = &vertex_view.base;
                fragment_request = &fragment_view.base;
            }
#endif
            const auto prior_uniforms = pipeline->uniforms[0];
            const auto prior_fragment_uniform = pipeline->uniforms[1];
            const bool first_view = (views & ((1u << view) - 1)) == 0;
            pipeline->uniforms[0] = {};
            pipeline->uniforms[1] = {};
            osvgpu_spirv_graphics_resources compiled{};
            auto &pair = compiled.graphics;
            pair.vertex.size = pair.fragment.size = sizeof(pair.vertex);
            pair.vertex.abi = pair.fragment.abi = OSVGPU_COMPILER_ABI;
            char error[256]{};
            using resource_compile_fn = int (*)(const osvgpu_spirv_request *,
                const osvgpu_spirv_request *, osvgpu_spirv_graphics_resources *, char *, uint32_t);
            const bool resource_pipeline = no_fetch || uniform_layout_count || push_layout.count || specialized;
            const bool instancing = device->transfer->backend.spirv_instancing;
            auto resource_address = (resource_pipeline || instancing) ?
                GetProcAddress(pipeline->compiler_module, sampled_layout ?
                    "osvgpu_compiler_compile_spirv_graphics_sampled" :
                    "osvgpu_compiler_compile_spirv_graphics_resources") : nullptr;
            int compile_status = OSVGPU_COMPILE_UNSUPPORTED;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
            if (input) {
                // The sampled compiler owns descriptor reflection and the generated programs.
                using input_compile_fn = int (*)(const osvgpu_spirv_request *,
                    const osvgpu_spirv_request *, osvgpu_spirv_graphics_sampled *, char *, uint32_t);
                auto address = GetProcAddress(pipeline->compiler_module,
                    "osvgpu_compiler_compile_spirv_graphics_sampled");
                input_compile_fn compile_input;
                std::memcpy(&compile_input, &address, sizeof(compile_input));
                osvgpu_spirv_graphics_sampled sampled{};
                sampled.resources.graphics.vertex.size = sampled.resources.graphics.fragment.size =
                    sizeof(pair.vertex);
                sampled.resources.graphics.vertex.abi = sampled.resources.graphics.fragment.abi =
                    OSVGPU_COMPILER_ABI;
                compile_status = compile_input ? compile_input(vertex_request, fragment_request,
                    &sampled, error, sizeof(error)) : OSVGPU_COMPILE_UNSUPPORTED;
                compiled = sampled.resources;
                const auto &fs = pair.fragment;
                if (!compile_status && (!fs.srv_mask[0] || (fs.srv_mask[0] & ~subpass_inputs) ||
                        fs.srv_mask[1] || fs.srv_mask[2] || fs.srv_mask[3] || fs.sampler_mask))
                    compile_status = OSVGPU_COMPILE_UNSUPPORTED;
                for (uint32_t slot = 0; !compile_status && slot < OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS; ++slot) {
                    if (!(fs.srv_mask[0] & (1u << slot))) continue;
                    const auto &descriptor = sampled.fragment.images[slot];
                    const auto binding = std::find_if(input_bindings, input_bindings + input_count,
                        [&](const auto &item) { return item.binding == descriptor.binding; });
                    if (descriptor.set || binding == input_bindings + input_count ||
                        ((pipeline->input_mask & (1u << slot)) &&
                         pipeline->input_descriptor_bindings[slot] != descriptor.binding)) {
                        compile_status = OSVGPU_COMPILE_UNSUPPORTED;
                        break;
                    }
                    pipeline->input_descriptor_bindings[slot] = descriptor.binding;
                    pipeline->input_mask |= 1u << slot;
                }
            } else
#endif
            if (sampled_layout && resource_address) {
                // The same resource output, followed by the texture slots.
                using sampled_compile_fn = int (*)(const osvgpu_spirv_request *,
                    const osvgpu_spirv_request *, osvgpu_spirv_graphics_sampled *,
                    char *, uint32_t);
                sampled_compile_fn compile_sampled;
                std::memcpy(&compile_sampled, &resource_address, sizeof(compile_sampled));
                auto *output = static_cast<osvgpu_spirv_graphics_sampled *>(
                    std::calloc(1, sizeof(osvgpu_spirv_graphics_sampled)));
                if (output) {
                    output->resources = compiled;
                    compile_status = compile_sampled(&requests[0], &requests[1], output,
                        error, sizeof(error));
                    compiled = output->resources;
                    if (!compile_status && !map_sampled_slots(*output, uniform_layout,
                            uniform_layout_count, pipeline->sampled))
                        compile_status = OSVGPU_COMPILE_UNSUPPORTED;
                    std::free(output);
                }
            } else if (!sampled_layout) {
                resource_compile_fn compile_resources;
                std::memcpy(&compile_resources, &resource_address, sizeof(compile_resources));
                compile_status = resource_pipeline ?
                    (compile_resources ? compile_resources(vertex_request, fragment_request, &compiled,
                        error, sizeof(error)) : OSVGPU_COMPILE_UNSUPPORTED) :
                    compile(vertex_request, fragment_request, &pair, error, sizeof(error));
                if (!resource_pipeline && compile_status == OSVGPU_COMPILE_UNSUPPORTED &&
                    instancing && compile_resources)
                    compile_status = compile_resources(vertex_request, fragment_request, &compiled,
                        error, sizeof(error));
            }
            pipeline->draw_ids = compiled.vertex.draw_ids;
            const osvgpu_spirv_resources *stages[] = {&compiled.vertex, &compiled.fragment};
            for (uint32_t stage = 0; compile_status == 0 && stage < 2; ++stage) {
                const auto &resources = *stages[stage];
                const auto flag = stage ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
                if (((resources.draw_ids & OSVGPU_SPIRV_DRAW_PARAMETERS) &&
                        !(device->draw_features & osvgpu_draw_feature_shader_parameters)) ||
                    !input_attachment_draw_supported(input != nullptr, false, resources.draw_ids, 0) ||
                    !d24s8_draw_supported(packed, false, resources.draw_ids, 0, 1) ||
                    (resources.draw_ids && (sampled_layout || !instancing || stage != 0)) ||
                    (no_fetch && !stage && (resources.draw_ids != OSVGPU_SPIRV_VERTEX_INDEX || pair.vertex_inputs)) ||
                    (!no_fetch && stage == 0 && (resource_pipeline || resources.draw_ids) &&
                        (resources.inputs[0].components != 4 ||
                         resources.inputs[0].format != OSVGPU_SPIRV_INPUT_FLOAT)))
                    compile_status = OSVGPU_COMPILE_UNSUPPORTED;
                const uint32_t mask = stage ? pair.fragment.cb_mask : pair.vertex.cb_mask;
                for (uint32_t slot = 0; slot < OSVGPU_SPIRV_GRAPHICS_CBUFS; ++slot) {
                    if (!(mask & (1u << slot))) continue;
                    if (!stage && resources.draw_ids && slot == OSVGPU_SPIRV_DRAW_CBUF) continue;
                    const auto &uniform = resources.slot[slot];
                    bool found = false;
                    for (uint32_t i = 0; i < uniform_layout_count; ++i)
                        found |= uniform_layout[i].binding == uniform.binding &&
                            uniform_layout[i].descriptorType ==
                                VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER &&
                            (uniform_layout[i].stageFlags & flag);
                    uint32_t end = OSVGPU_SPIRV_UNIFORM_MAX_BYTES;
                    if (uniform.push_constant) {
                        found = false;
                        for (uint32_t i = 0; i < push_layout.count; ++i) {
                            const auto &range = push_layout.ranges[i];
                            if (!(range.stageFlags & flag)) continue;
                            end = range.offset + range.size;
                            found = uniform.offset >= range.offset;
                            break;
                        }
                    }
                    if (!found || uniform.set || !uniform.bytes || uniform.offset > end ||
                        uniform.bytes > end - uniform.offset || pipeline->uniforms[stage].bytes) {
                        compile_status = OSVGPU_COMPILE_UNSUPPORTED;
                        break;
                    }
                    pipeline->uniforms[stage] = uniform;
                    pipeline->uniform_slots[stage] = slot;
                }
            }
            if (!first_view && (std::memcmp(&prior_uniforms, &pipeline->uniforms[0], sizeof(prior_uniforms)) ||
                    std::memcmp(&prior_fragment_uniform, &pipeline->uniforms[1], sizeof(prior_fragment_uniform))))
                compile_status = OSVGPU_COMPILE_UNSUPPORTED;
            result = VK_ERROR_INVALID_SHADER_NV;
            if (!compile_status && pair.vertex_inputs == (no_fetch ? 0u : 1u)) {
                NTSTATUS status = upload_graphics_program(device, pair.vertex, pipeline->graphics_storage[2 * view]);
                if (!status) status = upload_graphics_program(device, pair.fragment, pipeline->graphics_storage[2 * view + 1]);
                fprintf(stderr, "osvgpu graphics: shader upload NTSTATUS=0x%08lx\n",
                    static_cast<unsigned long>(status));
                result = status == STATUS_SUCCESS ? VK_SUCCESS : VK_ERROR_OUT_OF_DEVICE_MEMORY;
                packet.vertex_bytes = pair.vertex.code_bytes;
                packet.fragment_bytes = pair.fragment.code_bytes;
                packet.vertex_gprs = pair.vertex.gprs;
                packet.fragment_gprs = pair.fragment.gprs;
                packet.vertex_inputs = pair.vertex_inputs;
                packet.vertex_outputs = pair.vertex_outputs;
                packet.fragment_inputs = pair.fragment_inputs;
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
                if (specialized) pipeline->view_packets[view] = packet;
#endif
                if (result == VK_SUCCESS && first_view)
                    result = capture_graphics_introspection(pipeline, info.flags, identifier, pair);
            } else {
                fprintf(stderr, "osvgpu graphics: compiler status=%d %s\n", compile_status, error);
            }
            if (pair.vertex.code) pipeline->compiler_free(&pair.vertex);
            if (pair.fragment.code) pipeline->compiler_free(&pair.fragment);
            if (result != VK_SUCCESS) break;
        }
    }
    if (result != VK_SUCCESS) {
        release_pipeline(pipeline);
        return result;
    }
    for (uint32_t i = 0; i < 2; ++i) {
        VkValidationCacheEXT cache_named = VK_NULL_HANDLE;
        const auto &request = requests[info.pStages[i].stage == VK_SHADER_STAGE_VERTEX_BIT ? 0 : 1];
        if (validation_cache_chain(device, info.pStages[i].pNext, &cache_named))
            validation_cache_note(cache_named, request.code, size_t(request.dwords) * 4);
    }
    pipeline->draw_packet = packet;
    pipeline->dynamic_viewport = dynamic_viewport;
    pipeline->dynamic_scissor = dynamic_scissor;
    pipeline->fragment = fragment;
    pipeline->raster = fixed;
    AcquireSRWLockExclusive(&device->sync_lock);
    pipeline->next = device->pipelines;
    device->pipelines = pipeline;
    ReleaseSRWLockExclusive(&device->sync_lock);
    *out = pipeline;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL create_graphics_pipelines(VkDevice device,
    VkPipelineCache cache, uint32_t count, const VkGraphicsPipelineCreateInfo *infos,
    const VkAllocationCallbacks *allocator, VkPipeline *out)
{
    // Null first: an early return leaves the later entries untouched otherwise.
    for (uint32_t i = 0; i < count; ++i) out[i] = nullptr;
    const bool feedback_enabled = device && device->pipeline_feedback_enabled && infos;
    if (feedback_enabled)
        for (uint32_t i = 0; i < count; ++i) clear_pipeline_feedback(infos[i].pNext);
    VkResult first_error = VK_SUCCESS;
    bool compile_required = false;
    for (uint32_t i = 0; i < count; ++i) {
        const osvgpu_pipeline_feedback_scope feedback(feedback_enabled,
            feedback_enabled ? infos[i].pNext : nullptr);
        VkResult result = VK_ERROR_FEATURE_NOT_PRESENT;
        if (graphics_enabled(device) && valid_pipeline_cache_allocator(allocator) && infos)
            result = osvgpu_pipeline_compile_forbidden(device->introspection, infos[i].flags) ?
                VK_PIPELINE_COMPILE_REQUIRED :
                create_spirv_pipeline(device, cache, infos[i], allocator, &out[i]);
        if (result == VK_PIPELINE_COMPILE_REQUIRED) compile_required = true;
        else if (first_error == VK_SUCCESS) first_error = result;
        if (result != VK_SUCCESS && device && infos &&
            osvgpu_pipeline_early_return(device->introspection, infos[i].flags))
            break;
    }
    if (first_error != VK_SUCCESS) return first_error;
    return compile_required ? VK_PIPELINE_COMPILE_REQUIRED : VK_SUCCESS;
}

// Caller holds sync_lock. IDs let a recorded pass reject destroyed and
// recycled framebuffers and attachments without dereferencing old handles.
static VkImage find_graphics_image(VkDevice device, const VkRecordedCommand &command,
    bool depth = false, uint64_t input_id = 0)
{
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    if (command.draw_framebuffer_id == osvgpu_inherited_target) {
        const uint64_t wanted = input_id ? input_id :
            depth ? command.draw_depth_id : command.draw_image_id;
        if (!wanted) return VK_NULL_HANDLE;
        for (VkImage image = device->images; image; image = image->next)
            if (image->graphics_id == wanted && image->live && !image->destroy_requested)
                return image;
        return VK_NULL_HANDLE;
    }
#endif
    for (auto *framebuffer = device->framebuffers; framebuffer; framebuffer = framebuffer->next) {
        if (framebuffer->graphics_id != command.draw_framebuffer_id) continue;
        if (depth && !framebuffer->graphics_depth) return VK_NULL_HANDLE;
        // The depth attachment is the second one. A color target is any
        // attachment: each subpass names its own.
        const uint64_t wanted = input_id ? input_id :
            depth ? command.draw_depth_id : command.draw_image_id;
        for (uint32_t i = depth ? 1u : 0u; i < framebuffer->attachment_count; ++i) {
            auto view = find_live_image_view(device, framebuffer->attachments[i]);
            if (!view) return VK_NULL_HANDLE;
            auto image = view->image;
            if (image->graphics_id == wanted)
                return image->live && !image->destroy_requested ? image : VK_NULL_HANDLE;
            if (depth) break;
        }
        return VK_NULL_HANDLE;
    }
    return VK_NULL_HANDLE;
}

static bool graphics_rect_inside(const VkRect2D &rect, uint32_t width, uint32_t height)
{
    return rect.offset.x >= 0 && rect.offset.y >= 0 &&
        rect.extent.width && rect.extent.height &&
        uint64_t(rect.offset.x) + rect.extent.width <= width &&
        uint64_t(rect.offset.y) + rect.extent.height <= height;
}

// Caller holds sync_lock.
// The framebuffer attachment of a 4x colour pass: a live 2D view of a colour
// attachment image with the wanted sample count, covering the framebuffer.
// The caller holds sync_lock.
static VkImage msaa4_attachment(VkDevice device, VkFramebuffer framebuffer, uint32_t index,
    VkSampleCountFlagBits samples)
{
    const auto view = find_live_image_view(device, framebuffer->attachments[index]);
    if (!view || view->type != VK_IMAGE_VIEW_TYPE_2D || view->range.baseArrayLayer ||
        !(view->image->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
        return VK_NULL_HANDLE;
    const auto image = view->image;
    return image->live && !image->destroy_requested && image->graphics_id &&
        image->samples == samples && image->format == VK_FORMAT_R8G8B8A8_UNORM &&
        framebuffer->width <= image->extent.width &&
        framebuffer->height <= image->extent.height ? image : VK_NULL_HANDLE;
}

static bool msaa4_attachment_layout(VkImageLayout layout)
{
    return layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL ||
        layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
}

// The 4x colour profile (rgba8_msaa4_subpass): the 4x target, and the resolve
// attachment where the subpass has one. Caller holds sync_lock.
static VkImage msaa4_pass_target(VkDevice device, const VkRenderPassBeginInfo &info,
    VkRenderPass pass, uint64_t &framebuffer_id, VkAttachmentDescription &attachment,
    VkImage &resolve, VkAttachmentDescription &resolve_attachment)
{
    resolve = VK_NULL_HANDLE;
    if (!device->transfer->backend.rgba8_msaa4 || !attachment_work_enabled(device) ||
        pass->subpasses[0].colors[0].layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
        return VK_NULL_HANDLE;
    attachment = pass->attachments[0];
    if (attachment.flags ||
        (attachment.loadOp != VK_ATTACHMENT_LOAD_OP_CLEAR &&
            attachment.loadOp != VK_ATTACHMENT_LOAD_OP_LOAD &&
            attachment.loadOp != VK_ATTACHMENT_LOAD_OP_DONT_CARE) ||
        (attachment.storeOp != VK_ATTACHMENT_STORE_OP_STORE &&
            attachment.storeOp != VK_ATTACHMENT_STORE_OP_DONT_CARE) ||
        (attachment.initialLayout != VK_IMAGE_LAYOUT_UNDEFINED &&
            !msaa4_attachment_layout(attachment.initialLayout)) ||
        (attachment.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD &&
            attachment.initialLayout == VK_IMAGE_LAYOUT_UNDEFINED) ||
        !msaa4_attachment_layout(attachment.finalLayout))
        return VK_NULL_HANDLE;
    const bool resolving = pass->attachment_count == 2;
    if (resolving) {
        resolve_attachment = pass->attachments[1];
        // The resolve replaces every texel of the render area, whatever the
        // load operation says.
        if (resolve_attachment.flags ||
            pass->subpasses[0].resolves[0].layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL ||
            (resolve_attachment.initialLayout != VK_IMAGE_LAYOUT_UNDEFINED &&
                !msaa4_attachment_layout(resolve_attachment.initialLayout)) ||
            !msaa4_attachment_layout(resolve_attachment.finalLayout))
            return VK_NULL_HANDLE;
    }
    const auto framebuffer = find_framebuffer(device, info.framebuffer);
    if (!framebuffer || !framebuffer->graphics_id || framebuffer->graphics_depth ||
        framebuffer->layers != 1 || framebuffer->attachment_count != pass->attachment_count ||
        !graphics_rect_inside(info.renderArea, framebuffer->width, framebuffer->height))
        return VK_NULL_HANDLE;
    const auto image = msaa4_attachment(device, framebuffer, 0, VK_SAMPLE_COUNT_4_BIT);
    if (resolving) {
        resolve = msaa4_attachment(device, framebuffer, 1, VK_SAMPLE_COUNT_1_BIT);
        if (!resolve || (image && resolve->memory == image->memory &&
                resolve->storage == image->storage))
            return VK_NULL_HANDLE;
    }
    if (image) framebuffer_id = framebuffer->graphics_id;
    return image;
}

static VkImage render_pass_target(VkDevice device, const VkRenderPassBeginInfo &info,
    uint64_t &framebuffer_id, VkAttachmentDescription &attachment, bool attachment_work,
    VkImage &depth_image, VkAttachmentDescription &depth_attachment,
    uint32_t &view_mask, uint32_t &base_layer, uint32_t &depth_base_layer,
    VkImageLayout &depth_reference_layout)
{
    auto pass = find_render_pass(device, info.renderPass);
    const bool depth = rgba8_subpass(pass, true) && device->transfer->backend.spirv_depth_draw;
    if (!depth && !rgba8_subpass(pass)) return VK_NULL_HANDLE;
    bool msaa_resolve = false;
#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
    msaa_resolve = rgba8_depth_resolve_subpass(pass);
    if (msaa_resolve && !device->transfer->backend.rgba8_msaa4) return VK_NULL_HANDLE;
#endif
    const bool multisample = msaa_resolve || rgba8_d24s8_msaa4_subpass(pass);
    if (multisample && !device->transfer->backend.rgba8_msaa4) return VK_NULL_HANDLE;
    const uint32_t mask = pass->subpasses[0].view_mask;
    if (mask && !attachment_work) return VK_NULL_HANDLE;
    if (depth) {
        depth_reference_layout = pass->subpasses[0].depth_stencil->layout;
        depth_attachment = pass->attachments[1];
        if ((depth_attachment.format == VK_FORMAT_D24_UNORM_S8_UINT &&
                !device->transfer->backend.d24s8) || depth_attachment.flags ||
            (depth_attachment.storeOp != VK_ATTACHMENT_STORE_OP_STORE &&
             depth_attachment.storeOp != VK_ATTACHMENT_STORE_OP_DONT_CARE) ||
            (depth_attachment.loadOp != VK_ATTACHMENT_LOAD_OP_CLEAR &&
             depth_attachment.loadOp != VK_ATTACHMENT_LOAD_OP_LOAD &&
             depth_attachment.loadOp != VK_ATTACHMENT_LOAD_OP_DONT_CARE) ||
            (depth_attachment.initialLayout != VK_IMAGE_LAYOUT_UNDEFINED &&
             depth_attachment.initialLayout != VK_IMAGE_LAYOUT_GENERAL &&
             depth_attachment.initialLayout != VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL &&
             !d16_render_layout(device, depth_attachment.initialLayout)) ||
            (depth_attachment.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD &&
             depth_attachment.initialLayout == VK_IMAGE_LAYOUT_UNDEFINED) ||
            (!d16_render_layout(device, depth_attachment.finalLayout) &&
             depth_attachment.finalLayout != VK_IMAGE_LAYOUT_GENERAL &&
             depth_attachment.finalLayout != VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL &&
             !((depth_attachment.format == VK_FORMAT_D24_UNORM_S8_UINT ||
                (mask && device->transfer->backend.d16_readback)) &&
                depth_attachment.finalLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)) ||
            !d16_render_layout(device, depth_reference_layout) ||
            (depth_attachment.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR &&
                d16_depth_read_only(depth_reference_layout)))
            return VK_NULL_HANDLE;
    }
    attachment = pass->attachments[0];
    const bool clear = attachment.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR;
    const bool load = attachment_work && attachment.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD;
    const auto color_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    const auto present_layout = [&](VkImageLayout layout) {
#ifdef OSVGPU_GDI_PRESENT
        return attachment_work && attachment.format == VK_FORMAT_B8G8R8A8_UNORM &&
            layout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
#else
        (void)layout;
        return false;
#endif
    };
    if ((!clear && !load && !(multisample && attachment.loadOp == VK_ATTACHMENT_LOAD_OP_DONT_CARE)) ||
        (attachment.storeOp != VK_ATTACHMENT_STORE_OP_STORE &&
            !(multisample && attachment.storeOp == VK_ATTACHMENT_STORE_OP_DONT_CARE)) ||
        (attachment.initialLayout != VK_IMAGE_LAYOUT_UNDEFINED && !present_layout(attachment.initialLayout) &&
            (!attachment_work || (attachment.initialLayout != color_layout &&
                attachment.initialLayout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL))) ||
        (load && attachment.initialLayout == VK_IMAGE_LAYOUT_UNDEFINED) ||
        (attachment.finalLayout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL && !present_layout(attachment.finalLayout) &&
            (!attachment_work || attachment.finalLayout != color_layout)) ||
        pass->subpasses[0].colors[0].layout != color_layout)
        return VK_NULL_HANDLE;
    for (auto *framebuffer = device->framebuffers; framebuffer; framebuffer = framebuffer->next) {
        if (framebuffer != info.framebuffer) continue;
        if (!framebuffer->graphics_id || framebuffer->graphics_depth != depth ||
            framebuffer->layers != 1 ||
            (attachment_work ?
                !graphics_rect_inside(info.renderArea, framebuffer->width, framebuffer->height) :
                (info.renderArea.offset.x || info.renderArea.offset.y ||
                 framebuffer->width != info.renderArea.extent.width ||
                 framebuffer->height != info.renderArea.extent.height))) return VK_NULL_HANDLE;
        const auto view = find_live_image_view(device, framebuffer->attachments[0]);
        if (!view || view->format != attachment.format || (view->type != VK_IMAGE_VIEW_TYPE_2D &&
            (!mask || view->type != VK_IMAGE_VIEW_TYPE_2D_ARRAY))) return VK_NULL_HANDLE;
        if (view->range.layerCount < 32 && (mask >> view->range.layerCount)) return VK_NULL_HANDLE;
        auto image = view->image;
        if (depth && image->optimal_color_layout.count &&
            (!device->transfer->backend.sampled_d16 || image->format != VK_FORMAT_B8G8R8A8_UNORM ||
                depth_attachment.format != VK_FORMAT_D16_UNORM)) return VK_NULL_HANDLE;
        if (!image->live || image->destroy_requested || !image->graphics_id ||
            !(view->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
            framebuffer->width > image->extent.width ||
            framebuffer->height > image->extent.height ||
            (!attachment_work && (framebuffer->width != image->extent.width ||
                framebuffer->height != image->extent.height))) return VK_NULL_HANDLE;
        if (depth) {
            const auto view = find_live_image_view(device, framebuffer->attachments[1]);
            if (!view || view->format != depth_attachment.format ||
                !(view->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) return VK_NULL_HANDLE;
            auto candidate = view->image;
            if (!candidate->live || candidate->destroy_requested || !candidate->graphics_id ||
                framebuffer->width > candidate->extent.width ||
                framebuffer->height > candidate->extent.height)
                return VK_NULL_HANDLE;
            if (view->range.layerCount < 32 && (mask >> view->range.layerCount)) return VK_NULL_HANDLE;
            if (depth_attachment.finalLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL &&
                !(candidate->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) return VK_NULL_HANDLE;
            depth_image = candidate;
            depth_base_layer = view->range.baseArrayLayer;
        }
#ifdef OSVGPU_RECORDING_FIXTURE
        // VUID-vkCmdBeginRenderPass-initialLayout-00898: checked by the recording
        // fixture, like the references in recording_reference_checks.inc.
        if ((attachment.initialLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL ||
                attachment.finalLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) &&
            !(image->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) return VK_NULL_HANDLE;
#endif
        framebuffer_id = framebuffer->graphics_id;
        view_mask = mask;
        base_layer = view->range.baseArrayLayer;
        return image;
    }
    return VK_NULL_HANDLE;
}

static VkRecordedCommand *record_render_pass_work(VkCommandBuffer buffer)
{
    // Every draw, attachment clear and attachment layout record passes here.
    // Rendering work inside an occlusion query has no known sample count: see
    // vulkan/events_queries.inc.
    if (buffer->query_pool) buffer->query_saw_work = true;
    auto *command = allocate_recorded_command(buffer, osvgpu_recorded_command_type::draw);
    if (command) {
        command->draw_image_id = buffer->graphics_target;
        command->draw_framebuffer_id = buffer->graphics_framebuffer;
        command->draw_depth_id = buffer->graphics_depth;
        command->draw_depth_reference_layout = buffer->graphics_depth_reference_layout;
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
        command->draw_color_reference_layout = buffer->graphics_color_reference_layout;
#endif
        command->draw_view_mask = buffer->graphics_view_mask;
        command->draw_base_layer = buffer->graphics_base_layer;
        command->draw_depth_base_layer = buffer->graphics_depth_base_layer;
        std::memcpy(command->draw_clear, buffer->graphics_clear, sizeof(command->draw_clear));
    }
    return command;
}

#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
static void record_d16_resolve_work(VkCommandBuffer buffer)
{
    if (buffer->graphics_resolve_destination) {
        auto *resolve = allocate_recorded_command(buffer, osvgpu_recorded_command_type::image_resolve);
        if (resolve) {
            resolve->d16_resolve = true;
            resolve->d24s8_resolve = buffer->graphics_resolve_d24s8;
            resolve->image = buffer->graphics_resolve_source;
            resolve->image2 = buffer->graphics_resolve_destination;
            resolve->resolve_source_id = buffer->graphics_resolve_source_id;
            resolve->resolve_destination_id = buffer->graphics_resolve_destination_id;
            resolve->image_layout = buffer->graphics_depth_reference_layout;
            resolve->draw_old_layout = buffer->graphics_resolve_initial;
            resolve->image_layout2 = buffer->graphics_resolve_final;
            graphics_scissor(buffer->graphics_render_area, resolve->draw_state);
            const uint32_t bytes_per_pixel = resolve->d24s8_resolve ? 16 : 8;
            resolve->size = VkDeviceSize{bytes_per_pixel} * buffer->graphics_render_area.extent.width *
                buffer->graphics_render_area.extent.height;
        }
        buffer->graphics_resolve_source = buffer->graphics_resolve_destination = nullptr;
    }
}
#endif

static void record_attachment_layout(VkCommandBuffer buffer, VkImageLayout old_layout,
    VkImageLayout new_layout, bool depth = false)
{
    auto *command = record_render_pass_work(buffer);
    if (!command) return;
    command->draw_layout_transition = true;
    command->draw_depth_layout = depth;
    command->draw_old_layout = old_layout;
    command->draw_new_layout = new_layout;
}

static VkRecordedCommand *record_attachment_clear(VkCommandBuffer buffer, const VkRect2D &rect,
    const VkClearColorValue &color)
{
    auto *command = record_render_pass_work(buffer);
    if (!command) return nullptr;
    graphics_scissor(rect, command->draw_state);
    for (unsigned i = 0; i < 4; ++i)
        command->draw_clear[i] = graphics_float_bits(color.float32[i]);
    return command;
}

static bool valid_depth_clear(float depth)
{
    return depth >= 0.0f && depth <= 1.0f;
}

static VkRecordedCommand *record_depth_clear(VkCommandBuffer buffer, const VkRect2D &rect, float depth,
    uint32_t stencil = 0, uint32_t aspects = OSVGPU_CLEAR_DEPTH_ASPECT)
{
    auto *command = record_render_pass_work(buffer);
    if (!command) return nullptr;
    command->draw_depth_clear = true;
    graphics_scissor(rect, command->draw_state);
    command->draw_depth_value = graphics_float_bits(depth == 0.0f ? 0.0f : depth);
    command->draw_stencil_value = stencil & 255u;
    command->draw_depth_aspects = aspects;
    return command;
}

#include "subpasses.inc"

// The spirv_ prefix separates these from the general recorders of the same
// commands (vulkan/draw_recording.inc). spirv_graphics_proc_addr is consulted
// first, so a graphics-capable device resolves these.
static VKAPI_ATTR void VKAPI_CALL spirv_cmd_begin_render_pass(VkCommandBuffer buffer,
    const VkRenderPassBeginInfo *info, VkSubpassContents contents)
{
    if (!command_buffer_recording(buffer)) return;
    if (!graphics_enabled(buffer->owner) || buffer->graphics_target || !info ||
        info->sType != VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO ||
        !valid_subpass_contents(contents) ||
        (contents != VK_SUBPASS_CONTENTS_INLINE && !attachment_work_enabled(buffer->owner))) {
        buffer->bad_command = true;
        return;
    }
    VkRenderPassBeginInfo effective = *info;
    const VkResult chain_result = walk_create_info_chain(info->pNext,
        [&](const VkBaseInStructure &node) {
            if ((osvgpu_device_api_version < VK_API_VERSION_1_1 && !buffer->owner->device_group_enabled) ||
                node.sType != VK_STRUCTURE_TYPE_DEVICE_GROUP_RENDER_PASS_BEGIN_INFO)
                return VK_SUCCESS;
            const auto &group = reinterpret_cast<const VkDeviceGroupRenderPassBeginInfo &>(node);
            if (group.deviceMask != 1 || group.deviceRenderAreaCount > 1 ||
                (group.deviceRenderAreaCount && !group.pDeviceRenderAreas))
                return VK_ERROR_VALIDATION_FAILED;
            if (group.deviceRenderAreaCount)
                effective.renderArea = group.pDeviceRenderAreas[0];
            return VK_SUCCESS;
        });
    if (chain_result != VK_SUCCESS) {
        buffer->bad_command = true;
        return;
    }
    info = &effective;
    const bool attachment_work = attachment_work_enabled(buffer->owner);
    VkAttachmentDescription attachment{}, depth_attachment{};
    VkImage depth_image = VK_NULL_HANDLE;
    AcquireSRWLockShared(&buffer->owner->sync_lock);
    const auto pass = find_render_pass(buffer->owner, info->renderPass);
    const auto framebuffer = find_framebuffer(buffer->owner, info->framebuffer);
    const bool layered = framebuffer && framebuffer->layers > 1;
    if (attachment_work && rgba8_color_subpasses(pass, layered)) {
        const bool valid = color_subpasses_targets(buffer->owner, pass, *info,
            buffer->graphics_pass, buffer->graphics_framebuffer);
        ReleaseSRWLockShared(&buffer->owner->sync_lock);
        if (!valid) {
            buffer->bad_command = true;
            return;
        }
        buffer->graphics_render_area = info->renderArea;
        buffer->graphics_drew = false;
        start_color_subpass(buffer);
        buffer->graphics_contents = contents;
        return;
    }
    const auto begun = find_render_pass(buffer->owner, info->renderPass);
    const bool msaa4 = rgba8_msaa4_subpass(begun);
    VkImage msaa_resolve_image = VK_NULL_HANDLE;
    VkAttachmentDescription msaa_resolve_attachment{};
    const auto image = msaa4 ?
        msaa4_pass_target(buffer->owner, *info, begun, buffer->graphics_framebuffer,
            attachment, msaa_resolve_image, msaa_resolve_attachment) :
        render_pass_target(buffer->owner, *info, buffer->graphics_framebuffer,
            attachment, attachment_work, depth_image, depth_attachment,
            buffer->graphics_view_mask, buffer->graphics_base_layer, buffer->graphics_depth_base_layer,
            buffer->graphics_depth_reference_layout);
    buffer->graphics_msaa4 = msaa4 && image;
    buffer->graphics_msaa_source = msaa_resolve_image ? image : VK_NULL_HANDLE;
    buffer->graphics_msaa_destination = image ? msaa_resolve_image : VK_NULL_HANDLE;
    if (buffer->graphics_msaa_destination) {
        buffer->graphics_msaa_source_id = image->graphics_id;
        buffer->graphics_msaa_destination_id = msaa_resolve_image->graphics_id;
        buffer->graphics_msaa_initial = msaa_resolve_attachment.initialLayout;
        buffer->graphics_msaa_final = msaa_resolve_attachment.finalLayout;
    }
#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
    buffer->graphics_resolve_source = nullptr;
    buffer->graphics_resolve_destination = nullptr;
    const auto active_pass = find_render_pass(buffer->owner, info->renderPass);
    if (image && depth_image && rgba8_depth_resolve_subpass(active_pass)) {
        const auto fb = find_framebuffer(buffer->owner, info->framebuffer);
        const auto view = fb ? find_live_image_view(buffer->owner, fb->attachments[2]) : nullptr;
        if (view && view->format == depth_image->format &&
            (view->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) &&
            view->range.baseArrayLayer == 0 && view->image->samples == VK_SAMPLE_COUNT_1_BIT &&
            view->image->extent.width >= fb->width && view->image->extent.height >= fb->height) {
            buffer->graphics_resolve_source = depth_image;
            buffer->graphics_resolve_d24s8 = depth_image->format == VK_FORMAT_D24_UNORM_S8_UINT;
            buffer->graphics_resolve_destination = view->image;
            buffer->graphics_resolve_source_id = depth_image->graphics_id;
            buffer->graphics_resolve_destination_id = view->image->graphics_id;
            buffer->graphics_resolve_initial = active_pass->attachments[2].initialLayout;
            buffer->graphics_resolve_final = active_pass->attachments[2].finalLayout;
        } else {
            buffer->bad_command = true;
        }
    }
#endif
    const bool clear = attachment.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR;
    const bool clear_depth = depth_image && depth_attachment.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR;
    const bool clear_stencil = depth_image && depth_image->format == VK_FORMAT_D24_UNORM_S8_UINT &&
        depth_attachment.stencilLoadOp == VK_ATTACHMENT_LOAD_OP_CLEAR;
    if (image && (!clear || (info->clearValueCount && info->pClearValues)) &&
        (!(clear_depth || clear_stencil) || (info->clearValueCount >= 2 && info->pClearValues &&
            (!clear_depth || valid_depth_clear(info->pClearValues[1].depthStencil.depth))))) {
        buffer->graphics_target = image->graphics_id;
        buffer->graphics_depth = depth_image ? depth_image->graphics_id : 0;
        buffer->graphics_depth_format = depth_image ? depth_image->format : VK_FORMAT_UNDEFINED;
    }
    ReleaseSRWLockShared(&buffer->owner->sync_lock);
    if (!buffer->graphics_target) {
        buffer->bad_command = true;
        return;
    }
    buffer->graphics_render_area = info->renderArea;
    buffer->graphics_drew = false;
    if (attachment_work) {
        buffer->graphics_final_layout = attachment.finalLayout;
        record_attachment_layout(buffer, attachment.initialLayout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        if (depth_image) {
            buffer->graphics_depth_final_layout = depth_attachment.finalLayout;
            record_attachment_layout(buffer, depth_attachment.initialLayout,
                buffer->graphics_depth_reference_layout, true);
            if (clear_depth || clear_stencil) {
                const auto &value = info->pClearValues[1].depthStencil;
                record_depth_clear(buffer, info->renderArea, clear_depth ? value.depth : 0.f,
                    clear_stencil ? value.stencil : 0u,
                    (clear_depth ? OSVGPU_CLEAR_DEPTH_ASPECT : 0u) |
                    (clear_stencil ? OSVGPU_CLEAR_STENCIL_ASPECT : 0u));
            }
        }
        if (clear) record_attachment_clear(buffer, info->renderArea, info->pClearValues[0].color);
        buffer->graphics_contents = contents;
    } else {
        for (unsigned i = 0; i < 4; ++i)
            buffer->graphics_clear[i] = graphics_float_bits(info->pClearValues[0].color.float32[i]);
    }
}

static VKAPI_ATTR void VKAPI_CALL cmd_clear_attachments(VkCommandBuffer buffer,
    uint32_t attachment_count, const VkClearAttachment *attachments,
    uint32_t rect_count, const VkClearRect *rects)
{
    if (!command_buffer_recording(buffer)) return;
    if (!attachment_work_enabled(buffer->owner) || !buffer->graphics_target ||
        !pass_takes_inline_work(buffer) ||
        !attachment_count || !attachments || !rect_count || !rects) {
        buffer->bad_command = true;
        return;
    }
    for (uint32_t i = 0; i < attachment_count; ++i) {
        const auto &attachment = attachments[i];
        const VkImageAspectFlags depth_stencil = VK_IMAGE_ASPECT_DEPTH_BIT |
            (buffer->graphics_depth_format == VK_FORMAT_D24_UNORM_S8_UINT ?
                VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        const bool depth = attachment.aspectMask && !(attachment.aspectMask & ~depth_stencil);
        if (depth ? (!buffer->graphics_depth ||
            ((attachment.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT) &&
                !valid_depth_clear(attachment.clearValue.depthStencil.depth))) :
            (attachment.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT || attachment.colorAttachment)) {
            buffer->bad_command = true;
            return;
        }
    }
    const auto &area = buffer->graphics_render_area;
    const uint32_t layers = buffer->graphics_view_mask ||
        !buffer->graphics_pass.framebuffer_layers ? 1u :
        buffer->graphics_pass.framebuffer_layers;
    for (uint32_t i = 0; i < rect_count; ++i) {
        const auto &rect = rects[i];
        if (rect.baseArrayLayer >= layers || !rect.layerCount ||
            rect.layerCount > layers - rect.baseArrayLayer ||
            rect.rect.offset.x < area.offset.x || rect.rect.offset.y < area.offset.y ||
            !graphics_rect_inside({{rect.rect.offset.x - area.offset.x,
                rect.rect.offset.y - area.offset.y}, rect.rect.extent},
                area.extent.width, area.extent.height)) {
            buffer->bad_command = true;
            return;
        }
    }
    for (uint32_t a = 0; a < attachment_count; ++a) {
        const auto &attachment = attachments[a];
        for (uint32_t i = 0; i < rect_count; ++i) {
            const bool depth = attachment.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT;
            const bool stencil = attachment.aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT;
            const uint32_t base = buffer->graphics_base_layer;
            for (uint32_t layer = 0; layer < rects[i].layerCount; ++layer) {
                buffer->graphics_base_layer = base + rects[i].baseArrayLayer + layer;
                auto *command = depth || stencil ?
                    record_depth_clear(buffer, rects[i].rect,
                        depth ? attachment.clearValue.depthStencil.depth : 0.f,
                        stencil ? attachment.clearValue.depthStencil.stencil : 0u,
                        (depth ? OSVGPU_CLEAR_DEPTH_ASPECT : 0u) |
                        (stencil ? OSVGPU_CLEAR_STENCIL_ASPECT : 0u)) :
                    record_attachment_clear(buffer, rects[i].rect, attachment.clearValue.color);
                // Only explicit attachment clears are subject to conditional rendering.
                if (command) command->conditional_applies = true;
            }
            buffer->graphics_base_layer = base;
        }
    }
}

// vkCmdEndRenderPass in the 4x colour profile: the subpass resolve attachment
// receives the render area, after the last draw and before the colour
// attachment's final transition. The record takes the resolve attachment from
// its initial to its final layout.
static void record_subpass_color_resolve(VkCommandBuffer buffer)
{
    const VkRect2D &area = buffer->graphics_render_area;
    if (!area.extent.width || !area.extent.height) return;
    auto *region = static_cast<osvgpu_rgba8_resolve_region *>(allocate_command_storage(
        buffer->pool, sizeof(osvgpu_rgba8_resolve_region),
        alignof(osvgpu_rgba8_resolve_region)));
    if (!region) {
        buffer->bad_command = true;
        buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        return;
    }
    auto *command = allocate_recorded_command(buffer,
        osvgpu_recorded_command_type::image_resolve);
    if (!command) {
        free_command_storage(buffer->pool, region);
        return;
    }
    const uint32_t x = static_cast<uint32_t>(area.offset.x);
    const uint32_t y = static_cast<uint32_t>(area.offset.y);
    *region = {x, y, x, y, area.extent.width, area.extent.height};
    command->image = buffer->graphics_msaa_source;
    command->image2 = buffer->graphics_msaa_destination;
    command->resolve_source_id = buffer->graphics_msaa_source_id;
    command->resolve_destination_id = buffer->graphics_msaa_destination_id;
    command->image_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    command->draw_old_layout = buffer->graphics_msaa_initial;
    command->image_layout2 = buffer->graphics_msaa_final;
    command->region_count = 1;
    command->payload = region;
    command->resolve_subpass = true;
}

static VKAPI_ATTR void VKAPI_CALL spirv_cmd_end_render_pass(VkCommandBuffer buffer)
{
    if (!command_buffer_recording(buffer)) return;
    if (buffer->graphics_inherit.active) {
        buffer->bad_command = true;
        return;
    }
    if (buffer->conditional == osvgpu_conditional_in_pass) buffer->bad_command = true;
    buffer->graphics_contents = VK_SUBPASS_CONTENTS_INLINE;
    if (end_color_subpasses(buffer)) return;
    if (buffer->graphics_target && buffer->graphics_msaa_destination)
        record_subpass_color_resolve(buffer);
    buffer->graphics_msaa4 = false;
    buffer->graphics_msaa_source = buffer->graphics_msaa_destination = nullptr;
    if (!buffer->graphics_target) buffer->bad_command = true;
    else if (attachment_work_enabled(buffer->owner))
        record_attachment_layout(buffer, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, buffer->graphics_final_layout);
    else if (!buffer->graphics_drew) record_render_pass_work(buffer);
#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
    record_d16_resolve_work(buffer);
#endif
    if (buffer->graphics_depth)
        record_attachment_layout(buffer, buffer->graphics_depth_reference_layout,
            buffer->graphics_depth_final_layout, true);
    buffer->graphics_target = 0;
    buffer->graphics_view_mask = buffer->graphics_base_layer = buffer->graphics_depth_base_layer = 0;
    buffer->graphics_depth = 0;
}

#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
// Dynamic attachments already have the declared layouts. Equality records
// validate those layouts without applying the render pass transition rules.
static bool spirv_begin_dynamic_scope(VkCommandBuffer buffer, const osvgpu_render_scope &scope)
{
    if (!attachment_work_enabled(buffer->owner) || buffer->graphics_target ||
        scope.color_count != 1 || !scope.colors[0].view || scope.layers != 1 ||
        (scope.colors[0].layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
            scope.colors[0].layout != VK_IMAGE_LAYOUT_GENERAL) ||
        scope.colors[0].format != VK_FORMAT_R8G8B8A8_UNORM)
        return false;
    AcquireSRWLockShared(&buffer->owner->sync_lock);
    const auto color = find_live_image_view(buffer->owner, scope.colors[0].view);
    const auto &attachment = scope.depth.view ? scope.depth : scope.stencil;
    const auto depth = find_live_image_view(buffer->owner, attachment.view);
    bool valid = color && color->image->graphics_id && (!attachment.view ||
        (depth && depth->image->graphics_id && depth->image->samples == color->image->samples));
#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
    buffer->graphics_resolve_source = buffer->graphics_resolve_destination = nullptr;
    if (valid && attachment.resolve_mode != VK_RESOLVE_MODE_NONE) {
        const auto destination = find_live_image_view(buffer->owner, attachment.resolve_view);
        valid = depth && destination && !scope.view_mask &&
            depth->range.baseArrayLayer == 0 && destination->range.baseArrayLayer == 0 &&
            color->image->samples == VK_SAMPLE_COUNT_4_BIT;
        if (valid) {
            buffer->graphics_resolve_source = depth->image;
            buffer->graphics_resolve_d24s8 = depth->format == VK_FORMAT_D24_UNORM_S8_UINT;
            buffer->graphics_resolve_destination = destination->image;
            buffer->graphics_resolve_source_id = depth->image->graphics_id;
            buffer->graphics_resolve_destination_id = destination->image->graphics_id;
            buffer->graphics_resolve_initial = buffer->graphics_resolve_final = attachment.resolve_layout;
        }
    } else
#endif
        valid = valid && color->image->samples == VK_SAMPLE_COUNT_1_BIT &&
            attachment.resolve_mode == VK_RESOLVE_MODE_NONE;
    if (valid) {
        buffer->graphics_target = color->image->graphics_id;
        buffer->graphics_framebuffer = osvgpu_inherited_target;
        buffer->graphics_rendering_samples = color->image->samples;
        buffer->graphics_color_reference_layout = scope.colors[0].layout;
        buffer->graphics_base_layer = color->range.baseArrayLayer;
        buffer->graphics_depth = depth ? depth->image->graphics_id : 0;
        buffer->graphics_depth_format = depth ? depth->format : VK_FORMAT_UNDEFINED;
        buffer->graphics_depth_base_layer = depth ? depth->range.baseArrayLayer : 0;
        buffer->graphics_depth_reference_layout = attachment.layout;
    }
    ReleaseSRWLockShared(&buffer->owner->sync_lock);
    if (!valid) return false;

    buffer->graphics_render_area = scope.area;
    buffer->graphics_drew = false;
    buffer->graphics_view_mask = scope.view_mask;
    buffer->graphics_contents = (scope.flags & VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT) ?
        VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS : VK_SUBPASS_CONTENTS_INLINE;
    record_attachment_layout(buffer, scope.colors[0].layout, scope.colors[0].layout);
    if (depth) record_attachment_layout(buffer, attachment.layout, attachment.layout, true);
    if (!(scope.flags & VK_RENDERING_RESUMING_BIT)) {
        if (scope.colors[0].load_op == VK_ATTACHMENT_LOAD_OP_CLEAR)
            record_attachment_clear(buffer, scope.area, scope.colors[0].clear.color);
        const bool clear_depth = scope.depth.view && scope.depth.load_op == VK_ATTACHMENT_LOAD_OP_CLEAR;
        const bool clear_stencil = scope.stencil.view && scope.stencil.load_op == VK_ATTACHMENT_LOAD_OP_CLEAR;
        if (clear_depth || clear_stencil)
            record_depth_clear(buffer, scope.area, scope.depth.clear.depthStencil.depth,
                scope.stencil.clear.depthStencil.stencil,
                (clear_depth ? OSVGPU_CLEAR_DEPTH_ASPECT : 0u) |
                (clear_stencil ? OSVGPU_CLEAR_STENCIL_ASPECT : 0u));
    }
    return !buffer->bad_command;
}

static void spirv_end_dynamic_scope(VkCommandBuffer buffer, [[maybe_unused]] const osvgpu_render_scope &scope)
{
#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
    if (!(scope.flags & VK_RENDERING_SUSPENDING_BIT)) record_d16_resolve_work(buffer);
#endif
    buffer->graphics_target = buffer->graphics_depth = 0;
    buffer->graphics_color_reference_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    buffer->graphics_framebuffer = 0;
    buffer->graphics_view_mask = buffer->graphics_base_layer = buffer->graphics_depth_base_layer = 0;
    buffer->graphics_contents = VK_SUBPASS_CONTENTS_INLINE;
}
#endif

static VKAPI_ATTR void VKAPI_CALL spirv_cmd_bind_vertex_buffers(VkCommandBuffer buffer,
    uint32_t first, uint32_t count, const VkBuffer *vertices, const VkDeviceSize *offsets)
{
    record_vertex_binding(buffer, first, count, vertices, offsets, nullptr, nullptr, false);
}

static bool graphics_vertex_range_fits(uint64_t end, uint32_t stride, VkDeviceSize bytes)
{
    return bytes >= 16 && (!stride || end - 1 <= (bytes - 16) / stride);
}

// Resolve only the depth state consumed by this draw. Zero compare selects
// the color-only path, including when a D16 attachment is bound.
static bool resolve_draw_depth(VkPipeline pipeline, const osvgpu_dynamic_state *state,
    uint32_t &compare, bool &write)
{
    const auto &fixed = pipeline->raster;
    bool test = pipeline->depth_test;
    if (fixed.is_dynamic(OSVGPU_DYN_DEPTH_TEST_ENABLE)) {
        if (!state || !state->is_set(OSVGPU_DYN_DEPTH_TEST_ENABLE)) return false;
        test = state->depth_test_enable;
    }
    if (!test) return true;

    VkCompareOp op = pipeline->depth_compare;
    if (fixed.is_dynamic(OSVGPU_DYN_DEPTH_COMPARE_OP)) {
        if (!state || !state->is_set(OSVGPU_DYN_DEPTH_COMPARE_OP)) return false;
        op = state->depth_compare_op;
    }
    write = pipeline->depth_write;
    if (fixed.is_dynamic(OSVGPU_DYN_DEPTH_WRITE_ENABLE)) {
        if (!state || !state->is_set(OSVGPU_DYN_DEPTH_WRITE_ENABLE)) return false;
        write = state->depth_write_enable;
    }
    compare = static_cast<uint32_t>(op) + 1;
    return true;
}

static bool resolve_draw_stencil(VkPipeline pipeline, const osvgpu_dynamic_state *state,
    osvgpu_spirv_stencil_face (&faces)[2])
{
    const auto &fixed = pipeline->raster;
    for (uint32_t face = 0; face < 2; ++face) {
        const VkStencilFaceFlags bit = 1u << face;
        auto value = pipeline->stencil[face];
        if (!pipeline->stencil_test) {
            faces[face] = {1, 1, 1, 8, 0, 0, 0};
            continue;
        }
        if (fixed.is_dynamic(osvgpu_raster_stencil_compare_mask)) {
            if (!state || !(state->stencil_compare_mask_faces & bit)) return false;
            value.compareMask = state->stencil[face].compare_mask;
        }
        if (fixed.is_dynamic(osvgpu_raster_stencil_write_mask)) {
            if (!state || !(state->stencil_write_mask_faces & bit)) return false;
            value.writeMask = state->stencil[face].write_mask;
        }
        if (fixed.is_dynamic(osvgpu_raster_stencil_reference)) {
            if (!state || !(state->stencil_reference_faces & bit)) return false;
            value.reference = state->stencil[face].reference;
        }
        if (value.failOp > VK_STENCIL_OP_DECREMENT_AND_WRAP ||
            value.depthFailOp > VK_STENCIL_OP_DECREMENT_AND_WRAP ||
            value.passOp > VK_STENCIL_OP_DECREMENT_AND_WRAP ||
            value.compareOp > VK_COMPARE_OP_ALWAYS) return false;
        faces[face] = {static_cast<uint32_t>(value.failOp) + 1,
            static_cast<uint32_t>(value.depthFailOp) + 1, static_cast<uint32_t>(value.passOp) + 1,
            static_cast<uint32_t>(value.compareOp) + 1, value.compareMask & 255u,
            value.writeMask & 255u, value.reference & 255u};
    }
    return true;
}

// The bias of a D16 draw whose depth test is enabled. All zero means the draw
// has no offset: bias is disabled, or both factors are zero. False means a
// dynamic value the draw consumes is unset, or has a value this device cannot
// draw: depthBiasClamp is FALSE, so an enabled bias has clamp zero, and the
// packet's constant factor is at most 2^31 in magnitude.
static bool resolve_draw_depth_bias(VkPipeline pipeline, const osvgpu_dynamic_state *state,
    osvgpu_spirv_depth_bias &bias)
{
    const auto &fixed = pipeline->raster;
    bool enable = fixed.depth_bias_enable;
    if (fixed.is_dynamic(OSVGPU_DYN_DEPTH_BIAS_ENABLE)) {
        if (!state || !state->is_set(OSVGPU_DYN_DEPTH_BIAS_ENABLE)) return false;
        enable = state->depth_bias_enable != VK_FALSE;
    }
    if (!enable) return true;

    float constant = fixed.depth_bias_constant, clamp = fixed.depth_bias_clamp,
        slope = fixed.depth_bias_slope;
    if (fixed.is_dynamic(OSVGPU_DYN_DEPTH_BIAS)) {
        if (!state || !state->is_set(OSVGPU_DYN_DEPTH_BIAS)) return false;
        constant = state->depth_bias_constant;
        clamp = state->depth_bias_clamp;
        slope = state->depth_bias_slope;
    }
    // Written so that a NaN fails.
    if (!(std::fabs(constant) <= 2147483648.0f) || !std::isfinite(slope) || clamp != 0.0f)
        return false;
    if (constant == 0.0f && slope == 0.0f) return true;
    bias = {graphics_float_bits(constant), graphics_float_bits(slope), 0};
    return true;
}

// With "deferred", the counts are placeholders that execution replaces with
// values read from a buffer (vulkan/draw_indirect.inc).
static VkRecordedCommand *record_graphics_draw(VkCommandBuffer buffer, uint32_t vertices,
    uint32_t instances, uint32_t first, uint32_t first_instance,
    VkBuffer indices, int32_t vertex_offset, bool deferred = false)
{
    if (!command_buffer_recording(buffer)) return nullptr;
    if (!deferred && (!vertices || !instances)) return nullptr;
    VkPipeline pipeline = nullptr;
    for (auto *item = buffer->commands; item; item = item->next) {
        if (item->type == osvgpu_recorded_command_type::execute)
            pipeline = nullptr;
        else if (item->type == osvgpu_recorded_command_type::bind_pipeline &&
                 item->bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS)
            pipeline = item->pipeline;
    }
    // The command buffer is externally synchronized for this private stream.
    const bool extended = buffer->owner->transfer->backend.spirv_extended;
    const uint64_t end = uint64_t(first) + vertices;
    osvgpu_raster_draw raster{};
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
    if (pipeline && pipeline->pipeline_view_mask != buffer->graphics_view_mask) {
        buffer->bad_command = true;
        return nullptr;
    }
#endif
    const bool generated = pipeline && pipeline->draw_ids == OSVGPU_SPIRV_VERTEX_INDEX &&
        pipeline->draw_packet.vertex_inputs == 0;
    if (generated && (indices || deferred || instances != 1 || first_instance)) {
        buffer->bad_command = true;
        return nullptr;
    }
    if (!buffer->graphics_target || !pass_takes_inline_work(buffer) ||
        (buffer->graphics_drew && !attachment_work_enabled(buffer->owner)) || (!generated && !buffer->graphics_vertices) ||
        !pipeline || pipeline->depth_attachment != (buffer->graphics_depth != 0) ||
        pipeline->msaa4 != buffer->graphics_msaa4 ||
        (pipeline->depth_attachment && pipeline->depth_format != buffer->graphics_depth_format) ||
        !graphics_pipeline_in_subpass(buffer, pipeline) ||
        !raster_resolve_draw(buffer, pipeline->raster, raster) ||
        (!extended && (indices || first || first_instance || vertices != 3 || instances != 1))) {
        buffer->bad_command = true;
        return nullptr;
    }
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    if (!input_attachment_draw_supported(pipeline->input_attachment, false, 0, first_instance)) {
        buffer->bad_command = true;
        return nullptr;
    }
#endif
    if (!d24s8_draw_supported(pipeline->depth_format == VK_FORMAT_D24_UNORM_S8_UINT,
            pipeline->per_instance, pipeline->draw_ids, first_instance, instances)) {
        buffer->bad_command = true;
        return nullptr;
    }
    // The rules of consuming the bound vertex range. Attribute addresses are
    // multiples of the four-byte component, and without the raster profile only
    // offset zero can be encoded. A fetch is 16 bytes at stride times index.
    const VkDeviceSize offset = buffer->graphics_binding.offset;
    const VkDeviceSize bound = buffer->graphics_binding.end - offset;
    const uint64_t instance_end = uint64_t(first_instance) + instances;
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
    if (buffer->graphics_view_mask && instance_end > uint64_t(osvgpu_multiview_instance_limit) + 1) {
        buffer->bad_command = true;
        return nullptr;
    }
#endif
    const bool instance_packet = pipeline->per_instance || pipeline->draw_ids;
    if (!generated && ((instance_packet && (offset || raster.stride != 16)) ||
        instance_end > uint64_t(UINT32_MAX) + 1 ||
        (!deferred && pipeline->per_instance &&
            !graphics_vertex_range_fits(instance_end, raster.stride, bound)) ||
        offset % 4 || raster.stride % 4 || (offset && !raster_enabled(buffer->owner)) ||
        bound < 16 ||
        (!deferred &&
            (indices ? buffer->graphics_index_offset + end * buffer->graphics_index_element_bytes > indices->size
                     : !pipeline->per_instance && !graphics_vertex_range_fits(end, raster.stride, bound))))) {
        buffer->bad_command = true;
        return nullptr;
    }
    auto state = pipeline->draw_packet.state;
    const auto *dynamic = buffer->dynamic_state;
    osvgpu_depth_range depth = pipeline->raster.depth;
    const auto viewport_rules = graphics_viewport_rules(buffer->owner,
        raster_enabled(buffer->owner));
    if (!raster.discard && ((pipeline->dynamic_viewport &&
            (!dynamic || !(dynamic->viewport_mask & 1) || !graphics_viewport(dynamic->viewports[0],
                graphics_color_extent(extended, viewport_rules.large_bounds),
                viewport_rules, state, depth))) ||
        (pipeline->dynamic_scissor &&
            (!dynamic || !(dynamic->scissor_mask & 1) || !graphics_scissor(dynamic->scissors[0], state))))) {
        buffer->bad_command = true;
        return nullptr;
    }
    if (attachment_work_enabled(buffer->owner)) {
        osvgpu_spirv_draw area{};
        graphics_scissor(buffer->graphics_render_area, area);
        state.scissor[0] = std::max(state.scissor[0], area.scissor[0]);
        state.scissor[1] = std::max(state.scissor[1], area.scissor[1]);
        state.scissor[2] = std::min(state.scissor[2], area.scissor[2]);
        state.scissor[3] = std::min(state.scissor[3], area.scissor[3]);
    }
    // A zero-height viewport has no area.
    if (!(state.scale[1] & 0x7fffffffu)) raster.empty = true;
    state.first_vertex = first;
    state.vertex_count = raster.empty ? 0 : vertices;
    if (raster_enabled(buffer->owner)) {
        if (!raster.empty) state.stride = raster.stride;
        raster.packet.depth_min = depth.low;
        raster.packet.depth_max = depth.high;
        raster.uses_packet |= !raster.empty && !graphics_fixed_transform(state);
        // One buffer for both roles with a narrower vertex range needs the
        // packet that keeps the two bounds apart.
        raster.uses_packet |= !raster.empty && indices && indices == buffer->graphics_vertices &&
            buffer->graphics_binding.end != indices->size;
    }
    if (!generated && instance_packet && !raster.empty &&
        (raster.uses_packet || raster.uses_output || (raster.restart && indices))) {
        buffer->bad_command = true;
        return nullptr;
    }
    uint32_t depth_compare = 0;
    bool depth_write = false;
    if (pipeline->depth_attachment && !raster.discard &&
        !resolve_draw_depth(pipeline, dynamic, depth_compare, depth_write)) {
        buffer->bad_command = true;
        return nullptr;
    }
    const bool packed = pipeline->depth_format == VK_FORMAT_D24_UNORM_S8_UINT;
    osvgpu_spirv_stencil_face stencil[2]{};
    if (packed && !raster.discard && !resolve_draw_stencil(pipeline, dynamic, stencil)) {
        buffer->bad_command = true;
        return nullptr;
    }
    // Only the depth test reads the biased fragment depth.
    osvgpu_spirv_depth_bias depth_bias{};
    if (depth_compare && (!resolve_draw_depth_bias(pipeline, dynamic, depth_bias) ||
            (osvgpu_spirv_depth_bias_present(&depth_bias) &&
                (packed || !buffer->owner->transfer->backend.spirv_depth_bias)))) {
        buffer->bad_command = true;
        return nullptr;
    }
    osvgpu_draw_fragment_state fragment{};
    if (!raster.discard && !resolve_draw_fragment_state(dynamic, pipeline->fragment, fragment)) {
        buffer->bad_command = true;
        return nullptr;
    }
    // As at pipeline creation: 4x storage cannot be preserved through the host.
    if (buffer->graphics_msaa4 && fragment.preserve_channels) {
        buffer->bad_command = true;
        return nullptr;
    }
    if ((depth_compare || pipeline->stencil_test) && !raster.empty) {
        // The fixed D16 packet can preserve a static color mask via the
        // fragment restriction path.
        if (!pipeline->raster.is_dynamic(osvgpu_raster_color_write_mask)) {
            fragment.preserve_channels |= 15u & ~raster.output.blend.write_mask;
            raster.uses_output = raster.output.polygon_mode || raster.output.blend.enable;
        }
        const bool depth_instancing = instance_packet &&
            buffer->owner->transfer->backend.spirv_depth_instancing;
        if ((instance_packet && !depth_instancing) ||
            (indices && (!depth_instancing || indices == buffer->graphics_vertices)) ||
            raster.uses_packet || raster.uses_output) {
            buffer->bad_command = true;
            return nullptr;
        }
    }
    // A draw that cannot change anything is recorded all the same: it is
    // validated at submission, and a sample count stays unknown.
    auto *command = record_render_pass_work(buffer);
    if (!command) return nullptr;
    command->conditional_applies = true;
    if (pipeline->raster.output.no_depth_clip)
        state.stride |= OSVGPU_SPIRV_DRAW_NO_DEPTH_CLIP;
    if (pipeline->raster.output.negative_one_to_one) {
        float z_scale, z_offset;
        std::memcpy(&z_scale, &state.scale[2], sizeof(z_scale));
        std::memcpy(&z_offset, &state.offset[2], sizeof(z_offset));
        state.scale[2] = graphics_float_bits(z_scale / 2);
        state.offset[2] = graphics_float_bits(z_offset + z_scale / 2);
        state.stride |= OSVGPU_SPIRV_DRAW_NEGATIVE_ONE_TO_ONE;
    }
    command->draw_state = state;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    if (buffer->graphics_pass.color_count[buffer->graphics_pass.subpass] > 1) {
        if (indices || offset || raster.uses_packet || raster.uses_output || instance_packet ||
            buffer->query_pool || pipeline->uniform_layout_count || pipeline->graphics_push_layout.count) {
            buffer->bad_command = true;
            return nullptr;
        }
        if (!buffer->graphics_inherit.active)
            record_color_outputs(buffer->graphics_pass, *command);
    }
#endif
    if (deferred && raster.empty) fragment.no_coverage = true;
    command->draw_depth_compare = depth_compare;
    command->draw_depth_write = depth_write;
    command->draw_stencil_test = pipeline->stencil_test;
    const auto face = pipeline->raster.is_dynamic(OSVGPU_DYN_FRONT_FACE) && dynamic ?
        dynamic->front_face : pipeline->raster.front_face;
    command->draw_stencil_front_ccw = face == VK_FRONT_FACE_COUNTER_CLOCKWISE;
    std::copy_n(stencil, 2, command->draw_stencil);
    command->draw_depth_bias = depth_bias;
    command->draw_fragment = fragment;
    command->draw_vertex_bytes = bound;
    command->draw_vertex_stride = raster.stride;
    command->draw_instances = instances;
    command->draw_first_instance = first_instance;
    command->draw_raster = raster.packet;
    if (generated) command->draw_raster.vertex_offset = 0;
    command->draw_uses_raster = raster.uses_packet;
    command->draw_output = raster.output;
    // Restart has an effect only on an indexed draw.
    const bool restart = raster.restart && indices;
    if (restart) command->draw_output.flags = OSVGPU_SPIRV_OUTPUT_PRIMITIVE_RESTART;
    command->draw_uses_output = !raster.empty && (raster.uses_output || restart);
    command->source = generated ? VK_NULL_HANDLE : buffer->graphics_vertices;
    if (indices) {
        command->draw_indices = indices;
        // The two views have their own bounds even in one buffer: the indices
        // end with the buffer, the vertices with the bound range.
        command->draw_index = {static_cast<uint32_t>(buffer->graphics_index_offset),
            buffer->graphics_index_element_bytes, static_cast<uint32_t>(indices->size),
            static_cast<uint32_t>(buffer->graphics_binding.end), vertex_offset};
    }
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    if (pipeline->input_attachment) {
        const auto &scope = buffer->graphics_pass;
        if (!scope.subpass_count || offset || command->draw_indices ||
            command->draw_uses_raster || command->draw_uses_output ||
            command->draw_depth_compare || buffer->query_pool) {
            buffer->bad_command = true;
            return nullptr;
        }
        command->draw_input_mask = pipeline->input_mask;
        for (uint32_t slot = 0; slot < OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS; ++slot) {
            if (!(pipeline->input_mask & (1u << slot))) continue;
            if (!scope.input[scope.subpass][slot]) {
                buffer->bad_command = true;
                return nullptr;
            }
            const auto &input = scope.attachments[scope.input[scope.subpass][slot] - 1];
            command->draw_inputs[slot] = {input.image, input.base_layer, input.layer_count, input.read_layout};
        }
    }
#endif
    command->pipeline = pipeline; // The preceding bind record holds the reference.
    buffer->graphics_drew = true;
    return command;
}


static VKAPI_ATTR void VKAPI_CALL cmd_draw(VkCommandBuffer buffer,
    uint32_t vertices, uint32_t instances, uint32_t first, uint32_t first_instance)
{
    record_graphics_draw(buffer, vertices, instances, first, first_instance, nullptr, 0);
}

static VKAPI_ATTR void VKAPI_CALL spirv_cmd_bind_index_buffer(VkCommandBuffer buffer,
    VkBuffer indices, VkDeviceSize offset, VkIndexType type)
{
    if (!command_buffer_recording(buffer)) return;
    const uint32_t element = index_element_bytes(buffer->owner, type);
    if (!indices || indices->owner != buffer->owner ||
        !(indices->usage & VK_BUFFER_USAGE_INDEX_BUFFER_BIT) ||
        !element || offset >= indices->size || offset % element) {
        buffer->bad_command = true;
        return;
    }
    buffer->graphics_indices = indices;
    buffer->graphics_index_offset = offset;
    buffer->graphics_index_element_bytes = element;
}

static VKAPI_ATTR void VKAPI_CALL cmd_draw_indexed(VkCommandBuffer buffer,
    uint32_t count, uint32_t instances, uint32_t first, int32_t offset, uint32_t first_instance)
{
    if (!command_buffer_recording(buffer)) return;
    if (!buffer->graphics_indices) {
        buffer->bad_command = true;
        return;
    }
    record_graphics_draw(buffer, count, instances, first, first_instance, buffer->graphics_indices, offset);
}

static PFN_vkVoidFunction indexed_graphics_proc_addr(const char *name)
{
    if (!std::strcmp(name, "vkCmdBindIndexBuffer"))
        return reinterpret_cast<PFN_vkVoidFunction>(spirv_cmd_bind_index_buffer);
    if (!std::strcmp(name, "vkCmdDrawIndexed"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_draw_indexed);
    return nullptr;
}

static PFN_vkVoidFunction spirv_graphics_proc_addr(const char *name, bool indexed, bool attachment_work)
{
    if (attachment_work && !std::strcmp(name, "vkCmdClearAttachments"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_clear_attachments);
    if (indexed)
        if (auto command = indexed_graphics_proc_addr(name)) return command;
#define GRAPHICS_PROC(vk_name, function) \
    if (!std::strcmp(name, #vk_name)) return reinterpret_cast<PFN_vkVoidFunction>(function)
    GRAPHICS_PROC(vkCreateGraphicsPipelines, create_graphics_pipelines);
    GRAPHICS_PROC(vkDestroyPipeline, destroy_pipeline);
    GRAPHICS_PROC(vkCmdBindPipeline, cmd_bind_pipeline);
    GRAPHICS_PROC(vkCmdBeginRenderPass, spirv_cmd_begin_render_pass);
    GRAPHICS_PROC(vkCmdNextSubpass, spirv_cmd_next_subpass);
    GRAPHICS_PROC(vkCmdEndRenderPass, spirv_cmd_end_render_pass);
    GRAPHICS_PROC(vkCmdBindVertexBuffers, spirv_cmd_bind_vertex_buffers);
    GRAPHICS_PROC(vkCmdDraw, cmd_draw);
#undef GRAPHICS_PROC
    return event_query_proc_addr(name);
}
