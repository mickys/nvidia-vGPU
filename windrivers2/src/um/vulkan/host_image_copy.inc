// SPDX-License-Identifier: MIT
// VK_EXT_host_image_copy. Included by osvgpu_vulkan_icd.cpp after
// vulkan/transfer2.inc.
//
// A linear image is a tightly packed array in host memory, and the GPU reads and
// writes the same snooped pages through the one host-coherent memory type. Host
// copies are therefore plain memory copies and every supported layout has the
// same bytes. The linear transfer formats (vulkan/linear_format.inc) report
// HOST_IMAGE_TRANSFER for linear tiling. Host data is in the image's format.
//
// The extension needs VK_KHR_copy_commands2 on this 1.0 device, so it (and its
// other dependency, VK_KHR_format_feature_flags2) is offered exactly where that
// extension is.
//
// Nothing this device offers extends these commands' info structures, regions or
// transitions, so every node of their pNext chains is skipped, at every level
// (vulkan/create_chain.inc); only a looping chain is refused. The checks that
// return an error only keep invalid calls inside the driver's own allocations.

static bool physical_host_image_copy_supported(VkPhysicalDevice physical)
{
    return physical_copy_commands2_supported(physical);
}

// Both lists of VkPhysicalDeviceHostImageCopyProperties. An image keeps its
// bytes in every layout, so any layout it can be in works for either side.
static constexpr VkImageLayout osvgpu_host_copy_layouts[] = {
    VK_IMAGE_LAYOUT_GENERAL,
    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
};

static bool host_copy_layout(VkImageLayout layout)
{
    for (const VkImageLayout candidate : osvgpu_host_copy_layouts)
        if (candidate == layout) return true;
    return false;
}

static void write_host_copy_layouts(uint32_t *count, VkImageLayout *layouts)
{
    constexpr uint32_t available = static_cast<uint32_t>(
        sizeof(osvgpu_host_copy_layouts) / sizeof(osvgpu_host_copy_layouts[0]));
    if (!layouts) {
        *count = available;
        return;
    }
    if (*count > available) *count = available;
    std::memcpy(layouts, osvgpu_host_copy_layouts, *count * sizeof(layouts[0]));
}

static void host_copy_properties(VkPhysicalDeviceHostImageCopyProperties *out)
{
    write_host_copy_layouts(&out->copySrcLayoutCount, out->pCopySrcLayouts);
    write_host_copy_layouts(&out->copyDstLayoutCount, out->pCopyDstLayouts);
    // No optimal tiling exists, so there is no layout to identify.
    std::memset(out->optimalTilingLayoutUUID, 0, VK_UUID_SIZE);
    out->identicalMemoryTypeRequirements = VK_TRUE;
}

// ---- images and regions ------------------------------------------------------
// The caller holds device->sync_lock for the three helpers below.
static bool host_copy_image_usable(VkDevice device, VkImage image)
{
    return image && image->owner == device && image->live && !image->destroy_requested &&
        !image->destroying && image->storage && image->storage->allocation && image->memory &&
        !image->memory->freed && linear_texel_bytes(image->format) && !image->graphics_id &&
        image->tiling == VK_IMAGE_TILING_LINEAR &&
        (image->usage & VK_IMAGE_USAGE_HOST_TRANSFER_BIT);
}

static bool host_copy_image_ready(VkDevice device, VkImage image, VkImageLayout layout)
{
    return host_copy_image_usable(device, image) && host_copy_layout(layout) &&
        image->layout == layout;
}

static unsigned char *host_copy_texels(VkImage image)
{
    return static_cast<unsigned char *>(image->memory->backing) +
        image->storage->memory_offset;
}

// A rectangle of the one subresource. With VK_HOST_IMAGE_COPY_MEMCPY_BIT it has
// to be the whole subresource.
static bool host_copy_rectangle(VkImage image, const VkImageSubresourceLayers &layers,
    const VkOffset3D &offset, const VkExtent3D &extent, bool whole)
{
    if (layers.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT || layers.mipLevel ||
        layers.baseArrayLayer ||
        (layers.layerCount != 1 && layers.layerCount != VK_REMAINING_ARRAY_LAYERS) ||
        offset.x < 0 || offset.y < 0 || offset.z || !extent.width || !extent.height ||
        extent.depth != 1 ||
        static_cast<uint64_t>(offset.x) + extent.width > image->extent.width ||
        static_cast<uint64_t>(offset.y) + extent.height > image->extent.height)
        return false;
    return !whole || (!offset.x && !offset.y && extent.width == image->extent.width &&
        extent.height == image->extent.height);
}

// Pitches and width are in bytes.
static void copy_texel_rows(unsigned char *destination, uint64_t destination_pitch,
    const unsigned char *source, uint64_t source_pitch, uint64_t width, uint32_t height)
{
    for (uint32_t row = 0; row < height; ++row)
        std::memmove(destination + row * destination_pitch, source + row * source_pitch,
            static_cast<size_t>(width));
}

// VkMemoryToImageCopy and VkImageToMemoryCopy differ only in the constness of
// the host pointer. memoryImageHeight separates slices, and the subresource has
// one slice, so only memoryRowLength changes the addresses.
template <typename Region>
static bool host_copy_region_valid(VkImage image, const Region &region, bool whole)
{
    if (!region.pHostPointer ||
        !host_copy_rectangle(image, region.imageSubresource, region.imageOffset,
            region.imageExtent, whole))
        return false;
    if (whole) return !region.memoryRowLength && !region.memoryImageHeight;
    return (!region.memoryRowLength || region.memoryRowLength >= region.imageExtent.width) &&
        region.memoryRowLength <= INT32_MAX &&
        (!region.memoryImageHeight || region.memoryImageHeight >= region.imageExtent.height);
}

template <typename Region>
static unsigned char *host_copy_region_texels(VkImage image, const Region &region)
{
    return host_copy_texels(image) +
        static_cast<uint64_t>(region.imageOffset.y) * image->row_pitch +
        static_cast<uint64_t>(region.imageOffset.x) * linear_texel_bytes(image->format);
}

// ---- commands ----------------------------------------------------------------
static VKAPI_ATTR VkResult VKAPI_CALL host_copy_memory_to_image(VkDevice device,
    const VkCopyMemoryToImageInfoEXT *info)
{
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_COPY_MEMORY_TO_IMAGE_INFO_EXT ||
        !skip_create_info_chain(info->pNext) ||
        (info->flags & ~VK_HOST_IMAGE_COPY_MEMCPY_BIT_EXT) || !info->regionCount ||
        !info->pRegions)
        return VK_ERROR_INITIALIZATION_FAILED;
    const bool whole = (info->flags & VK_HOST_IMAGE_COPY_MEMCPY_BIT_EXT) != 0;
    AcquireSRWLockShared(&device->sync_lock);
    VkImage image = info->dstImage;
    bool valid = host_copy_image_ready(device, image, info->dstImageLayout);
    for (uint32_t i = 0; valid && i < info->regionCount; ++i)
        valid = info->pRegions[i].sType == VK_STRUCTURE_TYPE_MEMORY_TO_IMAGE_COPY_EXT &&
            skip_create_info_chain(info->pRegions[i].pNext) &&
            host_copy_region_valid(image, info->pRegions[i], whole);
    for (uint32_t i = 0; valid && i < info->regionCount; ++i) {
        const auto &region = info->pRegions[i];
        const uint64_t texel = linear_texel_bytes(image->format);
        copy_texel_rows(host_copy_region_texels(image, region), image->row_pitch,
            static_cast<const unsigned char *>(region.pHostPointer),
            texel * (region.memoryRowLength ? region.memoryRowLength : region.imageExtent.width),
            texel * region.imageExtent.width, region.imageExtent.height);
    }
    ReleaseSRWLockShared(&device->sync_lock);
    return valid ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR VkResult VKAPI_CALL host_copy_image_to_memory(VkDevice device,
    const VkCopyImageToMemoryInfoEXT *info)
{
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_COPY_IMAGE_TO_MEMORY_INFO_EXT ||
        !skip_create_info_chain(info->pNext) ||
        (info->flags & ~VK_HOST_IMAGE_COPY_MEMCPY_BIT_EXT) || !info->regionCount ||
        !info->pRegions)
        return VK_ERROR_INITIALIZATION_FAILED;
    const bool whole = (info->flags & VK_HOST_IMAGE_COPY_MEMCPY_BIT_EXT) != 0;
    AcquireSRWLockShared(&device->sync_lock);
    VkImage image = info->srcImage;
    bool valid = host_copy_image_ready(device, image, info->srcImageLayout);
    for (uint32_t i = 0; valid && i < info->regionCount; ++i)
        valid = info->pRegions[i].sType == VK_STRUCTURE_TYPE_IMAGE_TO_MEMORY_COPY_EXT &&
            skip_create_info_chain(info->pRegions[i].pNext) &&
            host_copy_region_valid(image, info->pRegions[i], whole);
    for (uint32_t i = 0; valid && i < info->regionCount; ++i) {
        const auto &region = info->pRegions[i];
        const uint64_t texel = linear_texel_bytes(image->format);
        copy_texel_rows(static_cast<unsigned char *>(region.pHostPointer),
            texel * (region.memoryRowLength ? region.memoryRowLength : region.imageExtent.width),
            host_copy_region_texels(image, region), image->row_pitch,
            texel * region.imageExtent.width, region.imageExtent.height);
    }
    ReleaseSRWLockShared(&device->sync_lock);
    return valid ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR VkResult VKAPI_CALL host_copy_image_to_image(VkDevice device,
    const VkCopyImageToImageInfoEXT *info)
{
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_COPY_IMAGE_TO_IMAGE_INFO_EXT ||
        !skip_create_info_chain(info->pNext) ||
        (info->flags & ~VK_HOST_IMAGE_COPY_MEMCPY_BIT_EXT) || !info->regionCount ||
        !info->pRegions)
        return VK_ERROR_INITIALIZATION_FAILED;
    const bool whole = (info->flags & VK_HOST_IMAGE_COPY_MEMCPY_BIT_EXT) != 0;
    AcquireSRWLockShared(&device->sync_lock);
    VkImage source = info->srcImage, destination = info->dstImage;
    // The two images must have been created with the same parameters.
    bool valid = host_copy_image_ready(device, source, info->srcImageLayout) &&
        host_copy_image_ready(device, destination, info->dstImageLayout) &&
        source->type == destination->type && source->usage == destination->usage &&
        source->format == destination->format &&
        source->extent.width == destination->extent.width &&
        source->extent.height == destination->extent.height;
    for (uint32_t i = 0; valid && i < info->regionCount; ++i) {
        const auto &region = info->pRegions[i];
        valid = region.sType == VK_STRUCTURE_TYPE_IMAGE_COPY_2 &&
            skip_create_info_chain(region.pNext) &&
            host_copy_rectangle(source, region.srcSubresource, region.srcOffset,
                region.extent, whole) &&
            host_copy_rectangle(destination, region.dstSubresource, region.dstOffset,
                region.extent, whole);
    }
    for (uint32_t i = 0; valid && i < info->regionCount; ++i) {
        const auto &region = info->pRegions[i];
        const uint64_t texel = linear_texel_bytes(source->format);
        copy_texel_rows(host_copy_texels(destination) +
                static_cast<uint64_t>(region.dstOffset.y) * destination->row_pitch +
                texel * region.dstOffset.x,
            destination->row_pitch,
            host_copy_texels(source) +
                static_cast<uint64_t>(region.srcOffset.y) * source->row_pitch +
                texel * region.srcOffset.x,
            source->row_pitch, texel * region.extent.width, region.extent.height);
    }
    ReleaseSRWLockShared(&device->sync_lock);
    return valid ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
}

// The layout a transition list has left an image in before entry `index`.
static VkImageLayout host_transition_current_layout(
    const VkHostImageLayoutTransitionInfoEXT *transitions, uint32_t index)
{
    for (uint32_t i = index; i > 0; --i)
        if (transitions[i - 1].image == transitions[index].image)
            return transitions[i - 1].newLayout;
    return transitions[index].image->layout;
}

// Queue submissions track the same image->layout, so a host transition is what a
// later command buffer starts from. Nothing is changed unless all entries are
// accepted.
static VKAPI_ATTR VkResult VKAPI_CALL host_transition_image_layout(VkDevice device,
    uint32_t count, const VkHostImageLayoutTransitionInfoEXT *transitions)
{
    if (!device || !count || !transitions) return VK_ERROR_INITIALIZATION_FAILED;
    AcquireSRWLockExclusive(&device->sync_lock);
    bool valid = true;
    for (uint32_t i = 0; valid && i < count; ++i) {
        const auto &transition = transitions[i];
        VkImage image = transition.image;
        const VkImageSubresourceRange &range = transition.subresourceRange;
        valid = transition.sType == VK_STRUCTURE_TYPE_HOST_IMAGE_LAYOUT_TRANSITION_INFO_EXT &&
            skip_create_info_chain(transition.pNext) &&
            host_copy_image_usable(device, image) &&
            range.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT && !range.baseMipLevel &&
            (range.levelCount == 1 || range.levelCount == VK_REMAINING_MIP_LEVELS) &&
            !range.baseArrayLayer &&
            (range.layerCount == 1 || range.layerCount == VK_REMAINING_ARRAY_LAYERS) &&
            host_copy_layout(transition.newLayout) &&
            (transition.oldLayout == VK_IMAGE_LAYOUT_UNDEFINED ||
                transition.oldLayout == host_transition_current_layout(transitions, i));
        if (!valid) break;
        // The transfer layouts need the matching usage.
        for (const VkImageLayout layout : {transition.oldLayout, transition.newLayout})
            if ((layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL &&
                    !(image->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) ||
                (layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL &&
                    !(image->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)))
                valid = false;
    }
    for (uint32_t i = 0; valid && i < count; ++i)
        transitions[i].image->layout = transitions[i].newLayout;
    ReleaseSRWLockExclusive(&device->sync_lock);
    return valid ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
}

// vkGetImageSubresourceLayout2EXT works for every linear image of the device,
// host-transfer or not, bound or not.
static VKAPI_ATTR void VKAPI_CALL host_get_image_subresource_layout2(VkDevice device,
    VkImage image, const VkImageSubresource2EXT *subresource, VkSubresourceLayout2EXT *out)
{
    if (!out) return;
    out->subresourceLayout = {};
    if (!subresource || !skip_create_info_chain(subresource->pNext)) return;
    get_image_subresource_layout(device, image, &subresource->imageSubresource,
        &out->subresourceLayout);
    // The output chain is walked with the same rule: unknown structures are left
    // as they are, and a loop ends the walk.
    walk_create_info_chain(out->pNext, [out](const VkBaseInStructure &node) {
        if (node.sType == VK_STRUCTURE_TYPE_SUBRESOURCE_HOST_MEMCPY_SIZE_EXT)
            const_cast<VkSubresourceHostMemcpySizeEXT &>(
                reinterpret_cast<const VkSubresourceHostMemcpySizeEXT &>(node)).size =
                out->subresourceLayout.size;
        return VK_SUCCESS;
    });
}

// ---- dispatch ----------------------------------------------------------------
static PFN_vkVoidFunction host_image_copy_proc(const char *name)
{
    const osvgpu_transfer2_proc table[] = {
        {"vkCopyMemoryToImageEXT",
            reinterpret_cast<PFN_vkVoidFunction>(host_copy_memory_to_image)},
        {"vkCopyImageToMemoryEXT",
            reinterpret_cast<PFN_vkVoidFunction>(host_copy_image_to_memory)},
        {"vkCopyImageToImageEXT",
            reinterpret_cast<PFN_vkVoidFunction>(host_copy_image_to_image)},
        {"vkTransitionImageLayoutEXT",
            reinterpret_cast<PFN_vkVoidFunction>(host_transition_image_layout)},
        {"vkGetImageSubresourceLayout2EXT",
            reinterpret_cast<PFN_vkVoidFunction>(host_get_image_subresource_layout2)},
    };
    return find_transfer2_proc(table, sizeof(table) / sizeof(table[0]), name);
}

static PFN_vkVoidFunction osvgpu_host_image_copy_device_proc(VkDevice device, const char *name)
{
    return device->host_image_copy_enabled ? host_image_copy_proc(name) : nullptr;
}

static PFN_vkVoidFunction osvgpu_host_image_copy_instance_proc(VkInstance instance,
    const char *name)
{
    const auto command = host_image_copy_proc(name);
    // Offered by the same physical devices as VK_KHR_copy_commands2.
    return command && osvgpu_transfer2_instance_proc(instance, "vkCmdCopyBuffer2KHR")
        ? command : nullptr;
}
