// SPDX-License-Identifier: MIT
// Push descriptors on the shader paths. Included by osvgpu_vulkan_icd.cpp
// ahead of the push recorders.
//
// A push record keeps what vkCmdPushDescriptorSet leaves in the set: the
// bindings written by this call and those that earlier compatible pushes of the
// same bind point left in place. The graphics and compute planners read that
// snapshot the way they read a bound descriptor set. It lives behind the
// record's saved payload bytes, in the same allocation.

// The device extension is offered where a shader path consumes descriptors:
// graphics uniform buffers or the compute storage buffer.
static bool physical_push_descriptor_supported(VkPhysicalDevice physical)
{
    return physical_shader_queue_flags(physical, false, false, false, true) != 0;
}

// Calls with sync_lock held. A binding's descriptor type may be unsupported by
// the payload table; the recorder has already refused such writes.
static bool push_set_extent(const osvgpu_pipeline_set_layout &layout,
    uint64_t (&counts)[osvgpu_descriptor_type_count], uint64_t &total)
{
    total = 0;
    std::memset(counts, 0, sizeof(counts));
    for (uint32_t i = 0; i < layout.binding_count; ++i) {
        size_t type = 0;
        if (!descriptor_type_index(layout.bindings[i].descriptorType, type) ||
            layout.bindings[i].descriptorCount > osvgpu_max_push_descriptors - total)
            return false;
        counts[type] += layout.bindings[i].descriptorCount;
        total += layout.bindings[i].descriptorCount;
    }
    return true;
}

// `binding_units` is descriptor_binding_storage_units() of the set's bindings:
// the records and their immutable sampler handles.
static size_t push_set_bytes(size_t binding_units, uint64_t descriptors)
{
    static_assert(alignof(VkDescriptorSet_T) <= alignof(osvgpu_descriptor_payload) &&
        sizeof(VkDescriptorSet_T) % alignof(osvgpu_descriptor_payload) == 0 &&
        alignof(VkDescriptorSetLayoutBinding) <= alignof(osvgpu_descriptor_payload),
        "the snapshot parts follow one another");
    return sizeof(VkDescriptorSet_T) +
        static_cast<size_t>(descriptors) * sizeof(osvgpu_descriptor_payload) +
        binding_units * sizeof(VkDescriptorSetLayoutBinding);
}

// The push state that set `index` of this bind point has before the next
// record, or null when a bind or an executed secondary disturbed it.
static const VkDescriptorSet_T *previous_push_set(VkCommandBuffer buffer,
    VkPipelineBindPoint bind_point, uint32_t index)
{
    const VkDescriptorSet_T *previous = nullptr;
    for (const VkRecordedCommand *item = buffer->commands; item; item = item->next) {
        if (item->type == osvgpu_recorded_command_type::execute) {
            previous = nullptr;
            continue;
        }
        if (item->bind_point != bind_point) continue;
        if (item->type == osvgpu_recorded_command_type::bind_descriptor_sets &&
            index >= item->first_set &&
            index - item->first_set < item->descriptor_set_count)
            previous = nullptr;
        if (item->type == osvgpu_recorded_command_type::push_descriptor_set &&
            item->descriptor_set == index)
            previous = item->push_set;
    }
    return previous;
}

static bool push_set_matches_layout(const VkDescriptorSet_T &set,
    const osvgpu_pipeline_set_layout &layout)
{
    if (set.layout_flags != layout.flags || set.binding_count != layout.binding_count)
        return false;
    for (uint32_t i = 0; i < set.binding_count; ++i) {
        const auto &a = set.bindings[i];
        const auto &b = layout.bindings[i];
        if (a.binding != b.binding || a.descriptorType != b.descriptorType ||
            a.descriptorCount != b.descriptorCount || a.stageFlags != b.stageFlags ||
            !same_immutable_samplers(a, b))
            return false;
    }
    return true;
}

// Fills the snapshot at `storage` (push_set_bytes long) from the state before
// this record and the record's own writes. `previous` is null or matches
// `layout` (push_set_matches_layout). The caller holds sync_lock. Buffer
// descriptors carry the generation of the buffer they name now, so that a
// destroyed or reused handle is refused at submission. The snapshot owns its
// copy of the layout's immutable sampler handles: later records compare them
// after the layout may be gone.
static VkDescriptorSet_T *fill_push_set(VkDevice device, void *storage,
    const osvgpu_pipeline_set_layout &layout,
    const uint64_t (&counts)[osvgpu_descriptor_type_count], uint64_t descriptors,
    const VkDescriptorSet_T *previous, const VkWriteDescriptorSet *writes,
    uint32_t write_count)
{
    auto *bytes = static_cast<uint8_t *>(storage);
    auto *set = new (bytes) VkDescriptorSet_T{};
    set->owner = device;
    set->layout_flags = layout.flags;
    set->binding_count = layout.binding_count;
    set->payload_count = static_cast<size_t>(descriptors);
    set->payloads = reinterpret_cast<osvgpu_descriptor_payload *>(
        bytes + sizeof(VkDescriptorSet_T));
    set->bindings = reinterpret_cast<VkDescriptorSetLayoutBinding *>(
        set->payloads + set->payload_count);
    std::memcpy(set->descriptor_counts, counts, sizeof(counts));
    copy_descriptor_bindings(set->bindings, layout.bindings, set->binding_count);
    if (previous)
        std::memcpy(set->payloads, previous->payloads,
            set->payload_count * sizeof(*set->payloads));
    else
        std::memset(set->payloads, 0, set->payload_count * sizeof(*set->payloads));
    for (uint32_t i = 0; i < write_count; ++i) {
        const auto &write = writes[i];
        size_t element_size = 0;
        if (!descriptor_payload_type(write.descriptorType, element_size)) continue;
        const bool image_type = write.pImageInfo &&
            (write.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER ||
             write.descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ||
             write.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ||
             write.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE ||
             write.descriptorType == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT);
        const bool texel_type =
            write.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER ||
            write.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
        const auto *source = reinterpret_cast<const uint8_t *>(
            image_type ? static_cast<const void *>(write.pImageInfo)
            : texel_type ? static_cast<const void *>(write.pTexelBufferView)
                : static_cast<const void *>(write.pBufferInfo));
        for (uint32_t n = 0; source && n < write.descriptorCount; ++n) {
            uint32_t binding = 0, element = 0;
            uint64_t index = 0;
            if (!descriptor_range_binding(set->bindings, set->binding_count,
                    write.dstBinding, write.dstArrayElement, n, write.descriptorType,
                    binding, element) ||
                !descriptor_payload_index(set, binding, element, index))
                continue;
            auto &payload = set->payloads[index];
            std::memset(&payload, 0, sizeof(payload));
            std::memcpy(&payload, source + element_size * n, element_size);
            if (write.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE ||
                write.descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) {
                if (const VkImageView view =
                        find_live_image_view(device, payload.image.imageView))
                    payload.buffer_generation = view->serial;
                continue;
            }
            if (write.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER) {
                if (const VkBufferView view =
                        find_live_buffer_view(device, payload.texel_buffer_view))
                    payload.buffer_generation = view->serial;
                continue;
            }
            if (write.descriptorType != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER &&
                write.descriptorType != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
                continue;
            for (auto *item = device->owned_buffers; item; item = item->next)
                if (item == payload.buffer.buffer) {
                    if (item->live && !item->destroy_requested && !item->destroying)
                        payload.buffer_generation = item->generation;
                    break;
                }
        }
    }
    return set;
}

// The descriptors a draw or dispatch reads from set 0: a bound set, or the push
// snapshot. The caller holds sync_lock. Null if the record cannot supply them.
// `pushed` tells which kind it is, which must match the pipeline's set layout.
static VkDescriptorSet_T *recorded_set_zero(VkDevice device,
    const VkRecordedCommand &record, bool &pushed)
{
    pushed = record.type == osvgpu_recorded_command_type::push_descriptor_set;
    if (pushed)
        return !record.descriptor_set && push_descriptor_dependencies_live(device, record)
            ? record.push_set : nullptr;
    if (record.type != osvgpu_recorded_command_type::bind_descriptor_sets ||
        record.first_set || record.descriptor_set_count != 1 ||
        record.dynamic_offset_count || !descriptor_dependencies_live(device, record))
        return nullptr;
    auto *set = find_device_descriptor_set(device, record.descriptor_sets[0]);
    return set && set->generation == record.descriptor_set_generations[0] &&
        !set->layout_flags ? set : nullptr;
}

#ifdef OSVGPU_WDDM_FIXTURE
// What the snapshot of the `index`-th push record holds for a buffer binding. A
// descriptor that nothing wrote has generation 0.
extern "C" bool osvgpu_vulkan_fixture_pushed_buffer(VkCommandBuffer buffer,
    uint32_t index, uint32_t binding, VkDescriptorBufferInfo *info,
    uint64_t *generation)
{
    for (const VkRecordedCommand *item = buffer->commands; item; item = item->next) {
        if (item->type != osvgpu_recorded_command_type::push_descriptor_set ||
            index--) continue;
        uint64_t at = 0;
        if (!item->push_set ||
            !descriptor_payload_index(item->push_set, binding, 0, at)) return false;
        *info = item->push_set->payloads[at].buffer;
        *generation = item->push_set->payloads[at].buffer_generation;
        return true;
    }
    return false;
}
#endif

#ifndef OSVGPU_RECORDING_FIXTURE
// The recording fixture resolves these through its profile table instead.
static VKAPI_ATTR void VKAPI_CALL cmd_push_descriptor_set(VkCommandBuffer,
    VkPipelineBindPoint, VkPipelineLayout, uint32_t, uint32_t,
    const VkWriteDescriptorSet *);
static VKAPI_ATTR void VKAPI_CALL cmd_push_descriptor_set_with_template(
    VkCommandBuffer, VkDescriptorUpdateTemplate, VkPipelineLayout, uint32_t,
    const void *);

// VK_KHR_push_descriptor commands on a device that enabled the extension. The
// template push also needs descriptor update templates.
static PFN_vkVoidFunction push_descriptor_command(const char *name, bool templates)
{
    if (!std::strcmp(name, "vkCmdPushDescriptorSetKHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_push_descriptor_set);
    if (templates && !std::strcmp(name, "vkCmdPushDescriptorSetWithTemplateKHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_push_descriptor_set_with_template);
    return nullptr;
}
#endif
