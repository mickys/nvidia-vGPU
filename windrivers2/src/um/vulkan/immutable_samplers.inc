// SPDX-License-Identifier: MIT
// Immutable samplers of descriptor set layout bindings. Included by
// osvgpu_vulkan_icd.cpp.
//
// A retained binding has a non-null pImmutableSamplers only if the binding
// really has immutable samplers; the pointer is then an owned copy of
// descriptorCount handles. The binding records and those handles share one
// allocation, so each copy of a layout (set layout, pipeline layout, descriptor
// set) outlives the object it was copied from and is released by one free.

// Descriptors beyond maxPerSetDescriptors are supported at the driver's
// discretion. This keeps the storage size arithmetic far from overflow.
static constexpr uint32_t osvgpu_max_layout_immutable_samplers = 4096;

// VUID-VkDescriptorSetLayoutBinding-descriptorType-00282: the member is read
// only for the two sampler types with a nonzero count, and ignored otherwise.
static bool binding_has_immutable_samplers(const VkDescriptorSetLayoutBinding &binding)
{
    return (binding.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER ||
            binding.descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) &&
        binding.descriptorCount && binding.pImmutableSamplers;
}

// Allocation size in binding records: the records, then the handles.
static size_t descriptor_binding_storage_units(
    const VkDescriptorSetLayoutBinding *bindings, uint32_t count)
{
    size_t samplers = 0;
    for (uint32_t i = 0; i < count; ++i)
        if (binding_has_immutable_samplers(bindings[i]))
            samplers += bindings[i].descriptorCount;
    return count + (samplers * sizeof(VkSampler) +
        sizeof(VkDescriptorSetLayoutBinding) - 1) / sizeof(VkDescriptorSetLayoutBinding);
}

// storage holds descriptor_binding_storage_units(source, count) records.
static void copy_descriptor_bindings(VkDescriptorSetLayoutBinding *storage,
    const VkDescriptorSetLayoutBinding *source, uint32_t count)
{
    static_assert(alignof(VkDescriptorSetLayoutBinding) >= alignof(VkSampler),
        "the sampler handles follow the binding records");
    auto *samplers = reinterpret_cast<VkSampler *>(storage + count);
    for (uint32_t i = 0; i < count; ++i) {
        storage[i] = source[i];
        storage[i].pImmutableSamplers = nullptr;
        if (!binding_has_immutable_samplers(source[i])) continue;
        std::memcpy(samplers, source[i].pImmutableSamplers,
            source[i].descriptorCount * sizeof(VkSampler));
        storage[i].pImmutableSamplers = samplers;
        samplers += source[i].descriptorCount;
    }
}

// For two retained bindings of equal descriptorCount.
static bool same_immutable_samplers(const VkDescriptorSetLayoutBinding &first,
    const VkDescriptorSetLayoutBinding &second)
{
    if (!first.pImmutableSamplers || !second.pImmutableSamplers)
        return !first.pImmutableSamplers == !second.pImmutableSamplers;
    return !std::memcmp(first.pImmutableSamplers, second.pImmutableSamplers,
        first.descriptorCount * sizeof(VkSampler));
}

// The caller holds device->sync_lock.
static bool sampler_is_live(VkDevice device, VkSampler sampler)
{
    for (VkSampler item = device->samplers; item; item = item->next)
        if (item == sampler) return true;
    return false;
}

// True if every immutable sampler the layout names is a sampler of this device.
static bool immutable_samplers_valid(VkDevice device,
    const VkDescriptorSetLayoutCreateInfo &info)
{
    uint64_t total = 0;
    bool valid = true;
    for (uint32_t i = 0; valid && i < info.bindingCount; ++i) {
        const auto &binding = info.pBindings[i];
        if (!binding_has_immutable_samplers(binding)) continue;
        total += binding.descriptorCount;
        if (!device || total > osvgpu_max_layout_immutable_samplers) return false;
        AcquireSRWLockShared(&device->sync_lock);
        for (uint32_t j = 0; valid && j < binding.descriptorCount; ++j)
            valid = sampler_is_live(device, binding.pImmutableSamplers[j]);
        ReleaseSRWLockShared(&device->sync_lock);
    }
    return valid;
}
