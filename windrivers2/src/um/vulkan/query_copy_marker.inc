// SPDX-License-Identifier: MIT
// vkCmdCopyQueryPoolResults and vkCmdWriteBufferMarkerAMD. Included by
// osvgpu_vulkan_icd.cpp after vulkan/events_queries.inc.
//
// Both write a few bytes into a buffer, and both are written by the CPU while
// the queue executes: no GPU packet is built for them. A query result of this
// driver exists only on the CPU, and a 4-byte GPU copy needs a miniport that no
// released driver has.
//
// Why the order is right with this driver's submission model:
//   1. One queue per device, and at most one submission in flight: the next one
//      waits for it. A submission with one of these commands executes every
//      batch and command buffer on the calling thread in submission order, and
//      vkQueueSubmit returns only after the last command
//      (execute_command_stream; the queue worker of vulkan/queue_worker.inc
//      takes compute and synchronization commands only).
//   2. Every command that gives the GPU work (copy, draw, dispatch) queues one
//      packet and then waits for the CPU event that the GPU signals after it
//      (osvgpu_submit_wddm_packet). So when the thread reaches one of these two
//      commands, every earlier command of the queue has finished, and its GPU
//      writes are visible to the CPU. If that wait fails, execution stops and
//      nothing later is written.
//   3. A later packet is submitted by the same thread after this write, behind
//      a full memory barrier, so the GPU reads what was written here.
//   4. The CPU and the GPU see the same pages: a buffer's allocation is created
//      over the system memory that vkMapMemory returns, and the only memory type
//      is HOST_COHERENT. Application writes through a mapping already rely on
//      this.
// This stays true only while every GPU packet is waited for before the next
// command runs. A queue that submits several packets without waiting must give
// these two commands a GPU packet, or wait for the queue before them.
//
// Locking: execution holds sync_lock, which guards the buffer list, the query
// pools and their slots.

// A buffer named by a recorded command. The generation tells a buffer from a
// later one that reuses the address of a destroyed one. Caller holds sync_lock.
static VkBuffer recorded_write_target(VkDevice device, VkBuffer handle,
    uint64_t generation)
{
    for (VkBuffer item = device->owned_buffers; item; item = item->next)
        if (item == handle)
            return item->generation == generation && item->live &&
                !item->destroy_requested && !item->destroying && item->memory &&
                !item->memory->freed && item->memory->backing && item->allocation &&
                (item->usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT) ? item : nullptr;
    return nullptr;
}

// A destination the application may name while recording: its own live, bound
// transfer destination. Returns its generation and size.
static bool write_target_for_recording(VkDevice device, VkBuffer handle,
    uint64_t &generation, VkDeviceSize &size)
{
    if (!handle) return false;
    bool valid = false;
    AcquireSRWLockShared(&device->sync_lock);
    for (VkBuffer item = device->owned_buffers; item; item = item->next)
        if (item == handle) {
            generation = item->generation;
            size = item->size;
            valid = recorded_write_target(device, handle, generation) != nullptr;
            break;
        }
    ReleaseSRWLockShared(&device->sync_lock);
    return valid;
}

static bool host_write_command(const VkRecordedCommand &command)
{
    return command.type == osvgpu_recorded_command_type::copy_query_results ||
        command.type == osvgpu_recorded_command_type::buffer_marker;
}

// Query pools exist on a graphics-capable device only, so only there is there
// anything to copy from. The command is core 1.0 and resolves on every device.
static VKAPI_ATTR void VKAPI_CALL cmd_copy_query_pool_results(
    VkCommandBuffer buffer, VkQueryPool pool, uint32_t first, uint32_t count,
    VkBuffer destination, VkDeviceSize destination_offset, VkDeviceSize stride,
    VkQueryResultFlags flags)
{
    uint64_t pool_id = 0, generation = 0;
    VkQueryType type{};
    VkDeviceSize size = 0;
    // Outside render passes only. A query that is active here must not be
    // among the copied ones.
    if (!command_buffer_recording(buffer) || !graphics_enabled(buffer->owner) ||
        buffer->graphics_target || (flags & ~osvgpu_query_result_flags) ||
        !owned_query_range(buffer->owner, pool, first, count, pool_id, type) ||
        (type == VK_QUERY_TYPE_TIMESTAMP && (flags & VK_QUERY_RESULT_PARTIAL_BIT)) ||
        (buffer->query_pool == pool && buffer->query_index >= first &&
            buffer->query_index - first < count) ||
        !write_target_for_recording(buffer->owner, destination, generation, size) ||
        destination_offset >= size ||
        !query_result_layout_valid(destination_offset, size - destination_offset,
            count, stride, flags)) {
        reject_recording(buffer);
        return;
    }
    auto *command = record_query_command(buffer,
        osvgpu_recorded_command_type::copy_query_results, pool, pool_id, first, count);
    if (!command) return;
    command->destination = destination;
    command->write_generation = generation;
    command->offset = destination_offset;
    command->query_stride = stride;
    command->query_flags = flags;
}

// The pipeline stages a queue of this device can name.
static VkPipelineStageFlags buffer_marker_stages(VkDevice device)
{
    VkPipelineStageFlags stages = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT |
        VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT |
        VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    if (graphics_enabled(device)) stages |= osvgpu_graphics_queue_stages;
    if (compute_enabled(device))
        stages |= VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT |
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    return stages;
}

// VK_AMD_buffer_marker. Valid inside and outside render passes, on every queue.
// The marker is written once all earlier commands are complete, which is at or
// after any pipeline stage the application can name. It is a transfer write.
static VKAPI_ATTR void VKAPI_CALL cmd_write_buffer_marker(VkCommandBuffer buffer,
    VkPipelineStageFlagBits stage, VkBuffer destination,
    VkDeviceSize destination_offset, uint32_t marker)
{
    uint64_t generation = 0;
    VkDeviceSize size = 0;
    const uint32_t bits = static_cast<uint32_t>(stage);
    if (!command_buffer_recording(buffer) || !buffer->owner->buffer_marker_enabled ||
        !bits || (bits & (bits - 1u)) ||
        (bits & ~buffer_marker_stages(buffer->owner)) ||
        !write_target_for_recording(buffer->owner, destination, generation, size) ||
        (destination_offset & 3u) || size < sizeof(marker) ||
        destination_offset > size - sizeof(marker)) {
        reject_recording(buffer);
        return;
    }
    auto *command = allocate_recorded_command(buffer,
        osvgpu_recorded_command_type::buffer_marker);
    if (!command) return;
    command->destination = destination;
    command->write_generation = generation;
    command->offset = destination_offset;
    command->fill_value = marker;
}

// Submit-time check, before any work runs. Caller holds sync_lock.
static VkResult validate_host_write_command(VkDevice device,
    osvgpu_submission &submission, const VkRecordedCommand &command)
{
    VkBuffer destination = recorded_write_target(device, command.destination,
        command.write_generation);
    if (!destination) return VK_ERROR_INITIALIZATION_FAILED;
    if (command.type == osvgpu_recorded_command_type::copy_query_results &&
        !recorded_query_pool(device, command))
        return VK_ERROR_INITIALIZATION_FAILED;
    return pin_submission_buffer(submission, destination);
}

static NTSTATUS execute_host_write_command(VkDevice device,
    const VkRecordedCommand &command)
{
    // Earlier GPU writes are complete (see the top of this file); this orders
    // the CPU's accesses after the wait that proved it.
    MemoryBarrier();
    NTSTATUS status = STATUS_SUCCESS;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkBuffer destination = nullptr;
    for (VkBuffer item = device->owned_buffers; item; item = item->next)
        if (item == command.destination &&
            item->generation == command.write_generation) destination = item;
    // The submission pins the buffer, so a destroy during it is only recorded.
    if (!destination || !destination->memory || !destination->memory->backing) {
        status = STATUS_INVALID_HANDLE;
    } else {
        uint8_t *bytes = static_cast<uint8_t *>(destination->memory->backing) +
            destination->memory_offset + command.offset;
        if (command.type == osvgpu_recorded_command_type::buffer_marker) {
            std::memcpy(bytes, &command.fill_value, sizeof(command.fill_value));
        } else if (VkQueryPool pool = recorded_query_pool(device, command)) {
            const osvgpu_query_slot *slots = pool->slots + command.query_first;
            // Only a command of this queue makes a query available, and none
            // can run before this one is done. A wait for a query that is not
            // available now would never end: the specification lets that lose
            // the device.
            if ((command.query_flags & VK_QUERY_RESULT_WAIT_BIT) &&
                !query_slots_available(slots, command.query_count))
                status = STATUS_UNSUCCESSFUL;
            else
                write_query_results(slots, command.query_count, bytes,
                    command.query_stride, command.query_flags);
        } else {
            status = STATUS_INVALID_HANDLE;
        }
    }
    ReleaseSRWLockExclusive(&device->sync_lock);
    MemoryBarrier(); // before a later packet is submitted
    return status;
}

// A null device is an instance-level lookup: every physical device offers the
// buffer marker extension.
static PFN_vkVoidFunction host_write_proc_addr(VkDevice device, const char *name)
{
    if (!std::strcmp(name, "vkCmdCopyQueryPoolResults"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_copy_query_pool_results);
    if ((!device || device->buffer_marker_enabled) &&
        !std::strcmp(name, "vkCmdWriteBufferMarkerAMD"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_write_buffer_marker);
    return nullptr;
}
