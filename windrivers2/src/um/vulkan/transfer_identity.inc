// SPDX-License-Identifier: MIT
// Which objects a recorded transfer command named. Included by
// osvgpu_vulkan_icd.cpp before the first transfer recorder.
//
// Destroying a buffer or an image invalidates the command buffers that name it,
// but a later object can get the same address. Each transfer record also keeps
// the serial numbers of its objects, and queue submission refuses a record
// unless the device still has those same objects.

static void remember_transfer_objects(VkRecordedCommand *command)
{
    command->object_serials[0] = command->source ? command->source->generation : 0;
    command->object_serials[1] =
        command->destination ? command->destination->generation : 0;
    command->object_serials[2] = command->image ? command->image->serial : 0;
    command->object_serials[3] = command->image2 ? command->image2->serial : 0;
}

static bool is_transfer_record(osvgpu_recorded_command_type type)
{
    switch (type) {
    case osvgpu_recorded_command_type::copy:
    case osvgpu_recorded_command_type::buffer_to_image:
    case osvgpu_recorded_command_type::image_to_buffer:
    case osvgpu_recorded_command_type::image_copy:
    case osvgpu_recorded_command_type::image_blit:
    case osvgpu_recorded_command_type::clear_image:
    case osvgpu_recorded_command_type::update:
    case osvgpu_recorded_command_type::fill:
        return true;
    default:
        return false;
    }
}

// Called with sync_lock held. Only list members are dereferenced, so a handle
// whose object is gone is never read.
static bool device_has_buffer(VkDevice device, VkBuffer buffer, uint64_t serial)
{
    if (!buffer) return true;
    // The two buffers inside the device object are not on the list.
    for (const auto &item : device->buffers)
        if (&item == buffer) return item.generation == serial;
    for (VkBuffer item = device->owned_buffers; item; item = item->next)
        if (item == buffer) return item->generation == serial;
    return false;
}

static bool device_has_image(VkDevice device, VkImage image, uint64_t serial)
{
    if (!image) return true;
    for (VkImage item = device->images; item; item = item->next)
        if (item == image) return item->serial == serial;
    return false;
}

static bool transfer_objects_unchanged(VkDevice device, const VkRecordedCommand &command)
{
    return device_has_buffer(device, command.source, command.object_serials[0]) &&
        device_has_buffer(device, command.destination, command.object_serials[1]) &&
        device_has_image(device, command.image, command.object_serials[2]) &&
        device_has_image(device, command.image2, command.object_serials[3]);
}
