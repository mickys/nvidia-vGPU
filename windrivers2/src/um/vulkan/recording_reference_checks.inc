// SPDX-License-Identifier: MIT
// Valid usage of what a descriptor write may reference. The recording fixture
// enforces it, in set writes (templates included) and in pushes, so that a test
// cannot pass with a resource the command forbids. The production driver does
// not check it. Included by osvgpu_vulkan_icd.cpp in recording fixture builds.

// The offset alignment the fixture reports for uniform and storage buffers.
static constexpr VkDeviceSize osvgpu_fixture_descriptor_offset_alignment = 4;

// The caller holds device->sync_lock.
static bool fixture_buffer_descriptor_valid(VkDevice device, VkDescriptorType type,
    const VkDescriptorBufferInfo &info)
{
    VkBuffer buffer = VK_NULL_HANDLE;
    for (VkBuffer item = device->owned_buffers; item && !buffer; item = item->next)
        if (item == info.buffer && item->live && !item->destroy_requested) buffer = item;
    // VUID-VkWriteDescriptorSet-descriptorType-00329: bound to memory.
    if (!buffer || !buffer->memory || buffer->memory->freed) return false;
    const bool uniform = type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
        type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    // 00330 and 00331
    if (!(buffer->usage & (uniform ? VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT
            : VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)))
        return false;
    // VkDescriptorBufferInfo-offset-00340 and the offset alignments 00327, 00328.
    // The range limits 00332 and 00333 exceed every buffer a test creates.
    if (info.offset >= buffer->size ||
        info.offset % osvgpu_fixture_descriptor_offset_alignment)
        return false;
    // VkDescriptorBufferInfo-range-00341 and 00342
    return info.range == VK_WHOLE_SIZE ||
        (info.range && info.range <= buffer->size - info.offset);
}

// The caller holds device->sync_lock. info.sampler is read only where the
// binding has no immutable sampler.
static bool fixture_image_descriptor_valid(VkDevice device, VkDescriptorType type,
    const VkDescriptorImageInfo &info, bool immutable)
{
    // VUID-VkWriteDescriptorSet-descriptorType-00325
    if (type != VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE && !immutable &&
        !sampler_is_live(device, info.sampler))
        return false;
    if (type == VK_DESCRIPTOR_TYPE_SAMPLER) return true;
    const VkImageView view = find_live_image_view(device, info.imageView);
    // 00337
    if (!view || !(view->image->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) return false;
    // 04149 and 04150, for the colour views that exist here.
    return info.imageLayout == VK_IMAGE_LAYOUT_GENERAL ||
        info.imageLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL ||
        info.imageLayout == VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL;
}

// payload is one element of the array the descriptor type selects. Storage
// image, input attachment and texel buffer descriptors are not checked: no test
// writes one.
static bool fixture_descriptor_reference_valid(VkDevice device, VkDescriptorType type,
    const void *payload, bool immutable)
{
    switch (type) {
    case VK_DESCRIPTOR_TYPE_SAMPLER:
    case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
    case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE: {
        VkDescriptorImageInfo info;
        std::memcpy(&info, payload, sizeof(info));
        return fixture_image_descriptor_valid(device, type, info, immutable);
    }
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC: {
        VkDescriptorBufferInfo info;
        std::memcpy(&info, payload, sizeof(info));
        return fixture_buffer_descriptor_valid(device, type, info);
    }
    default:
        return true;
    }
}
