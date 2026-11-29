// SPDX-License-Identifier: MIT
// Fragment textures and samplers on the SPIR-V graphics path: sampled linear
// images read through set 0, as bound or pushed descriptors. Included by
// osvgpu_vulkan_icd.cpp ahead of the graphics pipeline code.
//
// The supported shape: 2D, one mip level, one layer, one sample, linear tiling,
// R8_UNORM, R8G8B8A8_UNORM or B8G8R8A8_UNORM with the identity swizzle, up to
// OSVGPU_SPIRV_TEXTURE_MAX_DIMENSION. Such an image created with sampled usage
// on a device with this path has its row pitch aligned to 32 bytes, which the
// texture header needs. Samplers: nearest or linear filters, repeat, mirrored
// repeat, clamp to edge or clamp to a float border color, LOD clamp and bias.
// Compare and unnormalized coordinates are refused at submission.
// A shader can use all 16 samplers and 16 sampled images the device reports
// per stage; they are fragment-stage bindings of one descriptor each.

static bool physical_sampled_supported(VkPhysicalDevice physical)
{
    return physical_shader_queue_flags(physical, false, false, true, true, true, true,
        false, false, nullptr, OSVGPU_UMD_FEATURE2_SPIRV_SAMPLED) & VK_QUEUE_GRAPHICS_BIT;
}

static bool sampled_enabled(VkDevice device)
{
    return graphics_enabled(device) && device->transfer->backend.spirv_sampled;
}

static bool sampled_descriptor_type(VkDescriptorType type)
{
    return type == VK_DESCRIPTOR_TYPE_SAMPLER ||
        type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ||
        type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
}

// The binding of a pipeline's set 0 with this number, or null.
static const VkDescriptorSetLayoutBinding *pipeline_set_binding(
    const VkDescriptorSetLayoutBinding *bindings, uint32_t count, uint32_t number)
{
    for (uint32_t i = 0; i < count; ++i)
        if (bindings[i].binding == number) return &bindings[i];
    return nullptr;
}

// Maps the compiler's fragment texture and sampler slots onto set 0 bindings.
// False if a slot has no binding of a type that can supply it, or the profile's
// limits are exceeded. A shader that samples nothing leaves both counts zero.
static bool map_sampled_slots(const osvgpu_spirv_graphics_sampled &compiled,
    const VkDescriptorSetLayoutBinding *bindings, uint32_t count,
    osvgpu_pipeline_sampled &out)
{
    out = {};
    const auto &vertex = compiled.resources.graphics.vertex;
    const auto &fragment = compiled.resources.graphics.fragment;
    for (uint32_t word = 0; word < 4; ++word)
        if (vertex.srv_mask[word]) return false;
    if (vertex.sampler_mask) return false;
    for (uint32_t slot = 0; slot < OSVGPU_SPIRV_IMAGE_SLOTS; ++slot) {
        if (!(fragment.srv_mask[slot / 32] & (1u << (slot % 32)))) continue;
        const auto &used = compiled.fragment.images[slot];
        const auto *binding = pipeline_set_binding(bindings, count, used.binding);
        if (used.set || !binding || !(binding->stageFlags & VK_SHADER_STAGE_FRAGMENT_BIT) ||
            (binding->descriptorType != VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE &&
             binding->descriptorType != VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) ||
            out.texture_count == OSVGPU_SPIRV_SAMPLED_TEXTURES)
            return false;
        out.textures[out.texture_count++] = {slot, used.binding};
    }
    for (uint32_t slot = 0; slot < OSVGPU_SPIRV_SAMPLER_SLOTS; ++slot) {
        if (!(fragment.sampler_mask & (1u << slot))) continue;
        const auto &used = compiled.fragment.samplers[slot];
        const auto *binding = pipeline_set_binding(bindings, count, used.binding);
        if (used.set || !binding || !(binding->stageFlags & VK_SHADER_STAGE_FRAGMENT_BIT) ||
            (binding->descriptorType != VK_DESCRIPTOR_TYPE_SAMPLER &&
             binding->descriptorType != VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) ||
            out.sampler_count == OSVGPU_SPIRV_SAMPLED_SAMPLERS)
            return false;
        out.samplers[out.sampler_count++] = {slot, used.binding};
    }
    return !out.texture_count == !out.sampler_count;
}

// The texture header sampler state of a Vulkan sampler, or false for state the
// path does not have.
static bool sampled_sampler_state(const VkSamplerCreateInfo &info,
    osvgpu_spirv_sampler_binding &out)
{
    if (info.compareEnable || info.unnormalizedCoordinates || info.anisotropyEnable)
        return false;
    bool border = false;
    const auto address = [&border](VkSamplerAddressMode mode) -> uint32_t {
        switch (mode) {
        case VK_SAMPLER_ADDRESS_MODE_REPEAT: return OSVGPU_SPIRV_ADDRESS_WRAP;
        case VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT: return OSVGPU_SPIRV_ADDRESS_MIRROR;
        case VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE: return OSVGPU_SPIRV_ADDRESS_CLAMP_EDGE;
        case VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER:
            border = true;
            return OSVGPU_SPIRV_ADDRESS_BORDER;
        default: return 0;
        }
    };
    out = {};
    out.min_linear = info.minFilter == VK_FILTER_LINEAR;
    out.mag_linear = info.magFilter == VK_FILTER_LINEAR;
    out.address_u = address(info.addressModeU);
    out.address_v = address(info.addressModeV);
    out.address_w = address(info.addressModeW);
    if (!out.address_u || !out.address_v || !out.address_w) return false;
    if (border) {
        // The integer colors do not apply to these UNORM formats.
        if (info.borderColor == VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK)
            out.border_color = OSVGPU_SPIRV_BORDER_TRANSPARENT_BLACK;
        else if (info.borderColor == VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK)
            out.border_color = OSVGPU_SPIRV_BORDER_OPAQUE_BLACK;
        else if (info.borderColor == VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE)
            out.border_color = OSVGPU_SPIRV_BORDER_OPAQUE_WHITE;
        else return false;
    }
    // Fixed point in 1/256 units, saturating at the header's ranges.
    const auto fixed = [](float value, float low, float high) {
        const float scaled = std::floor((value < low ? low : value > high ? high : value) *
            256.0f + 0.5f);
        return static_cast<int32_t>(scaled);
    };
    out.min_lod = static_cast<uint32_t>(fixed(info.minLod, 0.0f, 4095.0f / 256.0f));
    out.max_lod = static_cast<uint32_t>(fixed(info.maxLod, 0.0f, 4095.0f / 256.0f));
    out.lod_bias = fixed(info.mipLodBias, -16.0f, 4095.0f / 256.0f);
    return true;
}

static uint32_t sampled_dxgi_format(VkFormat format)
{
    return format == VK_FORMAT_R8_UNORM ? OSVGPU_SPIRV_FORMAT_R8_UNORM :
        format == VK_FORMAT_R8G8B8A8_UNORM ? OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM :
        format == VK_FORMAT_B8G8R8A8_UNORM ? OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM : 0u;
}

static VkResult pin_submission_buffer(osvgpu_submission &, VkBuffer);
static VkResult pin_submission_image(osvgpu_submission &, VkImage);
static osvgpu_submission_layout *submission_layout(osvgpu_submission &, VkImage);

// Where a texture's layout comes from. Linear images are read as pitch-linear
// texels of their buffer allocation. A source with its own image description
// (OSVGPU_SPIRV_TEXTURE_ALLOCATION, for optimal tiling) belongs here too.
static bool resolve_sampled_image(VkImage image, osvgpu_spirv_texture_binding &out)
{
    const uint32_t format = sampled_dxgi_format(image->format);
    if (!format || image->tiling != VK_IMAGE_TILING_LINEAR || image->graphics_id ||
        image->samples != VK_SAMPLE_COUNT_1_BIT ||
        !(image->usage & VK_IMAGE_USAGE_SAMPLED_BIT) || image->extent.depth != 1 ||
        !image->extent.width || !image->extent.height ||
        image->extent.width > OSVGPU_SPIRV_TEXTURE_MAX_DIMENSION ||
        image->extent.height > OSVGPU_SPIRV_TEXTURE_MAX_DIMENSION ||
        image->row_pitch % OSVGPU_SPIRV_TEXTURE_PITCH_ALIGNMENT ||
        image->row_pitch * image->extent.height > image->size)
        return false;
    out.source = OSVGPU_SPIRV_TEXTURE_LINEAR;
    out.format = format;
    out.width = image->extent.width;
    out.height = image->extent.height;
    out.pitch = static_cast<uint32_t>(image->row_pitch);
    return true;
}

// Reads the textures and samplers a draw's pipeline uses from `set` (set 0 as
// bound or pushed, already checked against the pipeline's layout). The caller
// holds sync_lock. Pins the images.
static VkResult resolve_graphics_textures(VkDevice device, osvgpu_submission &submission,
    VkImage target, const VkDescriptorSet_T &set, const osvgpu_pipeline_sampled &pipeline,
    osvgpu_submission_textures &out)
{
    out = {};
    const auto payload_of = [&set](uint32_t binding)
        -> const osvgpu_descriptor_payload * {
        uint64_t index = 0;
        return descriptor_payload_index(const_cast<VkDescriptorSet>(&set), binding, 0,
            index) && index < set.payload_count ? &set.payloads[index] : nullptr;
    };
    for (uint32_t i = 0; i < pipeline.texture_count; ++i) {
        const auto *payload = payload_of(pipeline.textures[i].binding);
        if (!payload || !payload->buffer_generation) return VK_ERROR_INITIALIZATION_FAILED;
        const VkImageView view = find_live_image_view(device, payload->image.imageView);
        if (!view || view->serial != payload->buffer_generation ||
            view->type != VK_IMAGE_VIEW_TYPE_2D)
            return VK_ERROR_INITIALIZATION_FAILED;
        VkImage image = view->image;
        if (!image || image->owner != device || !image->live || image->destroy_requested ||
            !image->memory || image->memory->freed || !image->storage ||
            !image->storage->allocation || view->format != image->format)
            return VK_ERROR_INITIALIZATION_FAILED;
        auto &binding = out.textures[i];
        if (!resolve_sampled_image(image, binding)) return VK_ERROR_INITIALIZATION_FAILED;
        binding.slot = pipeline.textures[i].slot;
        // Never the color target or memory it shares.
        if (image == target || (target && image->memory == target->memory &&
                image->storage->memory_offset <
                    target->storage->memory_offset + target->size &&
                target->storage->memory_offset <
                    image->storage->memory_offset + image->size))
            return VK_ERROR_INITIALIZATION_FAILED;
        const VkImageLayout layout = payload->image.imageLayout;
        const auto *planned = submission_layout(submission, image);
        if (!planned) return VK_ERROR_OUT_OF_HOST_MEMORY;
        if ((layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
                layout != VK_IMAGE_LAYOUT_GENERAL) || planned->layout != layout)
            return VK_ERROR_INITIALIZATION_FAILED;
        VkResult result = pin_submission_image(submission, image);
        if (result == VK_SUCCESS) result = pin_submission_buffer(submission, image->storage);
        if (result != VK_SUCCESS) return result;
        out.allocations[i] = image->storage->allocation;
    }
    for (uint32_t i = 0; i < pipeline.sampler_count; ++i) {
        const uint32_t number = pipeline.samplers[i].binding;
        const auto *definition = pipeline_set_binding(set.bindings, set.binding_count,
            number);
        if (!definition) return VK_ERROR_INITIALIZATION_FAILED;
        VkSampler sampler = VK_NULL_HANDLE;
        if (definition->pImmutableSamplers) {
            sampler = definition->pImmutableSamplers[0];
        } else {
            const auto *payload = payload_of(number);
            if (payload) sampler = payload->image.sampler;
        }
        if (!sampler || !sampler_is_live(device, sampler) ||
            !sampled_sampler_state(sampler->create_info, out.samplers[i]))
            return VK_ERROR_INITIALIZATION_FAILED;
        out.samplers[i].slot = pipeline.samplers[i].slot;
    }
    out.texture_count = pipeline.texture_count;
    out.sampler_count = pipeline.sampler_count;
    return VK_SUCCESS;
}
