static uint32_t graphics_float_bits(float value)
{
    uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static bool graphics_pipeline_state(const VkGraphicsPipelineCreateInfo &info,
    osvgpu_wddm_spirv_draw &packet)
{
    const auto *v = info.pVertexInputState;
    const auto *i = info.pInputAssemblyState;
    const auto *p = info.pViewportState;
    const auto *r = info.pRasterizationState;
    const auto *m = info.pMultisampleState;
    const auto *b = info.pColorBlendState;
    if (info.pNext || info.flags || info.stageCount != 2 || info.subpass ||
        info.pDynamicState || info.pDepthStencilState || info.pTessellationState ||
        !v || v->pNext || v->flags || v->vertexBindingDescriptionCount != 1 ||
        v->vertexAttributeDescriptionCount != 1 || !i || i->pNext || i->flags ||
        i->topology != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST || i->primitiveRestartEnable ||
        !p || p->pNext || p->flags || p->viewportCount != 1 || p->scissorCount != 1 ||
        !r || r->pNext || r->flags || r->depthClampEnable || r->rasterizerDiscardEnable ||
        r->polygonMode != VK_POLYGON_MODE_FILL || r->cullMode || r->depthBiasEnable ||
        r->lineWidth != 1.0f || !m || m->pNext || m->flags ||
        m->rasterizationSamples != VK_SAMPLE_COUNT_1_BIT || m->sampleShadingEnable ||
        m->pSampleMask || m->alphaToCoverageEnable || m->alphaToOneEnable ||
        !b || b->pNext || b->flags || b->logicOpEnable || b->attachmentCount != 1 ||
        b->pAttachments[0].blendEnable || b->pAttachments[0].colorWriteMask != 15)
        return false;
    const auto &binding = v->pVertexBindingDescriptions[0];
    const auto &attr = v->pVertexAttributeDescriptions[0];
    const auto &vp = p->pViewports[0];
    const auto &sc = p->pScissors[0];
    if (binding.binding || binding.stride != 16 || binding.inputRate != VK_VERTEX_INPUT_RATE_VERTEX ||
        attr.binding || attr.location || attr.offset || attr.format != VK_FORMAT_R32G32B32A32_SFLOAT ||
        !(vp.x >= 0 && vp.y >= 0 && vp.width > 0 && vp.height > 0 &&
          vp.x + vp.width <= 32 && vp.y + vp.height <= 24) ||
        vp.minDepth != 0 || vp.maxDepth != 1 || sc.offset.x < 0 || sc.offset.y < 0 ||
        uint64_t(sc.offset.x) + sc.extent.width > 32 || uint64_t(sc.offset.y) + sc.extent.height > 24 ||
        !sc.extent.width || !sc.extent.height)
        return false;
    packet.state.scale[0] = graphics_float_bits(vp.width / 2);
    packet.state.scale[1] = graphics_float_bits(vp.height / 2);
    packet.state.scale[2] = graphics_float_bits(1);
    packet.state.offset[0] = graphics_float_bits(vp.x + vp.width / 2);
    packet.state.offset[1] = graphics_float_bits(vp.y + vp.height / 2);
    packet.state.scissor[0] = sc.offset.x;
    packet.state.scissor[1] = sc.offset.y;
    packet.state.scissor[2] = sc.offset.x + sc.extent.width;
    packet.state.scissor[3] = sc.offset.y + sc.extent.height;
    packet.state.vertex_count = 3;
    packet.state.stride = 16;
    return true;
}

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
    const VkGraphicsPipelineCreateInfo &info, osvgpu_spirv_request (&requests)[2])
{
    VkPipelineLayout layout = find_pipeline_layout(device, info.layout);
    if (!single_rgba8_subpass(find_render_pass(device, info.renderPass)) || !layout ||
        layout->set_layout_count || (cache && !find_pipeline_cache(device, cache)))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    for (uint32_t i = 0; i < 2; ++i) {
        const auto &stage = info.pStages[i];
        const bool vertex = stage.stage == VK_SHADER_STAGE_VERTEX_BIT;
        VkShaderModule module = find_shader_module(device, stage.module);
        if ((!vertex && stage.stage != VK_SHADER_STAGE_FRAGMENT_BIT) || !module ||
            stage.pNext || stage.flags || stage.pSpecializationInfo || !stage.pName)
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
    osvgpu_wddm_spirv_draw packet{};
    if (!info.pStages || !graphics_pipeline_state(info, packet))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    osvgpu_spirv_request requests[2]{};
    AcquireSRWLockShared(&device->sync_lock);
    const VkResult lookup = graphics_shader_requests(device, cache, info, requests);
    ReleaseSRWLockShared(&device->sync_lock);
    if (lookup != VK_SUCCESS) return lookup;
    auto effective = effective_pipeline_cache_allocator(device, allocator);
    auto *pipeline = allocate_vulkan_object<VkPipeline_T>(effective.pfnAllocation ? &effective : nullptr,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!pipeline) return VK_ERROR_OUT_OF_HOST_MEMORY;
    pipeline->owner = device;
    pipeline->allocator = effective;
    pipeline->has_explicit_allocator = allocator != nullptr;
    pipeline->graphics = true;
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
            osvgpu_spirv_graphics pair{};
            pair.vertex.size = pair.fragment.size = sizeof(pair.vertex);
            pair.vertex.abi = pair.fragment.abi = OSVGPU_COMPILER_ABI;
            char error[256]{};
            const int compile_status = compile(&requests[0], &requests[1], &pair, error, sizeof(error));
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
    VkResult first_error = VK_SUCCESS;
    for (uint32_t i = 0; i < count; ++i) {
        out[i] = nullptr;
        const VkResult result = graphics_enabled(device) && valid_pipeline_cache_allocator(allocator) &&
            infos ? create_spirv_pipeline(device, cache, infos[i],
                allocator, &out[i]) : VK_ERROR_FEATURE_NOT_PRESENT;
        if (first_error == VK_SUCCESS) first_error = result;
    }
    return first_error;
}

// Caller holds sync_lock. IDs let a recorded pass reject destroyed and
// recycled framebuffers and attachments without dereferencing old handles.
static VkImage find_graphics_image(VkDevice device, const VkRecordedCommand &command)
{
    for (auto *framebuffer = device->framebuffers; framebuffer; framebuffer = framebuffer->next) {
        if (framebuffer->single_rgba8_id != command.draw_framebuffer_id) continue;
        auto view = find_live_image_view(device, framebuffer->attachments[0]);
        if (!view) return VK_NULL_HANDLE;
        auto image = view->image;
        return image->live && !image->destroy_requested &&
            image->graphics_id == command.draw_image_id ? image : VK_NULL_HANDLE;
    }
    return VK_NULL_HANDLE;
}

// Caller holds sync_lock.
static VkImage render_pass_target(VkDevice device, const VkRenderPassBeginInfo &info,
    uint64_t &framebuffer_id)
{
    auto pass = find_render_pass(device, info.renderPass);
    if (!single_rgba8_subpass(pass)) return VK_NULL_HANDLE;
    const auto &attachment = pass->attachments[0];
    if (attachment.loadOp != VK_ATTACHMENT_LOAD_OP_CLEAR ||
        attachment.storeOp != VK_ATTACHMENT_STORE_OP_STORE ||
        attachment.initialLayout != VK_IMAGE_LAYOUT_UNDEFINED ||
        attachment.finalLayout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL ||
        pass->subpasses[0].colors[0].layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
        return VK_NULL_HANDLE;
    for (auto *framebuffer = device->framebuffers; framebuffer; framebuffer = framebuffer->next) {
        if (framebuffer != info.framebuffer) continue;
        if (!framebuffer->single_rgba8_id || framebuffer->layers != 1 ||
            framebuffer->width != info.renderArea.extent.width ||
            framebuffer->height != info.renderArea.extent.height) return VK_NULL_HANDLE;
        const auto view = find_live_image_view(device, framebuffer->attachments[0]);
        if (!view || view->type != VK_IMAGE_VIEW_TYPE_2D) return VK_NULL_HANDLE;
        auto image = view->image;
        if (!image->live || image->destroy_requested || !image->graphics_id ||
            !(image->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
            framebuffer->width != image->extent.width ||
            framebuffer->height != image->extent.height) return VK_NULL_HANDLE;
        framebuffer_id = framebuffer->single_rgba8_id;
        return image;
    }
    return VK_NULL_HANDLE;
}

static VKAPI_ATTR void VKAPI_CALL cmd_begin_render_pass(VkCommandBuffer buffer,
    const VkRenderPassBeginInfo *info, VkSubpassContents contents)
{
    if (!command_buffer_recording(buffer)) return;
    if (!graphics_enabled(buffer->owner) || buffer->graphics_target || !info || info->pNext ||
        info->sType != VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO ||
        contents != VK_SUBPASS_CONTENTS_INLINE || info->renderArea.offset.x ||
        info->renderArea.offset.y || !info->clearValueCount || !info->pClearValues) {
        buffer->bad_command = true;
        return;
    }
    AcquireSRWLockShared(&buffer->owner->sync_lock);
    const auto image = render_pass_target(buffer->owner, *info, buffer->graphics_framebuffer);
    if (image) buffer->graphics_target = image->graphics_id;
    ReleaseSRWLockShared(&buffer->owner->sync_lock);
    if (!buffer->graphics_target) {
        buffer->bad_command = true;
        return;
    }
    for (unsigned i = 0; i < 4; ++i)
        buffer->graphics_clear[i] = graphics_float_bits(info->pClearValues[0].color.float32[i]);
    buffer->graphics_drew = false;
}

static VkRecordedCommand *record_render_pass_work(VkCommandBuffer buffer)
{
    auto *command = allocate_recorded_command(buffer, osvgpu_recorded_command_type::draw);
    if (command) {
        command->draw_image_id = buffer->graphics_target;
        command->draw_framebuffer_id = buffer->graphics_framebuffer;
        std::memcpy(command->draw_clear, buffer->graphics_clear, sizeof(command->draw_clear));
    }
    return command;
}

static VKAPI_ATTR void VKAPI_CALL cmd_end_render_pass(VkCommandBuffer buffer)
{
    if (!command_buffer_recording(buffer)) return;
    if (!buffer->graphics_target) buffer->bad_command = true;
    else if (!buffer->graphics_drew) record_render_pass_work(buffer);
    buffer->graphics_target = 0;
}

static VKAPI_ATTR void VKAPI_CALL cmd_bind_vertex_buffers(VkCommandBuffer buffer,
    uint32_t first, uint32_t count, const VkBuffer *vertices, const VkDeviceSize *offsets)
{
    if (!command_buffer_recording(buffer)) return;
    if (first || count != 1 || !vertices[0] || offsets[0] ||
        vertices[0]->owner != buffer->owner || vertices[0]->size != 48 ||
        !(vertices[0]->usage & VK_BUFFER_USAGE_VERTEX_BUFFER_BIT)) {
        buffer->bad_command = true;
        return;
    }
    buffer->graphics_vertices = vertices[0];
}

static VKAPI_ATTR void VKAPI_CALL cmd_draw(VkCommandBuffer buffer,
    uint32_t vertices, uint32_t instances, uint32_t first, uint32_t first_instance)
{
    if (!command_buffer_recording(buffer)) return;
    VkPipeline pipeline = nullptr;
    for (auto *item = buffer->commands; item; item = item->next)
        if (item->type == osvgpu_recorded_command_type::bind_pipeline &&
            item->bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS) pipeline = item->pipeline;
    if (!buffer->graphics_target || buffer->graphics_drew || !buffer->graphics_vertices ||
        !pipeline || vertices != 3 || instances != 1 || first || first_instance) {
        buffer->bad_command = true;
        return;
    }
    auto *command = record_render_pass_work(buffer);
    if (!command) return;
    command->source = buffer->graphics_vertices;
    command->pipeline = pipeline; // The preceding bind record holds the reference.
    buffer->graphics_drew = true;
}


static PFN_vkVoidFunction spirv_graphics_proc_addr(const char *name)
{
#define GRAPHICS_PROC(vk_name, function) \
    if (!std::strcmp(name, #vk_name)) return reinterpret_cast<PFN_vkVoidFunction>(function)
    GRAPHICS_PROC(vkCreateGraphicsPipelines, create_graphics_pipelines);
    GRAPHICS_PROC(vkDestroyPipeline, destroy_pipeline);
    GRAPHICS_PROC(vkCmdBindPipeline, cmd_bind_pipeline);
    GRAPHICS_PROC(vkCmdBeginRenderPass, cmd_begin_render_pass);
    GRAPHICS_PROC(vkCmdEndRenderPass, cmd_end_render_pass);
    GRAPHICS_PROC(vkCmdBindVertexBuffers, cmd_bind_vertex_buffers);
    GRAPHICS_PROC(vkCmdDraw, cmd_draw);
#undef GRAPHICS_PROC
    return nullptr;
}
