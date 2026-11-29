// SPDX-License-Identifier: MIT
// Render pass and framebuffer objects. Included by osvgpu_vulkan_icd.cpp.
//
// These are host-side objects. The ICD keeps its own copy of the render pass
// description for a later graphics backend; nothing here records or submits
// rendering. Framebuffers keep their attachment handles and dimensions, and do
// not keep the render pass, which an application may destroy first.

#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
struct osvgpu_subpass_depth_resolve {
    VkResolveModeFlagBits mode;
    VkAttachmentReference destination;
};
#endif

struct osvgpu_subpass {
    VkSubpassDescriptionFlags flags;
    VkPipelineBindPoint bind_point;
    uint32_t input_count, color_count, preserve_count, view_mask;
    const VkAttachmentReference *inputs;
    const VkAttachmentReference *colors;
    const VkAttachmentReference *resolves;      // null, or color_count entries
    const VkAttachmentReference *depth_stencil; // null, or one entry
    const uint32_t *preserves;
#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
    osvgpu_subpass_depth_resolve depth_resolve;
#endif
    const VkImageAspectFlags *input_aspects; // null unless made by vkCreateRenderPass2
};

struct VkRenderPass_T {
    VkDevice_T *owner;
    VkRenderPass_T *next;
    VkAllocationCallbacks allocator;
    bool has_explicit_allocator;
    uint32_t attachment_count, subpass_count, dependency_count;
    // One allocation holds every array below and every array a subpass names.
    uint8_t *storage;
    const osvgpu_subpass *subpasses;
    const VkAttachmentDescription *attachments;
    const VkSubpassDependency *dependencies;
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
    const int32_t *view_offsets; // One per dependency, or null for implicit zero offsets.
#endif
};

static bool rgba8_d24s8_msaa4_subpass(VkRenderPass pass)
{
    if (!pass || pass->attachment_count != 2 || pass->subpass_count != 1)
        return false;
    const auto &subpass = pass->subpasses[0];
    return subpass.color_count == 1 &&
        subpass.colors[0].attachment == 0 && !subpass.input_count &&
        !subpass.preserve_count && (!subpass.resolves ||
            subpass.resolves[0].attachment == VK_ATTACHMENT_UNUSED) &&
        subpass.depth_stencil && subpass.depth_stencil->attachment == 1 &&
        pass->attachments[0].format == VK_FORMAT_R8G8B8A8_UNORM &&
        pass->attachments[0].samples == VK_SAMPLE_COUNT_4_BIT &&
        pass->attachments[1].format == VK_FORMAT_D24_UNORM_S8_UINT &&
        pass->attachments[1].samples == VK_SAMPLE_COUNT_4_BIT;
}

#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
static bool rgba8_depth_resolve_subpass(VkRenderPass pass)
{
    if (!pass || pass->attachment_count != 3 || pass->subpass_count != 1)
        return false;
    const auto &subpass = pass->subpasses[0];
    return !subpass.view_mask && subpass.color_count == 1 &&
        subpass.colors[0].attachment == 0 && !subpass.input_count &&
        !subpass.preserve_count &&
        (!subpass.resolves || subpass.resolves[0].attachment == VK_ATTACHMENT_UNUSED) &&
        subpass.depth_stencil && subpass.depth_stencil->attachment == 1 &&
        subpass.depth_resolve.mode == VK_RESOLVE_MODE_SAMPLE_ZERO_BIT &&
        subpass.depth_resolve.destination.attachment == 2 &&
        pass->attachments[0].format == VK_FORMAT_R8G8B8A8_UNORM &&
        pass->attachments[0].samples == VK_SAMPLE_COUNT_4_BIT &&
        (pass->attachments[1].format == VK_FORMAT_D16_UNORM ||
        pass->attachments[1].format == VK_FORMAT_D24_UNORM_S8_UINT) &&
        pass->attachments[1].samples == VK_SAMPLE_COUNT_4_BIT &&
        pass->attachments[2].format == pass->attachments[1].format &&
        pass->attachments[2].samples == VK_SAMPLE_COUNT_1_BIT;
}
#endif

// Compatibility signature for the RGBA8 graphics path with optional D16. Attachment
// load/store operations and layouts do not participate in compatibility.
static bool rgba8_subpass(VkRenderPass pass, bool depth = false)
{
    if (depth && rgba8_d24s8_msaa4_subpass(pass)) return true;
#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
    if (depth && rgba8_depth_resolve_subpass(pass)) return true;
#endif
    if (!pass || pass->attachment_count != (depth ? 2u : 1u) || pass->subpass_count != 1)
        return false;
    const auto &attachment = pass->attachments[0];
    const auto &subpass = pass->subpasses[0];
    const auto *transfer = pass->owner->transfer;
    const bool format = color_attachment_format(attachment.format) ||
        (!depth && transfer && transfer->backend.optimal_rgba8_target &&
            optimal_rgba8_target_format(attachment.format));
    return format && attachment.samples == VK_SAMPLE_COUNT_1_BIT && subpass.color_count == 1 &&
        subpass.colors[0].attachment == 0 && !subpass.input_count &&
        (!subpass.resolves || subpass.resolves[0].attachment == VK_ATTACHMENT_UNUSED) &&
        (depth ? subpass.depth_stencil && subpass.depth_stencil->attachment == 1 &&
            (pass->attachments[1].format == VK_FORMAT_D16_UNORM ||
                pass->attachments[1].format == VK_FORMAT_D24_UNORM_S8_UINT) &&
            pass->attachments[1].samples == VK_SAMPLE_COUNT_1_BIT :
            (!subpass.depth_stencil || subpass.depth_stencil->attachment == VK_ATTACHMENT_UNUSED)) &&
        !subpass.preserve_count;
}

// The 4x colour profile: one subpass with one 4x RGBA8 colour attachment, and
// optionally a 1x RGBA8 resolve attachment as the second one. No depth.
static bool rgba8_msaa4_subpass(VkRenderPass pass)
{
    if (!pass || pass->subpass_count != 1 ||
        (pass->attachment_count != 1 && pass->attachment_count != 2))
        return false;
    const auto &subpass = pass->subpasses[0];
    const auto &color = pass->attachments[0];
    if (subpass.color_count != 1 || subpass.colors[0].attachment != 0 ||
        subpass.input_count || subpass.preserve_count ||
        (subpass.depth_stencil && subpass.depth_stencil->attachment != VK_ATTACHMENT_UNUSED) ||
        color.format != VK_FORMAT_R8G8B8A8_UNORM || color.samples != VK_SAMPLE_COUNT_4_BIT)
        return false;
    const bool resolves = subpass.resolves &&
        subpass.resolves[0].attachment != VK_ATTACHMENT_UNUSED;
    if (pass->attachment_count == 1) return !resolves;
    return resolves && subpass.resolves[0].attachment == 1 &&
        pass->attachments[1].format == VK_FORMAT_R8G8B8A8_UNORM &&
        pass->attachments[1].samples == VK_SAMPLE_COUNT_1_BIT;
}

static bool rgba8_color_subpasses(VkRenderPass pass, bool allow_single = false); // vulkan/subpasses.inc

struct VkFramebuffer_T {
    VkDevice_T *owner;
    VkFramebuffer_T *next;
    VkAllocationCallbacks allocator;
    bool has_explicit_allocator;
    uint32_t attachment_count;
    VkImageView *attachments;
    uint32_t width, height, layers;
    uint64_t graphics_id;
    bool graphics_depth;
};

// Keeps every size computation below far from size_t overflow.
static constexpr uint32_t osvgpu_max_render_pass_elements = 4096;

static bool valid_attachment_references(const VkAttachmentReference *references,
    uint32_t count, uint32_t attachment_count)
{
    if (count && !references) return false;
    for (uint32_t i = 0; i < count; ++i)
        if (references[i].attachment != VK_ATTACHMENT_UNUSED &&
            references[i].attachment >= attachment_count)
            return false;
    return true;
}

static VkResult validate_render_pass_info(const VkRenderPassCreateInfo *info)
{
    if (!info || info->sType != VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO ||
        info->flags || !info->subpassCount || !info->pSubpasses ||
        (info->attachmentCount && !info->pAttachments) ||
        (info->dependencyCount && !info->pDependencies))
        return VK_ERROR_VALIDATION_FAILED;
    if (info->attachmentCount > osvgpu_max_render_pass_elements ||
        info->subpassCount > osvgpu_max_render_pass_elements ||
        info->dependencyCount > osvgpu_max_render_pass_elements)
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    for (uint32_t i = 0; i < info->subpassCount; ++i) {
        const VkSubpassDescription &subpass = info->pSubpasses[i];
        if (subpass.flags || subpass.pipelineBindPoint != VK_PIPELINE_BIND_POINT_GRAPHICS ||
            subpass.colorAttachmentCount > osvgpu_max_color_attachments ||
            subpass.inputAttachmentCount > osvgpu_max_render_pass_elements ||
            subpass.preserveAttachmentCount > osvgpu_max_render_pass_elements ||
            !valid_attachment_references(subpass.pInputAttachments,
                subpass.inputAttachmentCount, info->attachmentCount) ||
            !valid_attachment_references(subpass.pColorAttachments,
                subpass.colorAttachmentCount, info->attachmentCount) ||
            (subpass.pResolveAttachments && !valid_attachment_references(
                subpass.pResolveAttachments, subpass.colorAttachmentCount,
                info->attachmentCount)) ||
            (subpass.pDepthStencilAttachment && !valid_attachment_references(
                subpass.pDepthStencilAttachment, 1, info->attachmentCount)) ||
            (subpass.preserveAttachmentCount && !subpass.pPreserveAttachments))
            return VK_ERROR_VALIDATION_FAILED;
        for (uint32_t j = 0; j < subpass.preserveAttachmentCount; ++j)
            if (subpass.pPreserveAttachments[j] >= info->attachmentCount)
                return VK_ERROR_VALIDATION_FAILED;
    }
    for (uint32_t i = 0; i < info->dependencyCount; ++i) {
        const VkSubpassDependency &dependency = info->pDependencies[i];
        const bool source_external = dependency.srcSubpass == VK_SUBPASS_EXTERNAL;
        const bool destination_external = dependency.dstSubpass == VK_SUBPASS_EXTERNAL;
        if ((source_external && destination_external) ||
            (!source_external && dependency.srcSubpass >= info->subpassCount) ||
            (!destination_external && dependency.dstSubpass >= info->subpassCount) ||
            (!source_external && !destination_external &&
                dependency.srcSubpass > dependency.dstSubpass))
            return VK_ERROR_VALIDATION_FAILED;
    }
    return VK_SUCCESS;
}

// synchronization2's generic layouts become the layout of the referenced
// attachment's aspect (canonical_layout). The arrays are this render pass's own
// copies.
static void canonical_render_pass_layouts(VkDevice device,
    const VkAttachmentDescription *attachments, uint32_t attachment_count,
    const osvgpu_subpass *subpasses, uint32_t subpass_count)
{
    // The depth and stencil formats are one block of VkFormat values.
    const auto color = [attachments](uint32_t index) {
        const VkFormat format = attachments[index].format;
        return format < VK_FORMAT_D16_UNORM || format > VK_FORMAT_D32_SFLOAT_S8_UINT;
    };
    for (uint32_t i = 0; i < attachment_count; ++i) {
        auto &item = const_cast<VkAttachmentDescription &>(attachments[i]);
        item.initialLayout = canonical_layout(device, color(i), item.initialLayout);
        item.finalLayout = canonical_layout(device, color(i), item.finalLayout);
    }
    const auto references = [&](const VkAttachmentReference *items, uint32_t count) {
        for (uint32_t i = 0; items && i < count; ++i)
            if (items[i].attachment < attachment_count)
                const_cast<VkAttachmentReference &>(items[i]).layout = canonical_layout(
                    device, color(items[i].attachment), items[i].layout);
    };
    for (uint32_t i = 0; i < subpass_count; ++i) {
        references(subpasses[i].inputs, subpasses[i].input_count);
        references(subpasses[i].colors, subpasses[i].color_count);
        references(subpasses[i].resolves, subpasses[i].color_count);
        references(subpasses[i].depth_stencil, 1);
    }
}

template <typename T>
static const T *copy_render_pass_array(uint8_t *&cursor, const T *source, size_t count)
{
    if (!source || !count) return nullptr;
    T *destination = reinterpret_cast<T *>(cursor);
    std::memcpy(destination, source, count * sizeof(T));
    cursor += count * sizeof(T);
    return destination;
}

static void release_render_pass(VkRenderPass render_pass,
    const VkAllocationCallbacks &allocator)
{
    free_vulkan_array(render_pass->storage, allocator);
    free_vulkan_object(render_pass, allocator);
}

static VkRenderPass find_render_pass(VkDevice device, VkRenderPass render_pass)
{
    for (VkRenderPass item = device->render_passes; item; item = item->next)
        if (item == render_pass) return item;
    return VK_NULL_HANDLE;
}

static VkImageAspectFlags format_aspects(VkFormat format)
{
    switch (format) {
    case VK_FORMAT_D16_UNORM:
    case VK_FORMAT_X8_D24_UNORM_PACK32:
    case VK_FORMAT_D32_SFLOAT:
        return VK_IMAGE_ASPECT_DEPTH_BIT;
    case VK_FORMAT_S8_UINT:
        return VK_IMAGE_ASPECT_STENCIL_BIT;
    case VK_FORMAT_D16_UNORM_S8_UINT:
    case VK_FORMAT_D24_UNORM_S8_UINT:
    case VK_FORMAT_D32_SFLOAT_S8_UINT:
        return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    default:
        return VK_IMAGE_ASPECT_COLOR_BIT;
    }
}


// input_aspects is null, or one array per subpass (null without inputs).
static VkResult create_render_pass_object(VkDevice device,
    const VkRenderPassCreateInfo *info, const VkImageAspectFlags *const *input_aspects,
    const VkAllocationCallbacks *allocator, VkRenderPass *out
#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
    , const osvgpu_subpass_depth_resolve *depth_resolves = nullptr
#endif
)
{
    if (!out) return VK_ERROR_VALIDATION_FAILED;
    *out = VK_NULL_HANDLE;
    if (!device || !layout_allocator_valid(allocator)) return VK_ERROR_VALIDATION_FAILED;
    const VkResult validation = validate_render_pass_info(info);
    if (validation != VK_SUCCESS) return validation;

    const VkRenderPassMultiviewCreateInfo *multiview = nullptr;
    const VkRenderPassInputAttachmentAspectCreateInfo *legacy_aspects = nullptr;
    if (walk_create_info_chain(info->pNext, [&](const VkBaseInStructure &node) {
#ifdef OSVGPU_INTERNAL_VULKAN_MAINTENANCE2
            if (node.sType == VK_STRUCTURE_TYPE_RENDER_PASS_INPUT_ATTACHMENT_ASPECT_CREATE_INFO &&
                maintenance2_device_enabled(device)) {
                if (legacy_aspects || input_aspects) return VK_ERROR_VALIDATION_FAILED;
                legacy_aspects = reinterpret_cast<const VkRenderPassInputAttachmentAspectCreateInfo *>(&node);
            }
#endif
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
            if (node.sType == VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO)
                multiview = reinterpret_cast<const VkRenderPassMultiviewCreateInfo *>(&node);
#else
            (void)node;
#endif
            return VK_SUCCESS;
        }) != VK_SUCCESS) return VK_ERROR_VALIDATION_FAILED;
    if (multiview && multiview->subpassCount) {
        if (multiview->subpassCount != info->subpassCount || !multiview->pViewMasks)
            return VK_ERROR_VALIDATION_FAILED;
        const bool enabled = multiview->pViewMasks[0] != 0;
#if defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_WDDM_FIXTURE) && !defined(OSVGPU_RECORDING_FIXTURE)
        if (enabled && !device->multiview_enabled) return VK_ERROR_FEATURE_NOT_PRESENT;
#endif
        for (uint32_t i = 0; i < info->subpassCount; ++i) {
            const uint32_t mask = multiview->pViewMasks[i];
            if ((mask != 0) != enabled || mask >= (1u << osvgpu_color_attachment_layers))
                return VK_ERROR_VALIDATION_FAILED;
        }
    }

    if (legacy_aspects) {
        if (!legacy_aspects->aspectReferenceCount || !legacy_aspects->pAspectReferences)
            return VK_ERROR_VALIDATION_FAILED;
        for (uint32_t i = 0; i < legacy_aspects->aspectReferenceCount; ++i) {
            const auto &reference = legacy_aspects->pAspectReferences[i];
            if (reference.subpass >= info->subpassCount) return VK_ERROR_VALIDATION_FAILED;
            const auto &subpass = info->pSubpasses[reference.subpass];
            if (reference.inputAttachmentIndex >= subpass.inputAttachmentCount ||
                !reference.aspectMask || (reference.aspectMask & ~(VK_IMAGE_ASPECT_COLOR_BIT |
                    VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)))
                return VK_ERROR_VALIDATION_FAILED;
            const auto attachment = subpass.pInputAttachments[reference.inputAttachmentIndex].attachment;
            if (attachment != VK_ATTACHMENT_UNUSED &&
                (reference.aspectMask & ~format_aspects(info->pAttachments[attachment].format)))
                return VK_ERROR_VALIDATION_FAILED;
        }
    }
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
    const bool multiview_enabled = multiview && multiview->subpassCount &&
        multiview->pViewMasks[0] != 0;
    const int32_t *view_offsets = nullptr;
    if (multiview && multiview->dependencyCount) {
        if (multiview->dependencyCount != info->dependencyCount || !multiview->pViewOffsets)
            return VK_ERROR_VALIDATION_FAILED;
        view_offsets = multiview->pViewOffsets;
    }
    if (multiview && multiview->correlationMaskCount) {
        if (!multiview_enabled || !multiview->pCorrelationMasks ||
            multiview->correlationMaskCount > osvgpu_color_attachment_layers)
            return VK_ERROR_VALIDATION_FAILED;
        uint32_t correlated = 0;
        for (uint32_t i = 0; i < multiview->correlationMaskCount; ++i) {
            const uint32_t mask = multiview->pCorrelationMasks[i];
            if ((mask & correlated) || mask >= (1u << osvgpu_color_attachment_layers))
                return VK_ERROR_VALIDATION_FAILED;
            correlated |= mask;
        }
    }
    for (uint32_t i = 0; i < info->dependencyCount; ++i) {
        const auto &dependency = info->pDependencies[i];
        const bool local = (dependency.dependencyFlags & VK_DEPENDENCY_VIEW_LOCAL_BIT) != 0;
        const bool external = dependency.srcSubpass == VK_SUBPASS_EXTERNAL ||
            dependency.dstSubpass == VK_SUBPASS_EXTERNAL;
        const bool self = dependency.srcSubpass == dependency.dstSubpass;
        const int32_t offset = view_offsets ? view_offsets[i] : 0;
        if ((local && (!multiview_enabled || external)) ||
            (offset && (!local || self)) ||
            (self && multiview_enabled && !local &&
                __builtin_popcount(multiview->pViewMasks[dependency.srcSubpass]) > 1))
            return VK_ERROR_VALIDATION_FAILED;
    }
#endif

    // Subpass records hold pointers and go first; the rest is 4-byte aligned.
    static_assert(alignof(VkAttachmentDescription) == 4 &&
        alignof(VkSubpassDependency) == 4 && alignof(VkAttachmentReference) == 4,
        "render pass storage layout assumes 4-byte aligned trailing arrays");
    size_t bytes = info->subpassCount * sizeof(osvgpu_subpass) +
        info->attachmentCount * sizeof(VkAttachmentDescription) +
        info->dependencyCount * sizeof(VkSubpassDependency);
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
    if (view_offsets) bytes += info->dependencyCount * sizeof(*view_offsets);
#endif
    for (uint32_t i = 0; i < info->subpassCount; ++i) {
        const VkSubpassDescription &subpass = info->pSubpasses[i];
        const size_t references = static_cast<size_t>(subpass.inputAttachmentCount) +
            subpass.colorAttachmentCount +
            (subpass.pResolveAttachments ? subpass.colorAttachmentCount : 0) +
            (subpass.pDepthStencilAttachment ? 1 : 0);
        bytes += references * sizeof(VkAttachmentReference) +
            subpass.preserveAttachmentCount * sizeof(uint32_t) +
            ((input_aspects || legacy_aspects) ? subpass.inputAttachmentCount * sizeof(VkImageAspectFlags) : 0);
    }

    const VkAllocationCallbacks effective =
        effective_pipeline_cache_allocator(device, allocator);
    const VkAllocationCallbacks *callbacks = effective.pfnAllocation ? &effective : nullptr;
    auto *render_pass = allocate_vulkan_object<VkRenderPass_T>(callbacks,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!render_pass) return VK_ERROR_OUT_OF_HOST_MEMORY;
    render_pass->allocator = effective;
    render_pass->has_explicit_allocator = allocator != nullptr;
    // uint64_t elements give the storage the alignment the subpass records need.
    render_pass->storage = reinterpret_cast<uint8_t *>(allocate_vulkan_array<uint64_t>(
        callbacks, (bytes + sizeof(uint64_t) - 1) / sizeof(uint64_t)));
    if (!render_pass->storage) {
        release_render_pass(render_pass, effective);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }

    uint8_t *cursor = render_pass->storage;
    auto *subpasses = reinterpret_cast<osvgpu_subpass *>(cursor);
    cursor += info->subpassCount * sizeof(osvgpu_subpass);
    render_pass->attachments = copy_render_pass_array(cursor, info->pAttachments,
        info->attachmentCount);
    render_pass->dependencies = copy_render_pass_array(cursor, info->pDependencies,
        info->dependencyCount);
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
    render_pass->view_offsets = copy_render_pass_array(cursor, view_offsets,
        info->dependencyCount);
#endif
    for (uint32_t i = 0; i < info->subpassCount; ++i) {
        const VkSubpassDescription &source = info->pSubpasses[i];
        osvgpu_subpass &subpass = subpasses[i];
        subpass = {};
#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
        if (depth_resolves) subpass.depth_resolve = depth_resolves[i];
#endif
        subpass.flags = source.flags;
        if (multiview && multiview->subpassCount)
            subpass.view_mask = multiview->pViewMasks[i];
        subpass.bind_point = source.pipelineBindPoint;
        subpass.input_count = source.inputAttachmentCount;
        subpass.color_count = source.colorAttachmentCount;
        subpass.preserve_count = source.preserveAttachmentCount;
        subpass.inputs = copy_render_pass_array(cursor, source.pInputAttachments,
            source.inputAttachmentCount);
        subpass.colors = copy_render_pass_array(cursor, source.pColorAttachments,
            source.colorAttachmentCount);
        subpass.resolves = copy_render_pass_array(cursor, source.pResolveAttachments,
            source.colorAttachmentCount);
        subpass.depth_stencil = copy_render_pass_array(cursor,
            source.pDepthStencilAttachment, 1);
        subpass.preserves = copy_render_pass_array(cursor, source.pPreserveAttachments,
            source.preserveAttachmentCount);
        if (input_aspects)
            subpass.input_aspects = copy_render_pass_array(cursor, input_aspects[i],
                source.inputAttachmentCount);
        if (legacy_aspects && subpass.input_count) {
            auto *masks = reinterpret_cast<VkImageAspectFlags *>(cursor);
            cursor += subpass.input_count * sizeof(*masks);
            for (uint32_t j = 0; j < subpass.input_count; ++j) {
                const auto attachment = subpass.inputs[j].attachment;
                masks[j] = attachment == VK_ATTACHMENT_UNUSED ? 0 :
                    format_aspects(info->pAttachments[attachment].format);
            }
            for (uint32_t j = 0; j < legacy_aspects->aspectReferenceCount; ++j) {
                const auto &reference = legacy_aspects->pAspectReferences[j];
                if (reference.subpass == i) masks[reference.inputAttachmentIndex] = reference.aspectMask;
            }
            subpass.input_aspects = masks;
        }
    }
    canonical_render_pass_layouts(device, render_pass->attachments,
        info->attachmentCount, subpasses, info->subpassCount);
    render_pass->subpasses = subpasses;
    render_pass->attachment_count = info->attachmentCount;
    render_pass->subpass_count = info->subpassCount;
    render_pass->dependency_count = info->dependencyCount;
    render_pass->owner = device;
    AcquireSRWLockExclusive(&device->sync_lock);
    render_pass->next = device->render_passes;
    device->render_passes = render_pass;
    ReleaseSRWLockExclusive(&device->sync_lock);
    *out = render_pass;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL create_render_pass(VkDevice device,
    const VkRenderPassCreateInfo *info, const VkAllocationCallbacks *allocator,
    VkRenderPass *out)
{
#ifdef OSVGPU_RECORDING_FIXTURE
    // VUID-VkAttachmentDescription-format-06699, which only the version 2 path
    // checks. Every format of the fixture has a colour component.
    if (info && info->pAttachments)
        for (uint32_t i = 0; i < info->attachmentCount; ++i)
            if (info->pAttachments[i].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD &&
                info->pAttachments[i].initialLayout == VK_IMAGE_LAYOUT_UNDEFINED) {
                if (out) *out = VK_NULL_HANDLE;
                return VK_ERROR_VALIDATION_FAILED;
            }
#endif
    return create_render_pass_object(device, info, nullptr, allocator, out);
}

static VKAPI_ATTR void VKAPI_CALL destroy_render_pass(VkDevice device,
    VkRenderPass render_pass, const VkAllocationCallbacks *allocator)
{
    if (!device || !render_pass) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkRenderPass found = find_render_pass(device, render_pass);
    if (!found || !layout_destroy_allocator_valid(found->has_explicit_allocator,
            allocator)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
    auto **link = &device->render_passes;
    while (*link != found) link = &(*link)->next;
    *link = found->next;
    const VkAllocationCallbacks destroy_allocator = allocator ? *allocator : found->allocator;
    ReleaseSRWLockExclusive(&device->sync_lock);
    debug_utils_clear_object_metadata(device, VK_OBJECT_TYPE_RENDER_PASS,
        debug_utils_handle_key(found));
    release_render_pass(found, destroy_allocator);
}

static void release_framebuffer(VkFramebuffer framebuffer,
    const VkAllocationCallbacks &allocator)
{
    free_vulkan_array(framebuffer->attachments, allocator);
    free_vulkan_object(framebuffer, allocator);
}

// The caller holds device->sync_lock.
static VkImageView find_live_image_view(VkDevice device, VkImageView view)
{
    for (VkImage image = device->images; image; image = image->next)
        for (VkImageView item = image->views; item; item = item->next)
            if (item == view) return item;
    return VK_NULL_HANDLE;
}

// The caller holds device->sync_lock.
static bool framebuffer_matches_render_pass(VkDevice device,
    const VkFramebufferCreateInfo *info)
{
    VkRenderPass render_pass = find_render_pass(device, info->renderPass);
    if (!render_pass || render_pass->attachment_count != info->attachmentCount)
        return false;
    const bool graphics = graphics_enabled(device);
    if (info->layers > 1 && graphics &&
        (!rgba8_color_subpasses(render_pass, true) || render_pass->subpasses[0].view_mask))
        return false;
    for (uint32_t i = 0; i < info->attachmentCount; ++i) {
        VkImageView view = find_live_image_view(device, info->pAttachments[i]);
        if (!view || view->format != render_pass->attachments[i].format) return false;
        // The transfer profile keeps its existing host framebuffer contract.
        if (!graphics &&
            (!device->transfer || !device->transfer->backend.spirv_depth_draw)) continue;
        const auto image = view->image;
        if (!image->live || image->destroy_requested ||
            info->width > image->extent.width || info->height > image->extent.height ||
            info->layers > view->range.layerCount)
            return false;
        for (uint32_t j = 0; j < render_pass->subpass_count; ++j) {
            const auto &subpass = render_pass->subpasses[j];
            for (uint32_t k = 0; k < subpass.color_count; ++k)
                if (subpass.colors[k].attachment == i &&
                    !(view->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
                    return false;
            if (subpass.depth_stencil && subpass.depth_stencil->attachment == i &&
                !(view->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))
                return false;
        }
    }
    return true;
}

static VKAPI_ATTR VkResult VKAPI_CALL create_framebuffer(VkDevice device,
    const VkFramebufferCreateInfo *info, const VkAllocationCallbacks *allocator,
    VkFramebuffer *out)
{
    if (!out) return VK_ERROR_VALIDATION_FAILED;
    *out = VK_NULL_HANDLE;
    // No flag is supported: imageless framebuffers need a feature the device lacks.
    if (!device || !layout_allocator_valid(allocator) || !info ||
        info->sType != VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO || info->flags ||
        !info->renderPass || (info->attachmentCount && !info->pAttachments) ||
        info->attachmentCount > osvgpu_max_render_pass_elements ||
        !info->width || info->width > osvgpu_max_framebuffer_dimension ||
        !info->height || info->height > osvgpu_max_framebuffer_dimension ||
        !info->layers || info->layers > (graphics_enabled(device) ?
            graphics_framebuffer_layer_limit(device->physical) : osvgpu_max_framebuffer_layers))
        return VK_ERROR_VALIDATION_FAILED;

    const VkAllocationCallbacks effective =
        effective_pipeline_cache_allocator(device, allocator);
    const VkAllocationCallbacks *callbacks = effective.pfnAllocation ? &effective : nullptr;
    auto *framebuffer = allocate_vulkan_object<VkFramebuffer_T>(callbacks,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!framebuffer) return VK_ERROR_OUT_OF_HOST_MEMORY;
    framebuffer->allocator = effective;
    framebuffer->has_explicit_allocator = allocator != nullptr;
    if (info->attachmentCount) {
        framebuffer->attachments = allocate_vulkan_array<VkImageView>(callbacks,
            info->attachmentCount);
        if (!framebuffer->attachments) {
            release_framebuffer(framebuffer, effective);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        std::memcpy(framebuffer->attachments, info->pAttachments,
            info->attachmentCount * sizeof(VkImageView));
    }
    framebuffer->attachment_count = info->attachmentCount;
    framebuffer->width = info->width;
    framebuffer->height = info->height;
    framebuffer->layers = info->layers;
    framebuffer->owner = device;
    AcquireSRWLockExclusive(&device->sync_lock);
    if (!framebuffer_matches_render_pass(device, info)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        release_framebuffer(framebuffer, effective);
        return VK_ERROR_VALIDATION_FAILED;
    }
    const auto pass = find_render_pass(device, info->renderPass);
    framebuffer->graphics_depth = device->transfer && device->transfer->backend.spirv_depth_draw &&
        rgba8_subpass(pass, true);
    // A pass with several color subpasses needs ordered attachment work
    // (vulkan/subpasses.inc).
    if (rgba8_subpass(pass) || framebuffer->graphics_depth ||
        (device->transfer && device->transfer->backend.rgba8_msaa4 &&
            rgba8_msaa4_subpass(pass)) ||
        (device->transfer && device->transfer->backend.spirv_attachment_work &&
            rgba8_color_subpasses(pass))) {
        if (device->next_graphics_framebuffer_id == UINT64_MAX) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            release_framebuffer(framebuffer, effective);
            return VK_ERROR_TOO_MANY_OBJECTS;
        }
        framebuffer->graphics_id = ++device->next_graphics_framebuffer_id;
    }
    framebuffer->next = device->framebuffers;
    device->framebuffers = framebuffer;
    ReleaseSRWLockExclusive(&device->sync_lock);
    *out = framebuffer;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL destroy_framebuffer(VkDevice device,
    VkFramebuffer framebuffer, const VkAllocationCallbacks *allocator)
{
    if (!device || !framebuffer) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    auto **link = &device->framebuffers;
    while (*link && *link != framebuffer) link = &(*link)->next;
    VkFramebuffer found = *link;
    if (!found || !layout_destroy_allocator_valid(found->has_explicit_allocator,
            allocator)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
    *link = found->next;
    const VkAllocationCallbacks destroy_allocator = allocator ? *allocator : found->allocator;
    ReleaseSRWLockExclusive(&device->sync_lock);
    debug_utils_clear_object_metadata(device, VK_OBJECT_TYPE_FRAMEBUFFER,
        debug_utils_handle_key(found));
    release_framebuffer(found, destroy_allocator);
}

// Device teardown. No other thread may use the device here.
static void release_device_render_objects(VkDevice device)
{
    while (device->framebuffers) {
        VkFramebuffer framebuffer = device->framebuffers;
        device->framebuffers = framebuffer->next;
        release_framebuffer(framebuffer, framebuffer->allocator);
    }
    while (device->render_passes) {
        VkRenderPass render_pass = device->render_passes;
        device->render_passes = render_pass->next;
        release_render_pass(render_pass, render_pass->allocator);
    }
}

static PFN_vkVoidFunction render_object_proc_addr(const char *name)
{
    if (!std::strcmp(name, "vkCreateRenderPass"))
        return reinterpret_cast<PFN_vkVoidFunction>(create_render_pass);
    if (!std::strcmp(name, "vkDestroyRenderPass"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_render_pass);
    if (!std::strcmp(name, "vkCreateFramebuffer"))
        return reinterpret_cast<PFN_vkVoidFunction>(create_framebuffer);
    if (!std::strcmp(name, "vkDestroyFramebuffer"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_framebuffer);
    return nullptr;
}

#ifdef OSVGPU_WDDM_FIXTURE
// Compares the retained copy with a description the caller still holds.
extern "C" bool osvgpu_vulkan_fixture_render_pass_matches(VkDevice device,
    VkRenderPass handle, const VkRenderPassCreateInfo *expected)
{
    if (!device || !expected) return false;
    const auto same = [](const void *left, const void *right, size_t bytes) {
        if (!bytes) return true;
        return left && right && !std::memcmp(left, right, bytes);
    };
    AcquireSRWLockShared(&device->sync_lock);
    VkRenderPass found = find_render_pass(device, handle);
    bool matches = found && found->attachment_count == expected->attachmentCount &&
        found->subpass_count == expected->subpassCount &&
        found->dependency_count == expected->dependencyCount &&
        same(found->attachments, expected->pAttachments,
            expected->attachmentCount * sizeof(VkAttachmentDescription)) &&
        same(found->dependencies, expected->pDependencies,
            expected->dependencyCount * sizeof(VkSubpassDependency));
    for (uint32_t i = 0; matches && i < expected->subpassCount; ++i) {
        const osvgpu_subpass &a = found->subpasses[i];
        const VkSubpassDescription &b = expected->pSubpasses[i];
        matches = a.flags == b.flags && a.bind_point == b.pipelineBindPoint &&
            a.input_count == b.inputAttachmentCount &&
            a.color_count == b.colorAttachmentCount &&
            a.preserve_count == b.preserveAttachmentCount &&
            same(a.inputs, b.pInputAttachments,
                a.input_count * sizeof(VkAttachmentReference)) &&
            same(a.colors, b.pColorAttachments,
                a.color_count * sizeof(VkAttachmentReference)) &&
            !a.resolves == !(b.pResolveAttachments && b.colorAttachmentCount) &&
            (!a.resolves || same(a.resolves, b.pResolveAttachments,
                a.color_count * sizeof(VkAttachmentReference))) &&
            !a.depth_stencil == !b.pDepthStencilAttachment &&
            (!a.depth_stencil || same(a.depth_stencil, b.pDepthStencilAttachment,
                sizeof(VkAttachmentReference))) &&
            same(a.preserves, b.pPreserveAttachments,
                a.preserve_count * sizeof(uint32_t));
    }
    ReleaseSRWLockShared(&device->sync_lock);
    return matches;
}

// Compares the retained attachment handles and size with expected values.
extern "C" bool osvgpu_vulkan_fixture_framebuffer_matches(VkDevice device,
    VkFramebuffer handle, const VkFramebufferCreateInfo *expected)
{
    if (!device || !expected) return false;
    bool matches = false;
    AcquireSRWLockShared(&device->sync_lock);
    for (VkFramebuffer item = device->framebuffers; item; item = item->next) {
        if (item != handle) continue;
        matches = item->attachment_count == expected->attachmentCount &&
            item->width == expected->width && item->height == expected->height &&
            item->layers == expected->layers;
        for (uint32_t i = 0; matches && i < expected->attachmentCount; ++i)
            matches = item->attachments[i] == expected->pAttachments[i];
        break;
    }
    ReleaseSRWLockShared(&device->sync_lock);
    return matches;
}
#endif
