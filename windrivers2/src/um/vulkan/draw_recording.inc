// SPDX-License-Identifier: MIT
// Vertex/index buffer binding, render pass 2 and render scope recording.
// Included by osvgpu_vulkan_icd.cpp. The recorded state is in draw_state.hpp.
//
// A rejected command changes no state and makes vkEndCommandBuffer fail.
// Valid-usage rules about the bound pipeline, image layouts at execution time
// and memory aliasing are not checked.

static void reject_draw_command(VkCommandBuffer buffer)
{
    buffer->bad_command = true;
}

// Retained until reset or free, so it has object scope, not command scope.
static osvgpu_draw_state *writable_draw_state(VkCommandBuffer buffer)
{
    if (buffer->draw_state) return buffer->draw_state;
    void *storage = allocate_command_storage(buffer->pool, sizeof(osvgpu_draw_state),
        alignof(osvgpu_draw_state));
    if (!storage) {
        buffer->bad_command = true;
        buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        return nullptr;
    }
    buffer->draw_state = new (storage) osvgpu_draw_state{};
    return buffer->draw_state;
}

static void release_draw_state(VkCommandBuffer buffer)
{
    if (!buffer->draw_state) return;
    free_command_storage(buffer->pool, buffer->draw_state->clear_values);
    free_command_storage(buffer->pool, buffer->draw_state);
    buffer->draw_state = nullptr;
}

// vkCmdExecuteCommands leaves the primary's bindings undefined.
static void discard_draw_bindings(VkCommandBuffer buffer)
{
    if (!buffer->draw_state) return;
    buffer->draw_state->vertex_valid = 0;
    buffer->draw_state->vertex_stride_valid = 0;
    buffer->draw_state->index_valid = false;
}

static bool in_render_scope(const osvgpu_draw_state *state)
{
    return state && state->scope.kind != osvgpu_scope_kind::none;
}

// False where only vkCmdExecuteCommands may be recorded.
static bool scope_takes_inline_commands(const osvgpu_draw_state *state)
{
    if (!in_render_scope(state)) return true;
    return state->scope.kind == osvgpu_scope_kind::render_pass
        ? state->scope.contents == VK_SUBPASS_CONTENTS_INLINE
        : !(state->scope.flags & VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT);
}

// The one admission rule for commands inside and between render pass instances.
// The caller has checked that the buffer is recording.
static bool admit_command(VkCommandBuffer buffer, osvgpu_command_class command_class)
{
    const osvgpu_draw_state *state = buffer->draw_state;
    if (!state) return true;
    bool admitted = true;
    if (in_render_scope(state)) {
        // Inline contents take state and synchronization commands.
        const bool inline_contents = scope_takes_inline_commands(state);
        admitted = inline_contents && (command_class == osvgpu_command_class::state ||
            command_class == osvgpu_command_class::synchronization);
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
        if (state->live_render_work && state->scope.kind == osvgpu_scope_kind::dynamic &&
            !inline_contents && command_class == osvgpu_command_class::execute)
            admitted = true;
#endif
    } else if (state->suspended) {
        // No action or synchronization command and no other render pass
        // instance may split a suspended instance. vkCmdExecuteCommands is
        // neither: cmd_execute_commands has already followed what its
        // secondaries record.
        admitted = command_class == osvgpu_command_class::state ||
            command_class == osvgpu_command_class::execute;
    }
    if (!admitted) reject_draw_command(buffer);
    return admitted;
}

// The caller holds device->sync_lock.
static VkBuffer find_bound_buffer(VkDevice device, VkBuffer handle,
    VkBufferUsageFlags usage)
{
    for (VkBuffer item = device->owned_buffers; item; item = item->next) {
        if (item != handle) continue;
        return item->live && !item->destroy_requested && (item->usage & usage) &&
            item->memory && !item->memory->freed ? item : VK_NULL_HANDLE;
    }
    return VK_NULL_HANDLE;
}

static void bind_vertex_buffers_common(VkCommandBuffer buffer, uint32_t first,
    uint32_t count, const VkBuffer *buffers, const VkDeviceSize *offsets,
    const VkDeviceSize *sizes, const VkDeviceSize *strides)
{
    if (!command_buffer_recording(buffer)) return;
    if (!admit_command(buffer, osvgpu_command_class::state)) return;
    if (first >= OSVGPU_MAX_VERTEX_BINDINGS ||
        count > OSVGPU_MAX_VERTEX_BINDINGS - first || (count && (!buffers || !offsets))) {
        reject_draw_command(buffer);
        return;
    }
    if (!count) return;
    osvgpu_recorded_vertex_binding bindings[OSVGPU_MAX_VERTEX_BINDINGS]{};
    bool valid = true;
    AcquireSRWLockShared(&buffer->owner->sync_lock);
    for (uint32_t i = 0; valid && i < count; ++i) {
        // Null buffers need the nullDescriptor feature, which is not offered.
        VkBuffer found = find_bound_buffer(buffer->owner, buffers[i],
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        valid = found && offsets[i] < found->size &&
            (!sizes || sizes[i] == VK_WHOLE_SIZE || sizes[i] <= found->size - offsets[i]) &&
            (!strides || strides[i] <= OSVGPU_MAX_VERTEX_STRIDE);
        if (!valid) break;
        bindings[i] = {found, offsets[i],
            !sizes || sizes[i] == VK_WHOLE_SIZE ? found->size - offsets[i] : sizes[i],
            strides ? strides[i] : 0};
    }
    ReleaseSRWLockShared(&buffer->owner->sync_lock);
    if (!valid) {
        reject_draw_command(buffer);
        return;
    }
    osvgpu_draw_state *state = writable_draw_state(buffer);
    if (!state) return;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t bit = 1u << (first + i);
        // Without pStrides a stride set by an earlier command stays in effect.
        if (strides) state->vertex_stride_valid |= bit;
        else bindings[i].stride = state->vertex[first + i].stride;
        state->vertex[first + i] = bindings[i];
        state->vertex_valid |= bit;
    }
}

static VKAPI_ATTR void VKAPI_CALL cmd_bind_vertex_buffers(VkCommandBuffer buffer,
    uint32_t first, uint32_t count, const VkBuffer *buffers, const VkDeviceSize *offsets)
{
    if (!count) {
        if (command_buffer_recording(buffer)) reject_draw_command(buffer);
        return;
    }
    bind_vertex_buffers_common(buffer, first, count, buffers, offsets, nullptr, nullptr);
}

[[maybe_unused]] static VKAPI_ATTR void VKAPI_CALL cmd_bind_vertex_buffers2(VkCommandBuffer buffer,
    uint32_t first, uint32_t count, const VkBuffer *buffers, const VkDeviceSize *offsets,
    const VkDeviceSize *sizes, const VkDeviceSize *strides)
{
    if (!command_buffer_recording(buffer)) return;
    if (!device_allows_vertex_buffers2(buffer->owner) ||
        (!count && (sizes || strides))) {
        reject_draw_command(buffer);
        return;
    }
    bind_vertex_buffers_common(buffer, first, count, buffers, offsets, sizes, strides);
}

static void bind_index_buffer_common(VkCommandBuffer buffer, VkBuffer handle,
    VkDeviceSize offset, VkDeviceSize size, VkIndexType type)
{
    if (!command_buffer_recording(buffer)) return;
    if (!admit_command(buffer, osvgpu_command_class::state)) return;
    const VkDeviceSize width = index_element_bytes(buffer->owner, type);
    if (!width) {
        reject_draw_command(buffer);
        return;
    }
    // A null index buffer needs maintenance6 and a zero offset.
    osvgpu_index_binding binding{VK_NULL_HANDLE, 0, 0, type};
    bool valid = !handle && !offset && device_has_maintenance6(buffer->owner);
    if (handle) {
        AcquireSRWLockShared(&buffer->owner->sync_lock);
        VkBuffer found = find_bound_buffer(buffer->owner, handle,
            VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        valid = found && offset < found->size &&
            !((found->memory_offset + offset) % width) &&
            (size == VK_WHOLE_SIZE ||
                (!(size % width) && size <= found->size - offset));
        if (valid)
            binding = {found, offset,
                size == VK_WHOLE_SIZE ? found->size - offset : size, type};
        ReleaseSRWLockShared(&buffer->owner->sync_lock);
    }
    if (!valid) {
        reject_draw_command(buffer);
        return;
    }
    osvgpu_draw_state *state = writable_draw_state(buffer);
    if (!state) return;
    state->index = binding;
    state->index_valid = true;
}

static VKAPI_ATTR void VKAPI_CALL cmd_bind_index_buffer(VkCommandBuffer buffer,
    VkBuffer index_buffer, VkDeviceSize offset, VkIndexType type)
{
    bind_index_buffer_common(buffer, index_buffer, offset, VK_WHOLE_SIZE, type);
}

[[maybe_unused]] static VKAPI_ATTR void VKAPI_CALL cmd_bind_index_buffer2(VkCommandBuffer buffer,
    VkBuffer index_buffer, VkDeviceSize offset, VkDeviceSize size, VkIndexType type)
{
    bind_index_buffer_common(buffer, index_buffer, offset, size, type);
}

// ---- vkCreateRenderPass2 ----

static bool format_is_stencil_only(VkFormat format)
{
    return format == VK_FORMAT_S8_UINT;
}


static bool depth_only_layout(VkImageLayout layout)
{
    return layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL ||
        layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL ||
        layout == VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_STENCIL_READ_ONLY_OPTIMAL ||
        layout == VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL ||
        layout == VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL ||
        layout == VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL ||
        layout == VK_IMAGE_LAYOUT_STENCIL_ATTACHMENT_OPTIMAL ||
        layout == VK_IMAGE_LAYOUT_STENCIL_READ_ONLY_OPTIMAL;
}

// The operations that are legal on this device: the 1.0 values, and NONE where
// a core version or enabled extension of the device defines it.
static bool legal_load_op(const VkDevice_T *device, VkAttachmentLoadOp op)
{
    return op == VK_ATTACHMENT_LOAD_OP_LOAD || op == VK_ATTACHMENT_LOAD_OP_CLEAR ||
        op == VK_ATTACHMENT_LOAD_OP_DONT_CARE ||
        (op == VK_ATTACHMENT_LOAD_OP_NONE && device_has_load_op_none(device));
}

static bool legal_store_op(const VkDevice_T *device, VkAttachmentStoreOp op)
{
    return op == VK_ATTACHMENT_STORE_OP_STORE ||
        op == VK_ATTACHMENT_STORE_OP_DONT_CARE ||
        (op == VK_ATTACHMENT_STORE_OP_NONE && device_has_store_op_none(device));
}

static bool valid_attachment_description2(const VkDevice_T *device,
    const VkAttachmentDescription2 &item)
{
    const bool color = format_aspects(item.format) == VK_IMAGE_ASPECT_COLOR_BIT;
    return item.sType == VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2 && skip_create_info_chain(item.pNext) &&
        !(item.flags & ~VK_ATTACHMENT_DESCRIPTION_MAY_ALIAS_BIT) &&
        item.format != VK_FORMAT_UNDEFINED &&
        item.samples && !(item.samples & (item.samples - 1)) &&
        item.samples <= VK_SAMPLE_COUNT_64_BIT &&
        legal_load_op(device, item.loadOp) &&
        legal_load_op(device, item.stencilLoadOp) &&
        legal_store_op(device, item.storeOp) &&
        legal_store_op(device, item.stencilStoreOp) &&
        item.finalLayout != VK_IMAGE_LAYOUT_UNDEFINED &&
        item.finalLayout != VK_IMAGE_LAYOUT_PREINITIALIZED &&
        !(color && (depth_only_layout(item.initialLayout) ||
            depth_only_layout(item.finalLayout))) &&
        !(item.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD &&
            !format_is_stencil_only(item.format) &&
            item.initialLayout == VK_IMAGE_LAYOUT_UNDEFINED);
}

enum class osvgpu_reference_role { input, color, resolve, depth_stencil };

static bool valid_reference2(const VkAttachmentReference2 &reference,
    const VkRenderPassCreateInfo2 *info, osvgpu_reference_role role)
{
    if (reference.sType != VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2 || !skip_create_info_chain(reference.pNext))
        return false;
    if (reference.attachment == VK_ATTACHMENT_UNUSED) return true;
    if (reference.attachment >= info->attachmentCount) return false;
    const VkImageLayout layout = reference.layout;
    if (layout == VK_IMAGE_LAYOUT_UNDEFINED || layout == VK_IMAGE_LAYOUT_PREINITIALIZED ||
        layout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) return false;
    const VkAttachmentDescription2 &attachment = info->pAttachments[reference.attachment];
    switch (role) {
    case osvgpu_reference_role::input:
        return layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
            layout != VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL &&
            reference.aspectMask &&
            !(reference.aspectMask & ~format_aspects(attachment.format));
    case osvgpu_reference_role::resolve:
        if (attachment.samples != VK_SAMPLE_COUNT_1_BIT) return false;
        [[fallthrough]];
    case osvgpu_reference_role::color:
        return layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
            !depth_only_layout(layout);
    case osvgpu_reference_role::depth_stencil:
        return layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
            layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    return false;
}

#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
static VkResult read_d16_subpass_resolve(const VkDevice_T *device,
    const VkRenderPassCreateInfo2 *info, const VkSubpassDescription2 &subpass,
    osvgpu_subpass_depth_resolve &out)
{
    const VkSubpassDescriptionDepthStencilResolve *resolve = nullptr;
    const VkResult result = walk_create_info_chain(subpass.pNext, [&](const VkBaseInStructure &node) {
        if (node.sType != VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_DEPTH_STENCIL_RESOLVE)
            return VK_SUCCESS;
        if (resolve) return VK_ERROR_VALIDATION_FAILED;
        resolve = reinterpret_cast<const VkSubpassDescriptionDepthStencilResolve *>(&node);
        return VK_SUCCESS;
    });
    if (result != VK_SUCCESS || !resolve) return result;
    const auto *destination = resolve->pDepthStencilResolveAttachment;
    if (!destination || destination->attachment == VK_ATTACHMENT_UNUSED) return VK_SUCCESS;
#ifdef OSVGPU_RECORDING_FIXTURE
    const bool enabled = device->api_version >= VK_API_VERSION_1_2 ||
        (device->profile_extensions & OSVGPU_EXT_DEPTH_STENCIL_RESOLVE);
#else
    const bool enabled = device->depth_stencil_resolve_enabled;
#endif
    if (!enabled || !device->transfer || !device->transfer->backend.rgba8_msaa4)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    const auto *source = subpass.pDepthStencilAttachment;
    if (!source || source->attachment >= info->attachmentCount ||
        destination->attachment == source->attachment ||
        !valid_reference2(*destination, info, osvgpu_reference_role::depth_stencil))
        return VK_ERROR_VALIDATION_FAILED;
    const auto &src = info->pAttachments[source->attachment];
    const auto &dst = info->pAttachments[destination->attachment];
    const bool packed = src.format == VK_FORMAT_D24_UNORM_S8_UINT;
    if (src.format != dst.format ||
        (packed ? (!device->transfer->backend.d24s8 ||
            resolve->stencilResolveMode != VK_RESOLVE_MODE_SAMPLE_ZERO_BIT) :
            src.format != VK_FORMAT_D16_UNORM) ||
        src.samples != VK_SAMPLE_COUNT_4_BIT || dst.samples != VK_SAMPLE_COUNT_1_BIT ||
        resolve->depthResolveMode != VK_RESOLVE_MODE_SAMPLE_ZERO_BIT ||
        !d16_render_layout(const_cast<VkDevice_T *>(device), destination->layout) ||
        d16_depth_read_only(destination->layout))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    out.mode = resolve->depthResolveMode;
    out.destination = {destination->attachment, destination->layout};
    return VK_SUCCESS;
}
#endif

// Repeated uses of one attachment in a subpass share a layout, and a preserved
// attachment has no other use.
static bool consistent_subpass_uses2(const VkSubpassDescription2 &subpass)
{
    const VkAttachmentReference2 *lists[] = {subpass.pInputAttachments,
        subpass.pColorAttachments, subpass.pResolveAttachments,
        subpass.pDepthStencilAttachment};
    const uint32_t sizes[] = {subpass.inputAttachmentCount, subpass.colorAttachmentCount,
        subpass.pResolveAttachments ? subpass.colorAttachmentCount : 0,
        subpass.pDepthStencilAttachment ? 1u : 0u};
    for (uint32_t a = 0; a < 4; ++a)
        for (uint32_t i = 0; i < sizes[a]; ++i) {
            const VkAttachmentReference2 &first = lists[a][i];
            if (first.attachment == VK_ATTACHMENT_UNUSED) continue;
            for (uint32_t b = a; b < 4; ++b)
                for (uint32_t j = 0; j < sizes[b]; ++j)
                    if (lists[b][j].attachment == first.attachment &&
                        lists[b][j].layout != first.layout) return false;
            for (uint32_t j = 0; j < subpass.preserveAttachmentCount; ++j)
                if (subpass.pPreserveAttachments[j] == first.attachment) return false;
        }
    return true;
}

static VkResult validate_render_pass_info2(const VkDevice_T *device,
    const VkRenderPassCreateInfo2 *info)
{
#if defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2)
    const bool multiview_available = device->multiview_enabled;
#else
    const bool multiview_available = false;
#endif
    if (!info || info->sType != VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2 ||
        !skip_create_info_chain(info->pNext) || info->flags ||
        (info->correlatedViewMaskCount && (!multiview_available || !info->pCorrelatedViewMasks)) ||
        !info->subpassCount || !info->pSubpasses ||
        (info->attachmentCount && !info->pAttachments) ||
        (info->dependencyCount && !info->pDependencies))
        return VK_ERROR_VALIDATION_FAILED;
    if (info->attachmentCount > osvgpu_max_render_pass_elements ||
        info->subpassCount > osvgpu_max_render_pass_elements ||
        info->dependencyCount > osvgpu_max_render_pass_elements)
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    for (uint32_t i = 0; i < info->attachmentCount; ++i)
        if (!valid_attachment_description2(device, info->pAttachments[i]))
            return VK_ERROR_VALIDATION_FAILED;
    for (uint32_t i = 0; i < info->subpassCount; ++i) {
        const VkSubpassDescription2 &subpass = info->pSubpasses[i];
        if (subpass.sType != VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2 ||
            !skip_create_info_chain(subpass.pNext) ||
            (subpass.viewMask && !multiview_available) ||
            subpass.colorAttachmentCount > OSVGPU_MAX_SCOPE_COLORS ||
            subpass.inputAttachmentCount > osvgpu_max_render_pass_elements ||
            subpass.preserveAttachmentCount > osvgpu_max_render_pass_elements ||
            (subpass.inputAttachmentCount && !subpass.pInputAttachments) ||
            (subpass.colorAttachmentCount && !subpass.pColorAttachments) ||
            (subpass.preserveAttachmentCount && !subpass.pPreserveAttachments))
            return VK_ERROR_VALIDATION_FAILED;
        for (uint32_t j = 0; j < subpass.inputAttachmentCount; ++j)
            if (!valid_reference2(subpass.pInputAttachments[j], info,
                    osvgpu_reference_role::input))
                return VK_ERROR_VALIDATION_FAILED;
        for (uint32_t j = 0; j < subpass.colorAttachmentCount; ++j)
            if (!valid_reference2(subpass.pColorAttachments[j], info,
                    osvgpu_reference_role::color) ||
                (subpass.pResolveAttachments && !valid_reference2(
                    subpass.pResolveAttachments[j], info,
                    osvgpu_reference_role::resolve)))
                return VK_ERROR_VALIDATION_FAILED;
        if (subpass.pDepthStencilAttachment && !valid_reference2(
                *subpass.pDepthStencilAttachment, info,
                osvgpu_reference_role::depth_stencil))
            return VK_ERROR_VALIDATION_FAILED;
        for (uint32_t j = 0; j < subpass.preserveAttachmentCount; ++j)
            if (subpass.pPreserveAttachments[j] >= info->attachmentCount)
                return VK_ERROR_VALIDATION_FAILED;
        if (!consistent_subpass_uses2(subpass)) return VK_ERROR_VALIDATION_FAILED;
    }
    for (uint32_t i = 0; i < info->dependencyCount; ++i) {
        const VkSubpassDependency2 &dependency = info->pDependencies[i];
        if (dependency.sType != VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2 ||
            !skip_create_info_chain(dependency.pNext) ||
            (!multiview_available && (dependency.viewOffset ||
                (dependency.dependencyFlags & VK_DEPENDENCY_VIEW_LOCAL_BIT))))
            return VK_ERROR_VALIDATION_FAILED;
    }
    return VK_SUCCESS;
}

// Converts to the 1.0 description and builds the same retained object, so
// framebuffers, begin and destroy treat both kinds alike. Input aspect masks
// have no 1.0 field and are retained next to the converted references.
[[maybe_unused]] static VKAPI_ATTR VkResult VKAPI_CALL create_render_pass2(VkDevice device,
    const VkRenderPassCreateInfo2 *info, const VkAllocationCallbacks *allocator,
    VkRenderPass *out)
{
    if (!out) return VK_ERROR_VALIDATION_FAILED;
    *out = VK_NULL_HANDLE;
    if (!device || !layout_allocator_valid(allocator)) return VK_ERROR_VALIDATION_FAILED;
    const VkResult validation = validate_render_pass_info2(device, info);
    if (validation != VK_SUCCESS) return validation;

    size_t reference_count = 0, preserve_count = 0, input_count = 0;
    for (uint32_t i = 0; i < info->subpassCount; ++i) {
        const VkSubpassDescription2 &subpass = info->pSubpasses[i];
        input_count += subpass.inputAttachmentCount;
        reference_count += static_cast<size_t>(subpass.inputAttachmentCount) +
            subpass.colorAttachmentCount +
            (subpass.pResolveAttachments ? subpass.colorAttachmentCount : 0) +
            (subpass.pDepthStencilAttachment ? 1 : 0);
        preserve_count += subpass.preserveAttachmentCount;
    }
    // Pointer-holding arrays come first; everything after them is 4-byte aligned.
    size_t bytes = info->subpassCount * (sizeof(VkSubpassDescription) +
            sizeof(const VkImageAspectFlags *)) +
        info->attachmentCount * sizeof(VkAttachmentDescription) +
        info->dependencyCount * sizeof(VkSubpassDependency) +
        reference_count * sizeof(VkAttachmentReference) +
        preserve_count * sizeof(uint32_t) + input_count * sizeof(VkImageAspectFlags);
#if defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2)
    bytes += info->subpassCount * sizeof(uint32_t) + info->dependencyCount * sizeof(int32_t);
#endif
#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
    bytes += info->subpassCount * sizeof(osvgpu_subpass_depth_resolve);
#endif
    const VkAllocationCallbacks effective =
        effective_pipeline_cache_allocator(device, allocator);
    void *scratch = effective.pfnAllocation
        ? effective.pfnAllocation(effective.pUserData, bytes, alignof(uint64_t),
            VK_SYSTEM_ALLOCATION_SCOPE_COMMAND)
        : std::malloc(bytes);
    if (!scratch) return VK_ERROR_OUT_OF_HOST_MEMORY;

    auto *cursor = static_cast<uint8_t *>(scratch);
    const auto take = [&cursor](size_t size) {
        uint8_t *item = cursor;
        cursor += size;
        return item;
    };
    auto *subpasses = reinterpret_cast<VkSubpassDescription *>(
        take(info->subpassCount * sizeof(VkSubpassDescription)));
    auto **aspects = reinterpret_cast<const VkImageAspectFlags **>(
        take(info->subpassCount * sizeof(const VkImageAspectFlags *)));
    auto *attachments = reinterpret_cast<VkAttachmentDescription *>(
        take(info->attachmentCount * sizeof(VkAttachmentDescription)));
    auto *dependencies = reinterpret_cast<VkSubpassDependency *>(
        take(info->dependencyCount * sizeof(VkSubpassDependency)));
    for (uint32_t i = 0; i < info->attachmentCount; ++i) {
        const VkAttachmentDescription2 &source = info->pAttachments[i];
        attachments[i] = {source.flags, source.format, source.samples, source.loadOp,
            source.storeOp, source.stencilLoadOp, source.stencilStoreOp,
            source.initialLayout, source.finalLayout};
    }
    for (uint32_t i = 0; i < info->dependencyCount; ++i) {
        const VkSubpassDependency2 &source = info->pDependencies[i];
        dependencies[i] = {source.srcSubpass, source.dstSubpass, source.srcStageMask,
            source.dstStageMask, source.srcAccessMask, source.dstAccessMask,
            source.dependencyFlags};
    }
    const auto convert = [&take](const VkAttachmentReference2 *source, uint32_t count) {
        if (!source || !count) return static_cast<VkAttachmentReference *>(nullptr);
        auto *items = reinterpret_cast<VkAttachmentReference *>(
            take(count * sizeof(VkAttachmentReference)));
        for (uint32_t i = 0; i < count; ++i)
            items[i] = {source[i].attachment, source[i].layout};
        return items;
    };
    for (uint32_t i = 0; i < info->subpassCount; ++i) {
        const VkSubpassDescription2 &source = info->pSubpasses[i];
        VkSubpassDescription &target = subpasses[i];
        target = {};
        target.flags = source.flags;
        target.pipelineBindPoint = source.pipelineBindPoint;
        target.inputAttachmentCount = source.inputAttachmentCount;
        target.pInputAttachments = convert(source.pInputAttachments,
            source.inputAttachmentCount);
        target.colorAttachmentCount = source.colorAttachmentCount;
        target.pColorAttachments = convert(source.pColorAttachments,
            source.colorAttachmentCount);
        target.pResolveAttachments = convert(source.pResolveAttachments,
            source.colorAttachmentCount);
        target.pDepthStencilAttachment = convert(source.pDepthStencilAttachment, 1);
        target.preserveAttachmentCount = source.preserveAttachmentCount;
        auto *preserves = reinterpret_cast<uint32_t *>(
            take(source.preserveAttachmentCount * sizeof(uint32_t)));
        if (source.preserveAttachmentCount)
            std::memcpy(preserves, source.pPreserveAttachments,
                source.preserveAttachmentCount * sizeof(uint32_t));
        target.pPreserveAttachments = preserves;
        auto *masks = reinterpret_cast<VkImageAspectFlags *>(
            take(source.inputAttachmentCount * sizeof(VkImageAspectFlags)));
        for (uint32_t j = 0; j < source.inputAttachmentCount; ++j)
            masks[j] = source.pInputAttachments[j].aspectMask;
        aspects[i] = source.inputAttachmentCount ? masks : nullptr;
    }
    VkRenderPassCreateInfo converted{};
    converted.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    converted.attachmentCount = info->attachmentCount;
    converted.pAttachments = attachments;
    converted.subpassCount = info->subpassCount;
    converted.pSubpasses = subpasses;
    converted.dependencyCount = info->dependencyCount;
    converted.pDependencies = dependencies;
#if defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2)
    auto *view_masks = reinterpret_cast<uint32_t *>(take(info->subpassCount * sizeof(uint32_t)));
    auto *view_offsets = reinterpret_cast<int32_t *>(take(info->dependencyCount * sizeof(int32_t)));
    for (uint32_t i = 0; i < info->subpassCount; ++i) view_masks[i] = info->pSubpasses[i].viewMask;
    for (uint32_t i = 0; i < info->dependencyCount; ++i) view_offsets[i] = info->pDependencies[i].viewOffset;
    const VkRenderPassMultiviewCreateInfo views{VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO,
        nullptr, info->subpassCount, view_masks, info->dependencyCount, view_offsets,
        info->correlatedViewMaskCount, info->pCorrelatedViewMasks};
    for (uint32_t i = 0; i < info->subpassCount; ++i)
        if (view_masks[i]) {
            converted.pNext = &views;
            break;
        }
#endif
#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
    auto *depth_resolves = reinterpret_cast<osvgpu_subpass_depth_resolve *>(
        take(info->subpassCount * sizeof(osvgpu_subpass_depth_resolve)));
    VkResult result = VK_SUCCESS;
    for (uint32_t i = 0; i < info->subpassCount && result == VK_SUCCESS; ++i) {
        depth_resolves[i] = {};
        result = read_d16_subpass_resolve(device, info, info->pSubpasses[i], depth_resolves[i]);
    }
    if (result == VK_SUCCESS)
        result = create_render_pass_object(device, &converted, aspects, allocator, out, depth_resolves);
#else
    const VkResult result = create_render_pass_object(device, &converted, aspects,
        allocator, out);
#endif
    if (effective.pfnFree) effective.pfnFree(effective.pUserData, scratch);
    else std::free(scratch);
    return result;
}

// ---- render pass instances ----

// The caller holds device->sync_lock.
static VkFramebuffer find_framebuffer(VkDevice device, VkFramebuffer framebuffer)
{
    for (VkFramebuffer item = device->framebuffers; item; item = item->next)
        if (item == framebuffer) return item;
    return VK_NULL_HANDLE;
}

static bool subpass_uses_attachment(const osvgpu_subpass &subpass, uint32_t attachment)
{
    for (uint32_t i = 0; i < subpass.input_count; ++i)
        if (subpass.inputs[i].attachment == attachment) return true;
    for (uint32_t i = 0; i < subpass.color_count; ++i)
        if (subpass.colors[i].attachment == attachment ||
            (subpass.resolves && subpass.resolves[i].attachment == attachment))
            return true;
    return subpass.depth_stencil && subpass.depth_stencil->attachment == attachment;
}

static VkImageUsageFlags layout_required_usage(VkImageLayout layout)
{
    switch (layout) {
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
        return VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
    case VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_STENCIL_READ_ONLY_OPTIMAL:
    case VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL:
        return VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
        return VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
        return VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
        return VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    default:
        return 0; // no usage requirement
    }
}

static bool image_allows(VkImageUsageFlags usage, VkImageUsageFlags any_of)
{
    return !any_of || (usage & any_of);
}

// The caller holds device->sync_lock. The framebuffer must match the render
// pass, and each view's image must have the usage its roles and layouts need.
static bool framebuffer_fits_render_pass(VkDevice device, VkRenderPass render_pass,
    VkFramebuffer framebuffer)
{
    if (framebuffer->attachment_count != render_pass->attachment_count) return false;
    for (uint32_t i = 0; i < render_pass->attachment_count; ++i) {
        const VkAttachmentDescription &description = render_pass->attachments[i];
        VkImageView view = find_live_image_view(device, framebuffer->attachments[i]);
        // Single-sampled, or the attachments of the 4x colour profile.
        if (!view || view->format != description.format ||
            (description.samples != VK_SAMPLE_COUNT_1_BIT &&
                !rgba8_msaa4_subpass(render_pass)) ||
            view->image->samples != description.samples) return false;
        const VkImageUsageFlags usage = view->image->usage;
        if (!image_allows(usage, layout_required_usage(description.initialLayout)) ||
            !image_allows(usage, layout_required_usage(description.finalLayout)))
            return false;
    }
    for (uint32_t s = 0; s < render_pass->subpass_count; ++s) {
        const osvgpu_subpass &subpass = render_pass->subpasses[s];
        const auto fits = [&](const VkAttachmentReference &reference,
                              VkImageUsageFlags role) {
            if (reference.attachment == VK_ATTACHMENT_UNUSED) return true;
            VkImageView view = find_live_image_view(device,
                framebuffer->attachments[reference.attachment]);
            return view && (view->usage & role) &&
                image_allows(view->image->usage,
                    layout_required_usage(reference.layout));
        };
        for (uint32_t i = 0; i < subpass.input_count; ++i)
            if (!fits(subpass.inputs[i], VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT))
                return false;
        for (uint32_t i = 0; i < subpass.color_count; ++i)
            if (!fits(subpass.colors[i], VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
                (subpass.resolves &&
                    !fits(subpass.resolves[i], VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)))
                return false;
        if (subpass.depth_stencil && !fits(*subpass.depth_stencil,
                VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))
            return false;
    }
    return true;
}

// The caller holds device->sync_lock. Copies the colour attachments of the
// current subpass into the scope a draw reads.
static void load_subpass(osvgpu_draw_state &state, VkRenderPass render_pass,
    VkFramebuffer framebuffer)
{
    osvgpu_render_scope &scope = state.scope;
    const osvgpu_subpass &subpass = render_pass->subpasses[scope.subpass];
    scope.color_count = subpass.color_count;
    for (uint32_t i = 0; i < OSVGPU_MAX_SCOPE_COLORS; ++i) scope.colors[i] = {};
    for (uint32_t i = 0; i < subpass.color_count; ++i) {
        const uint32_t index = subpass.colors[i].attachment;
        if (index == VK_ATTACHMENT_UNUSED) continue;
        const VkAttachmentDescription &description = render_pass->attachments[index];
        bool used_before = false, used_after = false;
        for (uint32_t s = 0; s < render_pass->subpass_count; ++s)
            if (s != scope.subpass &&
                subpass_uses_attachment(render_pass->subpasses[s], index))
                (s < scope.subpass ? used_before : used_after) = true;
        osvgpu_scope_attachment &target = scope.colors[i];
        target.view = framebuffer->attachments[index];
        if (subpass.resolves &&
            subpass.resolves[i].attachment != VK_ATTACHMENT_UNUSED)
            target.resolve_view =
                framebuffer->attachments[subpass.resolves[i].attachment];
        target.format = description.format;
        target.layout = subpass.colors[i].layout;
        target.load_op = used_before ? VK_ATTACHMENT_LOAD_OP_LOAD : description.loadOp;
        target.store_op =
            used_after ? VK_ATTACHMENT_STORE_OP_STORE : description.storeOp;
        if (index < state.clear_value_count) target.clear = state.clear_values[index];
    }
}

static bool known_subpass_contents(VkSubpassContents contents)
{
    return contents == VK_SUBPASS_CONTENTS_INLINE ||
        contents == VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS;
}

static void begin_render_pass_common(VkCommandBuffer buffer,
    const VkRenderPassBeginInfo *info, VkSubpassContents contents)
{
    if (!command_buffer_recording(buffer)) return;
    if (buffer->level != VK_COMMAND_BUFFER_LEVEL_PRIMARY ||
        in_render_scope(buffer->draw_state) ||
        (buffer->draw_state && buffer->draw_state->suspended) ||
        !info || info->sType != VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO ||
        info->pNext || !known_subpass_contents(contents) ||
        (info->clearValueCount && !info->pClearValues) ||
        !info->renderArea.extent.width || !info->renderArea.extent.height ||
        info->renderArea.offset.x < 0 || info->renderArea.offset.y < 0) {
        reject_draw_command(buffer);
        return;
    }
    osvgpu_draw_state *state = writable_draw_state(buffer);
    if (!state) return;
    // Values past the largest possible attachment index are never read.
    const uint32_t clear_count = info->clearValueCount < osvgpu_max_render_pass_elements
        ? info->clearValueCount : osvgpu_max_render_pass_elements;
    VkClearValue *clears = nullptr;
    if (clear_count) {
        clears = static_cast<VkClearValue *>(allocate_command_storage(buffer->pool,
            clear_count * sizeof(VkClearValue), alignof(VkClearValue)));
        if (!clears) {
            buffer->bad_command = true;
            buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
            return;
        }
        std::memcpy(clears, info->pClearValues, clear_count * sizeof(VkClearValue));
    }
    AcquireSRWLockShared(&buffer->owner->sync_lock);
    VkRenderPass render_pass = find_render_pass(buffer->owner, info->renderPass);
    VkFramebuffer framebuffer = find_framebuffer(buffer->owner, info->framebuffer);
    bool valid = render_pass && framebuffer &&
        framebuffer_fits_render_pass(buffer->owner, render_pass, framebuffer);
    valid = valid &&
        static_cast<uint64_t>(info->renderArea.offset.x) +
            info->renderArea.extent.width <= framebuffer->width &&
        static_cast<uint64_t>(info->renderArea.offset.y) +
            info->renderArea.extent.height <= framebuffer->height;
    for (uint32_t i = 0; valid && i < render_pass->attachment_count; ++i) {
        const VkAttachmentDescription &description = render_pass->attachments[i];
        const VkImageAspectFlags aspects = format_aspects(description.format);
        const bool clears_it =
            (!format_is_stencil_only(description.format) &&
                description.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) ||
            ((aspects & VK_IMAGE_ASPECT_STENCIL_BIT) &&
                description.stencilLoadOp == VK_ATTACHMENT_LOAD_OP_CLEAR);
        valid = !clears_it || i < info->clearValueCount;
    }
    if (valid) {
        free_command_storage(buffer->pool, state->clear_values);
        state->clear_values = clears;
        state->clear_value_count = clear_count;
        state->scope = {};
        state->scope.kind = osvgpu_scope_kind::render_pass;
        state->scope.area = info->renderArea;
        state->scope.layers = framebuffer->layers;
        state->scope.render_pass = render_pass;
        state->scope.framebuffer = framebuffer;
        state->scope.subpass_count = render_pass->subpass_count;
        state->scope.contents = contents;
        state->render_work = true;
        load_subpass(*state, render_pass, framebuffer);
    }
    ReleaseSRWLockShared(&buffer->owner->sync_lock);
    if (!valid) {
        free_command_storage(buffer->pool, clears);
        reject_draw_command(buffer);
    }
}

static void next_subpass_common(VkCommandBuffer buffer, VkSubpassContents contents)
{
    osvgpu_draw_state *state = buffer->draw_state;
    if (!state || state->scope.kind != osvgpu_scope_kind::render_pass ||
        !known_subpass_contents(contents) ||
        state->scope.subpass + 1 >= state->scope.subpass_count) {
        reject_draw_command(buffer);
        return;
    }
    AcquireSRWLockShared(&buffer->owner->sync_lock);
    VkRenderPass render_pass = find_render_pass(buffer->owner, state->scope.render_pass);
    VkFramebuffer framebuffer = find_framebuffer(buffer->owner, state->scope.framebuffer);
    const bool valid = render_pass && framebuffer &&
        render_pass->subpass_count == state->scope.subpass_count &&
        framebuffer_fits_render_pass(buffer->owner, render_pass, framebuffer);
    if (valid) {
        ++state->scope.subpass;
        state->scope.contents = contents;
        load_subpass(*state, render_pass, framebuffer);
    }
    ReleaseSRWLockShared(&buffer->owner->sync_lock);
    if (!valid) reject_draw_command(buffer);
}

static void end_render_pass_common(VkCommandBuffer buffer)
{
    osvgpu_draw_state *state = buffer->draw_state;
    if (!state || state->scope.kind != osvgpu_scope_kind::render_pass ||
        state->scope.subpass + 1 != state->scope.subpass_count) {
        reject_draw_command(buffer);
        return;
    }
    state->scope = {};
}

static VKAPI_ATTR void VKAPI_CALL cmd_begin_render_pass(VkCommandBuffer buffer,
    const VkRenderPassBeginInfo *info, VkSubpassContents contents)
{
    begin_render_pass_common(buffer, info, contents);
}

static VKAPI_ATTR void VKAPI_CALL cmd_next_subpass(VkCommandBuffer buffer,
    VkSubpassContents contents)
{
    if (command_buffer_recording(buffer)) next_subpass_common(buffer, contents);
}

static VKAPI_ATTR void VKAPI_CALL cmd_end_render_pass(VkCommandBuffer buffer)
{
    if (command_buffer_recording(buffer)) end_render_pass_common(buffer);
}

static bool valid_subpass_begin(const VkSubpassBeginInfo *info)
{
    return info && info->sType == VK_STRUCTURE_TYPE_SUBPASS_BEGIN_INFO &&
        skip_create_info_chain(info->pNext);
}

static bool valid_subpass_end(const VkSubpassEndInfo *info)
{
    return info && info->sType == VK_STRUCTURE_TYPE_SUBPASS_END_INFO &&
        skip_create_info_chain(info->pNext);
}

#ifdef OSVGPU_INTERNAL_VULKAN_RENDERPASS2
static VKAPI_ATTR void VKAPI_CALL spirv_cmd_begin_render_pass(VkCommandBuffer,
    const VkRenderPassBeginInfo *, VkSubpassContents);
static VKAPI_ATTR void VKAPI_CALL spirv_cmd_next_subpass(VkCommandBuffer, VkSubpassContents);
static VKAPI_ATTR void VKAPI_CALL spirv_cmd_end_render_pass(VkCommandBuffer);
#endif

[[maybe_unused]] static VKAPI_ATTR void VKAPI_CALL cmd_begin_render_pass2(VkCommandBuffer buffer,
    const VkRenderPassBeginInfo *info, const VkSubpassBeginInfo *begin)
{
    if (!command_buffer_recording(buffer)) return;
    if (!valid_subpass_begin(begin)) {
        reject_draw_command(buffer);
        return;
    }
#ifdef OSVGPU_INTERNAL_VULKAN_RENDERPASS2
    if (graphics_enabled(buffer->owner)) {
        spirv_cmd_begin_render_pass(buffer, info, begin->contents);
        return;
    }
#endif
    begin_render_pass_common(buffer, info, begin->contents);
}

[[maybe_unused]] static VKAPI_ATTR void VKAPI_CALL cmd_next_subpass2(VkCommandBuffer buffer,
    const VkSubpassBeginInfo *begin, const VkSubpassEndInfo *end)
{
    if (!command_buffer_recording(buffer)) return;
    if (!valid_subpass_begin(begin) || !valid_subpass_end(end)) {
        reject_draw_command(buffer);
        return;
    }
#ifdef OSVGPU_INTERNAL_VULKAN_RENDERPASS2
    if (graphics_enabled(buffer->owner)) {
        spirv_cmd_next_subpass(buffer, begin->contents);
        return;
    }
#endif
    next_subpass_common(buffer, begin->contents);
}

[[maybe_unused]] static VKAPI_ATTR void VKAPI_CALL cmd_end_render_pass2(VkCommandBuffer buffer,
    const VkSubpassEndInfo *end)
{
    if (!command_buffer_recording(buffer)) return;
    if (!valid_subpass_end(end)) {
        reject_draw_command(buffer);
        return;
    }
#ifdef OSVGPU_INTERNAL_VULKAN_RENDERPASS2
    if (graphics_enabled(buffer->owner)) {
        spirv_cmd_end_render_pass(buffer);
        return;
    }
#endif
    end_render_pass_common(buffer);
}

// ---- dynamic rendering ----

static bool valid_rendering_color_layout(VkImageLayout layout)
{
    return layout == VK_IMAGE_LAYOUT_GENERAL ||
        layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL ||
        layout == VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
}

// The caller holds device->sync_lock. extent_x/y are offset plus extent of the
// render area.
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
static bool dynamic_rendering_view_mask(VkDevice device, uint32_t mask)
{
    if (!mask) return true;
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
    return device->multiview_enabled && mask < (1u << osvgpu_color_attachment_layers);
#else
    (void)device;
    return false;
#endif
}

static bool rendering_view_covers(VkImageView view, VkImageUsageFlagBits usage,
    uint64_t extent_x, uint64_t extent_y, uint32_t layers)
{
    return view && (view->usage & usage) && view->image->extent.width >= extent_x &&
        view->image->extent.height >= extent_y && view->range.layerCount >= layers;
}
#endif

static bool load_rendering_color(VkDevice device, const VkRenderingAttachmentInfo &source,
    uint64_t extent_x, uint64_t extent_y, uint32_t layers,
    osvgpu_scope_attachment &target)
{
    if (source.sType != VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO || !skip_create_info_chain(source.pNext))
        return false;
    if (!source.imageView) return true; // other members are ignored
    VkImageView view = find_live_image_view(device, source.imageView);
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    if (!rendering_view_covers(view, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, extent_x, extent_y, layers) ||
        !valid_rendering_color_layout(source.imageLayout) ||
#else
    // Resolve needs a multisampled source and only 1-sample images exist.
    // Views have one layer.
    if (!view || !(view->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
        view->image->extent.width < extent_x || view->image->extent.height < extent_y ||
        layers != 1 || !valid_rendering_color_layout(source.imageLayout) ||
#endif
        source.resolveMode != VK_RESOLVE_MODE_NONE ||
        !legal_load_op(device, source.loadOp) ||
        !legal_store_op(device, source.storeOp))
        return false;
    target.view = source.imageView;
    target.format = view->format;
    target.layout = source.imageLayout;
    target.load_op = source.loadOp;
    target.store_op = source.storeOp;
    target.clear = source.clearValue;
    return true;
}

#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
static bool valid_depth_clear(float depth);

// Caller holds the device lock, as for color attachment views.
static bool load_rendering_depth(VkDevice device, const VkRenderingAttachmentInfo *source,
    uint64_t extent_x, uint64_t extent_y, uint32_t layers, osvgpu_scope_attachment &target,
    bool stencil = false)
{
    if (!source) return true;
    if (source->sType != VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO ||
        !skip_create_info_chain(source->pNext)) return false;
    if (!source->imageView) return true;
    const auto view = find_live_image_view(device, source->imageView);
    if (!rendering_view_covers(view, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
            extent_x, extent_y, layers) ||
        (view->format != VK_FORMAT_D16_UNORM && view->format != VK_FORMAT_D24_UNORM_S8_UINT) ||
        !(view->range.aspectMask & (stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT)) ||
        (source->imageLayout != VK_IMAGE_LAYOUT_GENERAL && !d16_render_layout(device, source->imageLayout)) ||
        !legal_load_op(device, source->loadOp) || !legal_store_op(device, source->storeOp) ||
        (source->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR && d16_depth_read_only(source->imageLayout)))
        return false;

    if (source->resolveMode != VK_RESOLVE_MODE_NONE) {
        const auto resolve = find_live_image_view(device, source->resolveImageView);
        if (!device->transfer || !device->transfer->backend.d16_msaa4 ||
            source->resolveMode != VK_RESOLVE_MODE_SAMPLE_ZERO_BIT ||
            !rendering_view_covers(resolve, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                extent_x, extent_y, layers) ||
            resolve->format != view->format || view->image->samples != VK_SAMPLE_COUNT_4_BIT ||
            resolve->image->samples != VK_SAMPLE_COUNT_1_BIT ||
            !d16_render_layout(device, source->resolveImageLayout) ||
            d16_depth_read_only(source->resolveImageLayout))
            return false;
        target.resolve_view = source->resolveImageView;
        target.resolve_layout = source->resolveImageLayout;
        target.resolve_mode = source->resolveMode;
    }
    target.view = source->imageView;
    target.format = view->format;
    target.layout = source->imageLayout;
    target.load_op = source->loadOp;
    target.store_op = source->storeOp;
    if (source->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) {
        if (stencil) target.clear.depthStencil.stencil = source->clearValue.depthStencil.stencil;
        else {
            if (!valid_depth_clear(source->clearValue.depthStencil.depth)) return false;
            target.clear.depthStencil.depth = source->clearValue.depthStencil.depth;
        }
    }
    return true;
}
#endif

#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
static bool spirv_begin_dynamic_scope(VkCommandBuffer, const osvgpu_render_scope &);
static void spirv_end_dynamic_scope(VkCommandBuffer, const osvgpu_render_scope &);
#endif

[[maybe_unused]] static VKAPI_ATTR void VKAPI_CALL cmd_begin_rendering(VkCommandBuffer buffer,
    const VkRenderingInfo *info)
{
    if (!command_buffer_recording(buffer)) return;
    const VkRenderingFlags known_flags =
        VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT |
        VK_RENDERING_SUSPENDING_BIT | VK_RENDERING_RESUMING_BIT;
    // viewMask needs multiview. A secondary cannot ask for secondary contents.
    if (!device_has_dynamic_rendering(buffer->owner) ||
        in_render_scope(buffer->draw_state) ||
        !info || info->sType != VK_STRUCTURE_TYPE_RENDERING_INFO || !skip_create_info_chain(info->pNext) ||
        (info->flags & ~known_flags) ||
        (buffer->level == VK_COMMAND_BUFFER_LEVEL_SECONDARY &&
            (info->flags & VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT)) ||
        (buffer->draw_state && buffer->draw_state->suspended &&
            !(info->flags & VK_RENDERING_RESUMING_BIT)) ||
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
        !dynamic_rendering_view_mask(buffer->owner, info->viewMask) ||
        (!info->viewMask && (!info->layerCount || info->layerCount > osvgpu_max_framebuffer_layers)) ||
#else
        info->viewMask || !info->layerCount || info->layerCount > osvgpu_max_framebuffer_layers ||
#endif
        info->colorAttachmentCount > OSVGPU_MAX_SCOPE_COLORS ||
        (info->colorAttachmentCount && !info->pColorAttachments) ||
        !info->renderArea.extent.width || !info->renderArea.extent.height ||
        info->renderArea.offset.x < 0 || info->renderArea.offset.y < 0 ||
        static_cast<uint64_t>(info->renderArea.offset.x) +
            info->renderArea.extent.width > osvgpu_max_framebuffer_dimension ||
        static_cast<uint64_t>(info->renderArea.offset.y) +
            info->renderArea.extent.height > osvgpu_max_framebuffer_dimension) {
        reject_draw_command(buffer);
        return;
    }
#ifndef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    // No image has a depth or stencil format, so only a null view is valid.
    for (const VkRenderingAttachmentInfo *other :
            {info->pDepthAttachment, info->pStencilAttachment})
        if (other && (other->sType != VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO ||
                other->pNext || other->imageView)) {
            reject_draw_command(buffer);
            return;
        }
#endif
    osvgpu_render_scope scope{};
    scope.kind = osvgpu_scope_kind::dynamic;
    scope.area = info->renderArea;
    scope.layers = info->layerCount;
    uint32_t required_layers = scope.layers;
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    scope.view_mask = info->viewMask;
    if (scope.view_mask) {
        scope.layers = 1;
        required_layers = 0;
        for (uint32_t mask = scope.view_mask; mask; mask >>= 1) ++required_layers;
    }
#endif
    scope.flags = info->flags;
    scope.color_count = info->colorAttachmentCount;
    const uint64_t extent_x = static_cast<uint64_t>(info->renderArea.offset.x) +
        info->renderArea.extent.width;
    const uint64_t extent_y = static_cast<uint64_t>(info->renderArea.offset.y) +
        info->renderArea.extent.height;
    bool valid = true;
    AcquireSRWLockShared(&buffer->owner->sync_lock);
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    valid = load_rendering_depth(buffer->owner, info->pDepthAttachment,
        extent_x, extent_y, required_layers, scope.depth) &&
        load_rendering_depth(buffer->owner, info->pStencilAttachment,
            extent_x, extent_y, required_layers, scope.stencil, true);
    if (valid && scope.depth.view && scope.stencil.view)
        valid = scope.depth.view == scope.stencil.view &&
            scope.depth.layout == scope.stencil.layout &&
            scope.depth.resolve_mode == scope.stencil.resolve_mode &&
            scope.depth.resolve_view == scope.stencil.resolve_view &&
            scope.depth.resolve_layout == scope.stencil.resolve_layout;
#endif
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    if (valid && (scope.depth.format == VK_FORMAT_D24_UNORM_S8_UINT ||
            scope.stencil.format == VK_FORMAT_D24_UNORM_S8_UINT) &&
            (scope.depth.resolve_mode || scope.stencil.resolve_mode))
        valid = scope.depth.view && scope.stencil.view;
#endif
    for (uint32_t i = 0; valid && i < info->colorAttachmentCount; ++i)
        valid = load_rendering_color(buffer->owner, info->pColorAttachments[i],
            extent_x, extent_y, required_layers, scope.colors[i]);
    ReleaseSRWLockShared(&buffer->owner->sync_lock);
    // A resumption in the same command buffer as its suspension.
    if (valid && buffer->draw_state && buffer->draw_state->suspended)
        valid = same_rendering_contents(buffer->draw_state->suspended_scope, scope);
    if (!valid) {
        reject_draw_command(buffer);
        return;
    }
    osvgpu_draw_state *state = writable_draw_state(buffer);
    if (!state) return;
    if (!state->render_work) {
        state->first_instance_resumes = (scope.flags & VK_RENDERING_RESUMING_BIT) &&
            records_state_only(buffer->commands);
        state->first_instance = scope;
    }
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    if (graphics_enabled(buffer->owner)) {
        if (!spirv_begin_dynamic_scope(buffer, scope)) {
            reject_draw_command(buffer);
            return;
        }
        state->live_render_work = true;
    }
#endif
    state->scope = scope;
    state->suspended = false;
    state->render_work = true;
}

[[maybe_unused]] static VKAPI_ATTR void VKAPI_CALL cmd_end_rendering(VkCommandBuffer buffer)
{
    if (!command_buffer_recording(buffer)) return;
    osvgpu_draw_state *state = buffer->draw_state;
    if (!state || state->scope.kind != osvgpu_scope_kind::dynamic) {
        reject_draw_command(buffer);
        return;
    }
    const auto scope = state->scope;
    state->scope = {};
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    if (state->live_render_work)
        spirv_end_dynamic_scope(buffer, scope);
#endif
    state->suspended = (scope.flags & VK_RENDERING_SUSPENDING_BIT) != 0;
    if (state->suspended) state->suspended_scope = scope;
}

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" const osvgpu_draw_state *osvgpu_vulkan_fixture_draw_state(
    VkCommandBuffer buffer)
{
    return buffer ? buffer->draw_state : nullptr;
}

extern "C" bool osvgpu_vulkan_fixture_recording_rejected(VkCommandBuffer buffer)
{
    return buffer && buffer->bad_command;
}

extern "C" uint32_t osvgpu_vulkan_fixture_recorded_command_count(VkCommandBuffer buffer)
{
    uint32_t count = 0;
    for (auto *command = buffer ? buffer->commands : nullptr; command;
         command = command->next) ++count;
    return count;
}

#ifdef OSVGPU_RECORDING_FIXTURE
// Objects created on this device and not yet destroyed (descriptor sets and
// command buffers go with their pools). vkDestroyDevice is valid only at zero
// (VUID-vkDestroyDevice-device-05137), so the test asks first.
extern "C" uint32_t osvgpu_vulkan_fixture_live_children(VkDevice device)
{
    uint32_t count = 0;
    const auto add = [&count](const auto *item) {
        for (; item; item = item->next) ++count;
    };
    AcquireSRWLockShared(&device->sync_lock);
    add(device->owned_buffers);
    add(device->buffer_views);
    add(device->memories);
    for (auto *image = device->images; image; image = image->next) {
        ++count;
        add(image->views);
    }
    add(device->fences);
    add(device->semaphores);
    add(device->events);
    add(device->pipeline_caches);
    add(device->shader_modules);
    add(device->pipelines);
    add(device->samplers);
    add(device->descriptor_set_layouts);
    add(device->descriptor_update_templates);
    add(device->pipeline_layouts);
    add(device->descriptor_pools);
    add(device->render_passes);
    add(device->framebuffers);
    AcquireSRWLockShared(&device->command_pool_lock);
    add(device->command_pools);
    ReleaseSRWLockShared(&device->command_pool_lock);
    ReleaseSRWLockShared(&device->sync_lock);
    return count;
}
#endif

// Input aspect masks of a render pass made by vkCreateRenderPass2.
extern "C" bool osvgpu_vulkan_fixture_render_pass_input_aspects(VkDevice device,
    VkRenderPass handle, uint32_t subpass, uint32_t count,
    const VkImageAspectFlags *expected)
{
    if (!device || !expected) return false;
    AcquireSRWLockShared(&device->sync_lock);
    VkRenderPass found = find_render_pass(device, handle);
    const bool matches = found && subpass < found->subpass_count &&
        found->subpasses[subpass].input_count == count &&
        found->subpasses[subpass].input_aspects &&
        !std::memcmp(found->subpasses[subpass].input_aspects, expected,
            count * sizeof(*expected));
    ReleaseSRWLockShared(&device->sync_lock);
    return matches;
}
#endif
