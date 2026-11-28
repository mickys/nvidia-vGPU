static bool attachment_work_enabled(VkDevice device)
{
    return graphics_enabled(device) && device->transfer->backend.spirv_attachment_work;
}

static uint32_t graphics_float_bits(float value)
{
    uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static bool graphics_viewport_axis(float origin, float size, uint32_t limit)
{
    // Subtract the larger operand from the bound. This also catches an
    // arbitrarily small positive operand when the larger equals the bound.
    return origin >= 0 && size > 0 &&
        double(std::min(origin, size)) <= double(limit) - std::max(origin, size);
}

static bool graphics_viewport(const VkViewport &vp, VkExtent3D extent, osvgpu_spirv_draw &state)
{
    // The reported viewport coordinate bound is shared by both axes.
    if (vp.width > extent.width || vp.height > extent.height ||
        !graphics_viewport_axis(vp.x, vp.width, extent.width) ||
        !graphics_viewport_axis(vp.y, vp.height, extent.width) ||
        vp.minDepth != 0 || vp.maxDepth != 1)
        return false;
    state.scale[0] = graphics_float_bits(vp.width / 2);
    state.scale[1] = graphics_float_bits(vp.height / 2);
    state.scale[2] = graphics_float_bits(1);
    state.offset[0] = graphics_float_bits(vp.x + vp.width / 2);
    state.offset[1] = graphics_float_bits(vp.y + vp.height / 2);
    return true;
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
    bool extended, bool restrict_draws, uint32_t restriction_enabled,
    osvgpu_wddm_spirv_draw &packet, bool &dynamic_viewport, bool &dynamic_scissor,
    osvgpu_pipeline_fragment_state &fragment)
{
    const auto *v = info.pVertexInputState;
    const auto *i = info.pInputAssemblyState;
    const auto *p = info.pViewportState;
    const auto *r = info.pRasterizationState;
    const auto *m = info.pMultisampleState;
    const auto *b = info.pColorBlendState;
    if (info.stageCount != 2 || info.subpass ||
        info.pTessellationState ||
        !v || !skip_create_info_chain(v->pNext) || v->flags || v->vertexBindingDescriptionCount != 1 ||
        v->vertexAttributeDescriptionCount != 1 || !i || !skip_create_info_chain(i->pNext) || i->flags ||
        i->topology != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST || i->primitiveRestartEnable ||
        !p || !skip_create_info_chain(p->pNext) || p->flags || p->viewportCount != 1 || p->scissorCount != 1 ||
        !r || !skip_create_info_chain(r->pNext) || r->flags || r->depthClampEnable || r->rasterizerDiscardEnable ||
        r->polygonMode != VK_POLYGON_MODE_FILL || r->cullMode || r->depthBiasEnable ||
        r->lineWidth != 1.0f || !m || !skip_create_info_chain(m->pNext) || m->flags ||
        m->rasterizationSamples != VK_SAMPLE_COUNT_1_BIT || m->sampleShadingEnable ||
        m->alphaToCoverageEnable || m->alphaToOneEnable ||
        !b || b->flags || b->logicOpEnable || b->attachmentCount != 1 ||
        b->pAttachments[0].blendEnable)
        return false;
    const auto &binding = v->pVertexBindingDescriptions[0];
    const auto &attr = v->pVertexAttributeDescriptions[0];
    if (binding.binding || binding.stride != 16 || binding.inputRate != VK_VERTEX_INPUT_RATE_VERTEX ||
        attr.binding || attr.location || attr.offset || attr.format != VK_FORMAT_R32G32B32A32_SFLOAT)
        return false;
    const auto extent = graphics_max_extent(extended);
    if (const auto *dynamic = info.pDynamicState) {
        if (!extended) return false;
        // Viewport, scissor and the five states of fragment_restriction.inc.
        if (!skip_create_info_chain(dynamic->pNext) || dynamic->flags || dynamic->dynamicStateCount > 7 ||
            (dynamic->dynamicStateCount && !dynamic->pDynamicStates))
            return false;
        for (uint32_t i = 0; i < dynamic->dynamicStateCount; ++i) {
            switch (dynamic->pDynamicStates[i]) {
            case VK_DYNAMIC_STATE_VIEWPORT:
                if (dynamic_viewport) return false;
                dynamic_viewport = true;
                break;
            case VK_DYNAMIC_STATE_SCISSOR:
                if (dynamic_scissor) return false;
                dynamic_scissor = true;
                break;
            default: {
                bool handled = false;
                if (!restriction_dynamic_state(dynamic->pDynamicStates[i],
                        restriction_enabled, fragment, handled) || !handled)
                    return false;
            }
            }
        }
    }
    if (!restriction_pipeline_state(info, restriction_enabled, restrict_draws, fragment))
        return false;
    if ((!dynamic_viewport && (!p->pViewports || !graphics_viewport(p->pViewports[0], extent, packet.state))) ||
        (!dynamic_scissor && (!p->pScissors || !graphics_scissor(p->pScissors[0], packet.state))))
        return false;
    if (!extended && (packet.state.scissor[2] > static_cast<int32_t>(extent.width) ||
        packet.state.scissor[3] > static_cast<int32_t>(extent.height) ||
        packet.state.scissor[0] == packet.state.scissor[2] ||
        packet.state.scissor[1] == packet.state.scissor[3]))
        return false;
    packet.state.stride = 16;
    return true;
}

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" bool osvgpu_vulkan_fixture_graphics_pipeline_state(const VkGraphicsPipelineCreateInfo &info)
{
    osvgpu_wddm_spirv_draw packet{};
    bool dynamic_viewport = false, dynamic_scissor = false;
    osvgpu_pipeline_fragment_state fragment{};
    return !info.flags && graphics_pipeline_state(info, true, false, 0, packet,
        dynamic_viewport, dynamic_scissor, fragment);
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
    VkDescriptorSetLayoutBinding (&uniform_layout)[2], uint32_t &uniform_layout_count,
    osvgpu_graphics_push_layout &push_layout)
{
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
        if (set.flags || !set.binding_count || set.binding_count > 2)
            return VK_ERROR_FEATURE_NOT_PRESENT;
        VkShaderStageFlags occupied = 0;
        for (uint32_t i = 0; i < set.binding_count; ++i) {
            const auto &binding = set.bindings[i];
            if (binding.descriptorType != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
                binding.descriptorCount != 1 || (occupied & binding.stageFlags) ||
                (binding.stageFlags & ~(VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT)))
                return VK_ERROR_FEATURE_NOT_PRESENT;
            occupied |= binding.stageFlags;
            uniform_layout[i] = binding;
        }
        uniform_layout_count = set.binding_count;
    }
    for (uint32_t i = 0; i < 2; ++i) {
        const auto &stage = info.pStages[i];
        const bool vertex = stage.stage == VK_SHADER_STAGE_VERTEX_BIT;
        VkShaderModule module = find_shader_module(device, stage.module);
        if ((!vertex && stage.stage != VK_SHADER_STAGE_FRAGMENT_BIT) || !module ||
            !skip_create_info_chain(stage.pNext) || stage.flags || stage.pSpecializationInfo || !stage.pName)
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

static VkResult create_spirv_pipeline(VkDevice device, VkPipelineCache cache,
    const VkGraphicsPipelineCreateInfo &info, const VkAllocationCallbacks *allocator, VkPipeline *out)
{
    // graphics_pipeline_state reads the pipeline chain for discard rectangles.
    osvgpu_wddm_spirv_draw packet{};
    bool dynamic_viewport = false, dynamic_scissor = false;
    osvgpu_pipeline_fragment_state fragment{};
    if (!info.pStages || !osvgpu_pipeline_flags_supported(device->introspection, info.flags) ||
        !graphics_pipeline_state(info, device->transfer->backend.spirv_extended,
            attachment_work_enabled(device), device->fragment_restriction,
            packet, dynamic_viewport, dynamic_scissor, fragment))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    osvgpu_spirv_request requests[2]{};
    VkDescriptorSetLayoutBinding uniform_layout[2]{};
    uint32_t uniform_layout_count = 0;
    osvgpu_graphics_push_layout push_layout{};
    uint8_t identifier[VK_UUID_SIZE]{};
    AcquireSRWLockShared(&device->sync_lock);
    const auto pass = find_render_pass(device, info.renderPass);
    const bool depth = rgba8_subpass(pass, true) && device->transfer->backend.spirv_depth_draw;
    const auto *ds = info.pDepthStencilState;
    const bool depth_test = depth && ds && ds->depthTestEnable;
    const bool valid_depth_state = depth ? ds &&
        ds->sType == VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO &&
        skip_create_info_chain(ds->pNext) && !ds->flags &&
        !ds->depthBoundsTestEnable && !ds->stencilTestEnable &&
        (!depth_test || (ds->depthCompareOp >= VK_COMPARE_OP_NEVER &&
            ds->depthCompareOp <= VK_COMPARE_OP_ALWAYS)) : true;
    VkResult lookup = VK_ERROR_FEATURE_NOT_PRESENT;
    if ((depth || rgba8_subpass(pass)) && valid_depth_state)
        lookup = graphics_shader_requests(device, cache, info, requests,
            uniform_layout, uniform_layout_count, push_layout);
    if (lookup == VK_SUCCESS)
        identify_graphics_pipeline(requests, uniform_layout, uniform_layout_count,
            push_layout, packet, dynamic_viewport, dynamic_scissor, depth,
            depth_test ? static_cast<uint32_t>(ds->depthCompareOp) + 1 : 0,
            depth_test && ds->depthWriteEnable, fragment, identifier);
    ReleaseSRWLockShared(&device->sync_lock);
    if (lookup != VK_SUCCESS) return lookup;
    if (depth_test && !device->transfer->backend.spirv_depth_uniform_draw &&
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
    pipeline->depth_attachment = depth;
    if (depth_test) {
        pipeline->depth_compare = static_cast<uint32_t>(ds->depthCompareOp) + 1;
        pipeline->depth_write = ds->depthWriteEnable;
    }
    pipeline->uniform_layout_count = uniform_layout_count;
    pipeline->graphics_push_layout = push_layout;
    std::memcpy(pipeline->uniform_layout, uniform_layout, sizeof(uniform_layout));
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
        if (compile && pipeline->compiler_free) {
            osvgpu_spirv_graphics_resources compiled{};
            auto &pair = compiled.graphics;
            pair.vertex.size = pair.fragment.size = sizeof(pair.vertex);
            pair.vertex.abi = pair.fragment.abi = OSVGPU_COMPILER_ABI;
            char error[256]{};
            using resource_compile_fn = int (*)(const osvgpu_spirv_request *,
                const osvgpu_spirv_request *, osvgpu_spirv_graphics_resources *, char *, uint32_t);
            const bool resource_pipeline = uniform_layout_count || push_layout.count;
            auto resource_address = resource_pipeline ? GetProcAddress(pipeline->compiler_module,
                "osvgpu_compiler_compile_spirv_graphics_resources") : nullptr;
            resource_compile_fn compile_resources;
            std::memcpy(&compile_resources, &resource_address, sizeof(compile_resources));
            int compile_status = resource_pipeline ?
                (compile_resources ? compile_resources(&requests[0], &requests[1], &compiled,
                    error, sizeof(error)) : OSVGPU_COMPILE_UNSUPPORTED) :
                compile(&requests[0], &requests[1], &pair, error, sizeof(error));
            const osvgpu_spirv_resources *stages[] = {&compiled.vertex, &compiled.fragment};
            for (uint32_t stage = 0; compile_status == 0 && stage < 2; ++stage) {
                const auto &resources = *stages[stage];
                const auto flag = stage ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
                if (resources.draw_ids || (stage == 0 && resource_pipeline &&
                        (resources.inputs[0].components != 4 ||
                         resources.inputs[0].format != OSVGPU_SPIRV_INPUT_FLOAT)))
                    compile_status = OSVGPU_COMPILE_UNSUPPORTED;
                const uint32_t mask = stage ? pair.fragment.cb_mask : pair.vertex.cb_mask;
                for (uint32_t slot = 0; slot < OSVGPU_SPIRV_GRAPHICS_CBUFS; ++slot) {
                    if (!(mask & (1u << slot))) continue;
                    const auto &uniform = resources.slot[slot];
                    bool found = false;
                    for (uint32_t i = 0; i < uniform_layout_count; ++i)
                        found |= uniform_layout[i].binding == uniform.binding &&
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
            result = VK_ERROR_INVALID_SHADER_NV;
            if (!compile_status && pair.vertex_inputs == 1) {
                NTSTATUS status = upload_graphics_program(device, pair.vertex, pipeline->graphics_storage[0]);
                if (!status) status = upload_graphics_program(device, pair.fragment, pipeline->graphics_storage[1]);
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
                if (result == VK_SUCCESS)
                    result = capture_graphics_introspection(pipeline, info.flags, identifier, pair);
            } else {
                fprintf(stderr, "osvgpu graphics: compiler status=%d %s\n", compile_status, error);
            }
            if (pair.vertex.code) pipeline->compiler_free(&pair.vertex);
            if (pair.fragment.code) pipeline->compiler_free(&pair.fragment);
        }
    }
    if (result != VK_SUCCESS) {
        release_pipeline(pipeline);
        return result;
    }
    pipeline->draw_packet = packet;
    pipeline->dynamic_viewport = dynamic_viewport;
    pipeline->dynamic_scissor = dynamic_scissor;
    pipeline->fragment = fragment;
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
    VkResult first_error = VK_SUCCESS;
    bool compile_required = false;
    for (uint32_t i = 0; i < count; ++i) {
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
    bool depth = false)
{
    for (auto *framebuffer = device->framebuffers; framebuffer; framebuffer = framebuffer->next) {
        if (framebuffer->graphics_id != command.draw_framebuffer_id) continue;
        if (depth && !framebuffer->graphics_depth) return VK_NULL_HANDLE;
        auto view = find_live_image_view(device, framebuffer->attachments[depth ? 1 : 0]);
        if (!view) return VK_NULL_HANDLE;
        auto image = view->image;
        return image->live && !image->destroy_requested &&
            image->graphics_id == (depth ? command.draw_depth_id : command.draw_image_id) ? image : VK_NULL_HANDLE;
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
static VkImage render_pass_target(VkDevice device, const VkRenderPassBeginInfo &info,
    uint64_t &framebuffer_id, VkAttachmentDescription &attachment, bool attachment_work,
    VkImage &depth_image, VkAttachmentDescription &depth_attachment)
{
    auto pass = find_render_pass(device, info.renderPass);
    const bool depth = rgba8_subpass(pass, true) && device->transfer->backend.spirv_depth_draw;
    if (!depth && !rgba8_subpass(pass)) return VK_NULL_HANDLE;
    if (depth) {
        const auto layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depth_attachment = pass->attachments[1];
        if (depth_attachment.flags ||
            (depth_attachment.storeOp != VK_ATTACHMENT_STORE_OP_STORE &&
             depth_attachment.storeOp != VK_ATTACHMENT_STORE_OP_DONT_CARE) ||
            (depth_attachment.loadOp != VK_ATTACHMENT_LOAD_OP_CLEAR &&
             depth_attachment.loadOp != VK_ATTACHMENT_LOAD_OP_LOAD &&
             depth_attachment.loadOp != VK_ATTACHMENT_LOAD_OP_DONT_CARE) ||
            (depth_attachment.initialLayout != VK_IMAGE_LAYOUT_UNDEFINED &&
             depth_attachment.initialLayout != VK_IMAGE_LAYOUT_GENERAL &&
             depth_attachment.initialLayout != VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL &&
             depth_attachment.initialLayout != layout) ||
            (depth_attachment.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD &&
             depth_attachment.initialLayout == VK_IMAGE_LAYOUT_UNDEFINED) ||
            (depth_attachment.finalLayout != layout &&
             depth_attachment.finalLayout != VK_IMAGE_LAYOUT_GENERAL &&
             depth_attachment.finalLayout != VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL) ||
            pass->subpasses[0].depth_stencil->layout != layout)
            return VK_NULL_HANDLE;
    }
    attachment = pass->attachments[0];
    const bool clear = attachment.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR;
    const bool load = attachment_work && attachment.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD;
    const auto color_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    if ((!clear && !load) || attachment.storeOp != VK_ATTACHMENT_STORE_OP_STORE ||
        (attachment.initialLayout != VK_IMAGE_LAYOUT_UNDEFINED &&
            (!attachment_work || (attachment.initialLayout != color_layout &&
                attachment.initialLayout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL))) ||
        (load && attachment.initialLayout == VK_IMAGE_LAYOUT_UNDEFINED) ||
        (attachment.finalLayout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL &&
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
        if (!view || view->type != VK_IMAGE_VIEW_TYPE_2D) return VK_NULL_HANDLE;
        auto image = view->image;
        if (!image->live || image->destroy_requested || !image->graphics_id ||
            !(image->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
            framebuffer->width > image->extent.width ||
            framebuffer->height > image->extent.height ||
            (!attachment_work && (framebuffer->width != image->extent.width ||
                framebuffer->height != image->extent.height))) return VK_NULL_HANDLE;
        if (depth) {
            const auto view = find_live_image_view(device, framebuffer->attachments[1]);
            if (!view || view->format != VK_FORMAT_D16_UNORM) return VK_NULL_HANDLE;
            auto candidate = view->image;
            if (!candidate->live || candidate->destroy_requested || !candidate->graphics_id ||
                framebuffer->width > candidate->extent.width ||
                framebuffer->height > candidate->extent.height)
                return VK_NULL_HANDLE;
            depth_image = candidate;
        }
#ifdef OSVGPU_RECORDING_FIXTURE
        // VUID-vkCmdBeginRenderPass-initialLayout-00898: checked by the recording
        // fixture, like the references in recording_reference_checks.inc.
        if ((attachment.initialLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL ||
                attachment.finalLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) &&
            !(image->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) return VK_NULL_HANDLE;
#endif
        framebuffer_id = framebuffer->graphics_id;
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
        std::memcpy(command->draw_clear, buffer->graphics_clear, sizeof(command->draw_clear));
    }
    return command;
}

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

static VkRecordedCommand *record_depth_clear(VkCommandBuffer buffer, const VkRect2D &rect, float depth)
{
    auto *command = record_render_pass_work(buffer);
    if (!command) return nullptr;
    command->draw_depth_clear = true;
    graphics_scissor(rect, command->draw_state);
    command->draw_depth_value = graphics_float_bits(depth == 0.0f ? 0.0f : depth);
    return command;
}

// The spirv_ prefix separates these from the general recorders of the same
// commands (vulkan/draw_recording.inc). spirv_graphics_proc_addr is consulted
// first, so a graphics-capable device resolves these.
static VKAPI_ATTR void VKAPI_CALL spirv_cmd_begin_render_pass(VkCommandBuffer buffer,
    const VkRenderPassBeginInfo *info, VkSubpassContents contents)
{
    if (!command_buffer_recording(buffer)) return;
    if (!graphics_enabled(buffer->owner) || buffer->graphics_target || !info || !skip_create_info_chain(info->pNext) ||
        info->sType != VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO ||
        contents != VK_SUBPASS_CONTENTS_INLINE) {
        buffer->bad_command = true;
        return;
    }
    const bool attachment_work = attachment_work_enabled(buffer->owner);
    VkAttachmentDescription attachment{}, depth_attachment{};
    VkImage depth_image = VK_NULL_HANDLE;
    AcquireSRWLockShared(&buffer->owner->sync_lock);
    const auto image = render_pass_target(buffer->owner, *info, buffer->graphics_framebuffer,
        attachment, attachment_work, depth_image, depth_attachment);
    const bool clear = attachment.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR;
    const bool clear_depth = depth_image && depth_attachment.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR;
    if (image && (!clear || (info->clearValueCount && info->pClearValues)) &&
        (!clear_depth || (info->clearValueCount >= 2 && info->pClearValues &&
            valid_depth_clear(info->pClearValues[1].depthStencil.depth)))) {
        buffer->graphics_target = image->graphics_id;
        buffer->graphics_depth = depth_image ? depth_image->graphics_id : 0;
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
                VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, true);
            if (clear_depth) record_depth_clear(buffer, info->renderArea, info->pClearValues[1].depthStencil.depth);
        }
        if (clear) record_attachment_clear(buffer, info->renderArea, info->pClearValues[0].color);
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
        !attachment_count || !attachments || !rect_count || !rects) {
        buffer->bad_command = true;
        return;
    }
    for (uint32_t i = 0; i < attachment_count; ++i) {
        const auto &attachment = attachments[i];
        const bool depth = attachment.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT;
        if (depth ? (!buffer->graphics_depth || !valid_depth_clear(attachment.clearValue.depthStencil.depth)) :
            (attachment.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT || attachment.colorAttachment)) {
            buffer->bad_command = true;
            return;
        }
    }
    const auto &area = buffer->graphics_render_area;
    for (uint32_t i = 0; i < rect_count; ++i) {
        const auto &rect = rects[i];
        if (rect.baseArrayLayer || rect.layerCount != 1 ||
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
            auto *command = attachment.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT ?
                record_depth_clear(buffer, rects[i].rect, attachment.clearValue.depthStencil.depth) :
                record_attachment_clear(buffer, rects[i].rect, attachment.clearValue.color);
            // Only explicit attachment clears are subject to conditional rendering.
            if (command) command->conditional_applies = true;
        }
    }
}

static VKAPI_ATTR void VKAPI_CALL spirv_cmd_end_render_pass(VkCommandBuffer buffer)
{
    if (!command_buffer_recording(buffer)) return;
    if (buffer->conditional == osvgpu_conditional_in_pass) buffer->bad_command = true;
    if (!buffer->graphics_target) buffer->bad_command = true;
    else if (attachment_work_enabled(buffer->owner))
        record_attachment_layout(buffer, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, buffer->graphics_final_layout);
    else if (!buffer->graphics_drew) record_render_pass_work(buffer);
    if (buffer->graphics_depth)
        record_attachment_layout(buffer, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            buffer->graphics_depth_final_layout, true);
    buffer->graphics_target = 0;
    buffer->graphics_depth = 0;
}

static VKAPI_ATTR void VKAPI_CALL spirv_cmd_bind_vertex_buffers(VkCommandBuffer buffer,
    uint32_t first, uint32_t count, const VkBuffer *vertices, const VkDeviceSize *offsets)
{
    if (!command_buffer_recording(buffer)) return;
    if (first || count != 1 || !vertices || !offsets || !vertices[0] || offsets[0] ||
        vertices[0]->owner != buffer->owner ||
        !(vertices[0]->usage & VK_BUFFER_USAGE_VERTEX_BUFFER_BIT)) {
        buffer->bad_command = true;
        return;
    }
    buffer->graphics_vertices = vertices[0];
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
    // This pipeline profile accepts only per-vertex input and uses the
    // resource-free compiler export, which does not expose InstanceIndex.
    if (!buffer->graphics_target ||
        (buffer->graphics_drew && !attachment_work_enabled(buffer->owner)) || !buffer->graphics_vertices ||
        buffer->graphics_vertices->size < 16 || !pipeline ||
        pipeline->depth_attachment != (buffer->graphics_depth != 0) ||
        (pipeline->depth_compare && indices) ||
        (!extended && (indices || first || first_instance || vertices != 3 || instances != 1)) ||
        (!deferred &&
            (indices ? buffer->graphics_index_offset + end * buffer->graphics_index_element_bytes > indices->size
                     : end * 16 > buffer->graphics_vertices->size))) {
        buffer->bad_command = true;
        return nullptr;
    }
    auto state = pipeline->draw_packet.state;
    const auto *dynamic = buffer->dynamic_state;
    if ((pipeline->dynamic_viewport &&
            (!dynamic || !(dynamic->viewport_mask & 1) || !graphics_viewport(dynamic->viewports[0], graphics_max_extent(extended), state))) ||
        (pipeline->dynamic_scissor &&
            (!dynamic || !(dynamic->scissor_mask & 1) || !graphics_scissor(dynamic->scissors[0], state)))) {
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
    state.first_vertex = first;
    state.vertex_count = vertices;
    osvgpu_draw_fragment_state fragment;
    if (!resolve_draw_fragment_state(dynamic, pipeline->fragment, fragment)) {
        buffer->bad_command = true;
        return nullptr;
    }
    // A draw that cannot change anything is recorded all the same: it is
    // validated at submission, and a sample count stays unknown.
    auto *command = record_render_pass_work(buffer);
    if (!command) return nullptr;
    command->conditional_applies = true;
    command->draw_state = state;
    command->draw_fragment = fragment;
    command->draw_instances = instances;
    command->source = buffer->graphics_vertices;
    if (indices) {
        command->draw_indices = indices;
        command->draw_index = {static_cast<uint32_t>(buffer->graphics_index_offset),
            buffer->graphics_index_element_bytes, static_cast<uint32_t>(indices->size),
            static_cast<uint32_t>(command->source->size), vertex_offset};
    }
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
    const uint32_t element = type == VK_INDEX_TYPE_UINT16 ? 2 :
        type == VK_INDEX_TYPE_UINT32 ? 4 : 0;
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
    GRAPHICS_PROC(vkCmdEndRenderPass, spirv_cmd_end_render_pass);
    GRAPHICS_PROC(vkCmdBindVertexBuffers, spirv_cmd_bind_vertex_buffers);
    GRAPHICS_PROC(vkCmdDraw, cmd_draw);
#undef GRAPHICS_PROC
    return event_query_proc_addr(name);
}
