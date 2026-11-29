// SPDX-License-Identifier: MIT
#include "osvgpu/compute_tiles.h"

static VkResult pin_submission_buffer(osvgpu_submission &, VkBuffer);

// The limits and zero-grid rule of direct and indirect dispatch.
static bool compute_grid_within_limits(uint32_t x, uint32_t y, uint32_t z)
{
    constexpr uint32_t limit = pinned_compute_group_count_limit;
    return x <= limit && y <= limit && z <= limit;
}

static bool compute_grid_empty(uint32_t x, uint32_t y, uint32_t z)
{
    return !x || !y || !z;
}

// sync_lock protects descriptor payloads and the buffer registry. The submission
// keeps the resolved allocation pinned. The bind record retains the pipeline.
// Indirect store validation waits until execution knows the grid is nonempty.
static VkResult plan_compute_resources(VkDevice device, osvgpu_submission &submission,
    const VkRecordedCommand &command)
{
    const auto *bind = command.compute_descriptors;
    bool pushed = false;
    const auto set = bind ? recorded_set_zero(device, *bind, pushed) : nullptr;
    if (!set || !command.pipeline || !command.pipeline->graphics_storage[0] ||
        pushed != command.pipeline->push_descriptor_layout)
        return VK_ERROR_INITIALIZATION_FAILED;

    const auto layout = find_pipeline_layout(device, bind->pipeline_layout);
    if (layout->set_layout_count != 1 || layout->push_constant_range_count ||
        set->binding_count != 1 || set->payload_count != 1)
        return VK_ERROR_INITIALIZATION_FAILED;
    const auto &binding = set->bindings[0];
    if (binding.binding || binding.descriptorType != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ||
        binding.descriptorCount != 1 || binding.stageFlags != VK_SHADER_STAGE_COMPUTE_BIT)
        return VK_ERROR_INITIALIZATION_FAILED;

    const auto &payload = set->payloads[0];
    const auto &view = payload.buffer;
    VkBuffer storage = device->owned_buffers;
    while (storage && storage != view.buffer) storage = storage->next;
    if (!storage || !payload.buffer_generation ||
        storage->generation != payload.buffer_generation || !storage->live ||
        storage->destroy_requested || storage->destroying || !storage->memory ||
        storage->memory->freed || !storage->allocation ||
        !(storage->usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) || view.offset > storage->size)
        return VK_ERROR_INITIALIZATION_FAILED;

    const VkDeviceSize available = storage->size - view.offset;
    const VkDeviceSize range = view.range == VK_WHOLE_SIZE ? available : view.range;
    const bool grid = command.pipeline->compute_grid;
    const bool tiled = command.pipeline->compute_tiled;
    const uint32_t subgroup = tiled ?
        osvgpu_compute_subgroup_bytes(command.pipeline->program.code_bytes) : 0;
    if (tiled && !compute_tiles_enabled(device)) return VK_ERROR_INITIALIZATION_FAILED;
    const uint32_t logical[] = {command.dispatch_x, command.dispatch_y, command.dispatch_z};
    if (grid && !compute_grid_enabled(device))
        return VK_ERROR_INITIALIZATION_FAILED;
    const uint32_t storage_offset = grid ? 0 : command.pipeline->compute_storage_offset;
    const uint32_t store_end = command.deferred ? 0 :
        subgroup ? subgroup :
        tiled ? osvgpu_compute_tiled_dispatch_bytes(logical, command.dispatch_base) :
            osvgpu_wddm_compute_required_bytes(storage_offset, logical, grid);
    if ((!command.deferred && !store_end) ||
        view.offset % 4 || !range || range < store_end || range > available ||
        range > osvgpu_wddm_max_buffer_bytes)
        return VK_ERROR_INITIALIZATION_FAILED;

    // WDDM backing starts at the Vulkan memory binding offset, so the packet
    // addresses only the descriptor offset. Whole elements cover the store.
    const osvgpu_wddm_compute_prepare packet{
        OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION,
        static_cast<uint32_t>(tiled ? sizeof(osvgpu_wddm_compute_tile) : sizeof(osvgpu_wddm_compute_prepare)),
        tiled ? OSVGPU_WDDM_COMMAND_COMPUTE_TILE : OSVGPU_WDDM_COMMAND_COMPUTE_PREPARE,
        command.pipeline->program.code_bytes, command.pipeline->program.gprs,
        storage_offset, store_end, static_cast<uint32_t>(view.offset / 4),
        static_cast<uint32_t>(range / 4), OSVGPU_COMPUTE_DXGI_FORMAT_R32_UINT,
        {logical[0], logical[1], logical[2]}
    };
    if (!command.deferred && !tiled &&
        osvgpu_validate_wddm_compute_prepare_profile(&packet, sizeof(packet), grid) != OSVGPU_OK)
        return VK_ERROR_INITIALIZATION_FAILED;
    const VkResult pin = pin_submission_buffer(submission, storage);
    if (pin != VK_SUCCESS) return pin;
    auto *plan = static_cast<osvgpu_submission_dispatch *>(
        std::malloc(sizeof(osvgpu_submission_dispatch)));
    if (!plan) return VK_ERROR_OUT_OF_HOST_MEMORY;
    *plan = {submission.dispatches, &command, storage, packet};
    submission.dispatches = plan;
    return VK_SUCCESS;
}

static VkResult plan_compute_dispatch(VkDevice device, osvgpu_submission &submission,
    const VkRecordedCommand &command)
{
    // An indirect grid is known only at execution, so its resources are always
    // resolved and pinned here.
    if (!command.deferred) {
        if (!compute_grid_within_limits(command.dispatch_x, command.dispatch_y,
                command.dispatch_z))
            return VK_ERROR_INITIALIZATION_FAILED;
        if (compute_grid_empty(command.dispatch_x, command.dispatch_y, command.dispatch_z))
            return VK_SUCCESS;
    }
    return plan_compute_resources(device, submission, command);
}

/* The grid writes one contiguous span per Y/Z row. Preserve every gap
 * and all bytes outside the descriptor's written spans. */
static bool copy_compute_store(VkBuffer storage, const osvgpu_wddm_compute_prepare &packet,
    const void *read_mapping, const uint32_t *dispatch_base = nullptr)
{
    const VkDeviceSize base = VkDeviceSize{packet.first_element} * 4;
    const VkDeviceSize end = base + packet.storage_min_bytes;
    if (!read_mapping || end > storage->size || end > SIZE_MAX ||
        storage->memory_offset > SIZE_MAX - end)
        return false;
    auto *application = static_cast<uint8_t *>(storage->memory->backing) +
        static_cast<size_t>(storage->memory_offset + base);
    auto *wddm = static_cast<const uint8_t *>(read_mapping) + static_cast<size_t>(base);
    if (packet.operation == OSVGPU_WDDM_COMMAND_COMPUTE_TILE &&
        osvgpu_compute_subgroup_bytes(packet.code_bytes)) {
        std::memmove(application, wddm, packet.storage_min_bytes);
    } else if (packet.operation == OSVGPU_WDDM_COMMAND_COMPUTE_TILE) {
        const uint32_t zero[] = {0, 0, 0};
        const auto *origin = dispatch_base ? dispatch_base : zero;
        const size_t row_bytes = static_cast<size_t>(packet.group_count[0]) * 4;
        for (uint32_t z = 0; z < packet.group_count[2]; ++z) {
            for (uint32_t y = 0; y < packet.group_count[1]; ++y) {
                const uint64_t row = uint64_t{origin[1]} + y +
                    (uint64_t{origin[2]} + z) * packet.group_count[1];
                const size_t offset = static_cast<size_t>(
                    (origin[0] + row * packet.group_count[0]) * 4);
                std::memmove(application + offset, wddm + offset, row_bytes);
            }
        }
    } else if (packet.code_bytes == sizeof(osvgpu_compute_store_fixture)) {
        std::memmove(application + packet.storage_offset, wddm + packet.storage_offset, 4);
    } else {
        const size_t row_bytes = 4u * OSVGPU_COMPUTE_GRID_LOCAL_X * packet.group_count[0];
        for (uint32_t z = 0; z < packet.group_count[2]; ++z) {
            for (uint32_t y = 0; y < packet.group_count[1]; ++y) {
                const size_t offset = 4u * (8u * y + 32u * z);
                std::memmove(application + offset, wddm + offset, row_bytes);
            }
        }
    }
    return true;
}

#ifdef OSVGPU_WDDM_FIXTURE
struct osvgpu_compute_tile_fault {
    uint32_t calls, fail_at, cancel_at;
};
static thread_local osvgpu_compute_tile_fault *compute_tile_fault;
#endif

// Submits the planned job of a nonempty grid and returns its store to the host.
static NTSTATUS launch_compute_dispatch(VkDevice device, const osvgpu_submission &submission,
    const VkRecordedCommand &command, uint32_t x, uint32_t y, uint32_t z)
{
    auto *plan = submission.dispatches;
    while (plan && plan->command != &command) plan = plan->next;
    if (!plan) return STATUS_INVALID_PARAMETER;
    auto packet = plan->packet;
    packet.group_count[0] = x;
    packet.group_count[1] = y;
    packet.group_count[2] = z;
    const bool grid = command.pipeline->compute_grid;
    const bool tiled = packet.operation == OSVGPU_WDDM_COMMAND_COMPUTE_TILE;
    const uint32_t subgroup = tiled ? osvgpu_compute_subgroup_bytes(packet.code_bytes) : 0;
    if (subgroup && (x != 1 || y != 1 || z != 1 || command.dispatch_base[0] ||
        command.dispatch_base[1] || command.dispatch_base[2]))
        return STATUS_INVALID_PARAMETER;
    packet.storage_min_bytes = subgroup ? subgroup :
        tiled ? osvgpu_compute_tiled_dispatch_bytes(
        packet.group_count, command.dispatch_base) :
        osvgpu_wddm_compute_required_bytes(packet.storage_offset, packet.group_count, grid);
    if (!packet.storage_min_bytes || packet.storage_min_bytes > uint64_t{packet.element_count} * 4 ||
        (!tiled && osvgpu_validate_wddm_compute_prepare_profile(&packet, sizeof(packet), grid) != OSVGPU_OK))
        return STATUS_INVALID_PARAMETER;

    auto &backend = device->transfer->backend;
    auto storage = plan->storage;
    const auto &calls = transfer_calls();
    const D3DKMT_HANDLE allocations[] = {
        command.pipeline->graphics_storage[0]->allocation, storage->allocation
    };
    NTSTATUS status = STATUS_SUCCESS;
    if (plan->packet.operation == OSVGPU_WDDM_COMMAND_COMPUTE_TILE) {
        const uint32_t logical[] = {x, y, z};
        osvgpu_compute_tiles tiles;
        if (osvgpu_compute_tiles_init(&tiles, logical, OSVGPU_COMPUTE_TILE_GROUP_BUDGET) != OSVGPU_OK)
            return STATUS_INVALID_PARAMETER;
        osvgpu_compute_tile geometry;
        osvgpu_wddm_compute_tile tile{};
        tile.physical = packet;
        std::memcpy(tile.logical_count, logical, sizeof(logical));
        std::memcpy(tile.dispatch_base, command.dispatch_base, sizeof(tile.dispatch_base));
        while (osvgpu_compute_tiles_next(&tiles, &geometry)) {
            AcquireSRWLockShared(&device->sync_lock);
            const bool cancelled = device->lost || device->memory_tearing_down;
            ReleaseSRWLockShared(&device->sync_lock);
            if (cancelled) return STATUS_DEVICE_NOT_READY;
            std::memcpy(tile.physical.group_count, geometry.count, sizeof(geometry.count));
            std::memcpy(tile.base, geometry.base, sizeof(geometry.base));
#ifdef OSVGPU_WDDM_FIXTURE
            if (compute_tile_fault) {
                auto &fault = *compute_tile_fault;
                const uint32_t current = ++fault.calls;
                if (osvgpu_validate_wddm_compute_tile(&tile) != OSVGPU_OK ||
                    tile.base[0] != (current - 1) * OSVGPU_COMPUTE_TILE_GROUP_BUDGET)
                    return STATUS_INVALID_PARAMETER;
                status = current == fault.fail_at ? STATUS_IO_TIMEOUT : STATUS_SUCCESS;
                if (current == fault.cancel_at) {
                    AcquireSRWLockExclusive(&device->sync_lock);
                    device->memory_tearing_down = true;
                    ReleaseSRWLockExclusive(&device->sync_lock);
                }
            } else
#endif
            status = osvgpu_submit_wddm_packet(backend, calls, &tile,
                sizeof(tile), allocations, 2, 1);
            if (status != STATUS_SUCCESS) return status;
        }
    } else {
        status = osvgpu_submit_wddm_packet(backend, calls, &packet,
            sizeof(packet), allocations, 2, 1);
    }
    std::fprintf(stderr, "osvgpu compute: dispatch NTSTATUS=0x%08lx\n",
        static_cast<unsigned long>(status));
    if (status != STATUS_SUCCESS) return status;

    D3DKMT_LOCK lock{};
    lock.hDevice = backend.device;
    lock.hAllocation = storage->allocation;
    lock.Flags.ReadOnly = 1;
    lock.Flags.LockEntire = 1;
    status = calls.lock(&lock);
    std::fprintf(stderr, "osvgpu compute: readback lock NTSTATUS=0x%08lx\n",
        static_cast<unsigned long>(status));
    if (status != STATUS_SUCCESS) return status;
    const D3DKMT_HANDLE locked = lock.hAllocation ? lock.hAllocation : storage->allocation;
    if (lock.hAllocation && lock.hAllocation != storage->allocation) {
        AcquireSRWLockExclusive(&device->sync_lock);
        storage->allocation = lock.hAllocation;
        ReleaseSRWLockExclusive(&device->sync_lock);
    }
    const bool copied = copy_compute_store(storage, packet, lock.pData, command.dispatch_base);
    const D3DKMT_UNLOCK unlock{backend.device, 1, &locked};
    status = calls.unlock(&unlock);
    std::fprintf(stderr, "osvgpu compute: readback unlock NTSTATUS=0x%08lx\n",
        static_cast<unsigned long>(status));
    return !copied && status == STATUS_SUCCESS ? STATUS_INVALID_PARAMETER : status;
}

static NTSTATUS execute_compute_dispatch(VkDevice device, const osvgpu_submission &submission,
    const VkRecordedCommand &command)
{
    if (compute_grid_empty(command.dispatch_x, command.dispatch_y, command.dispatch_z))
        return STATUS_SUCCESS;
    return launch_compute_dispatch(device, submission, command,
        command.dispatch_x, command.dispatch_y, command.dispatch_z);
}

#ifdef OSVGPU_WDDM_FIXTURE
static VkResult validate_recorded_stream(VkDevice, osvgpu_submission &, VkCommandBuffer);

extern "C" bool osvgpu_vulkan_fixture_compute_tile_abort()
{
    VkDevice_T device{};
    osvgpu_transfer_owner transfer{};
    device.transfer = &transfer;
    VkBuffer_T storage{};
    storage.allocation = 45;
    osvgpu_pending_staging upload{};
    upload.allocation = 44;
    VkPipeline_T pipeline{};
    pipeline.graphics_storage[0] = &upload;
    VkRecordedCommand command{};
    command.pipeline = &pipeline;
    command.dispatch_x = 900;
    command.dispatch_y = command.dispatch_z = 1;
    osvgpu_submission_dispatch plan{};
    plan.command = &command;
    plan.storage = &storage;
    plan.packet = {OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION,
        sizeof(osvgpu_wddm_compute_tile), OSVGPU_WDDM_COMMAND_COMPUTE_TILE,
        sizeof(osvgpu_compute_tiled_grid_image), OSVGPU_COMPUTE_TILED_GPRS,
        0, 3600, 0, 900, OSVGPU_COMPUTE_DXGI_FORMAT_R32_UINT, {1, 1, 1}};
    osvgpu_submission submission{};
    submission.dispatches = &plan;
    osvgpu_compute_tile_fault control{0, 2, 0};
    compute_tile_fault = &control;
    const NTSTATUS failed = execute_compute_dispatch(&device, submission, command);
    const bool stopped = failed == STATUS_IO_TIMEOUT && control.calls == 2;
    control = {0, 0, 1};
    const NTSTATUS cancelled = execute_compute_dispatch(&device, submission, command);
    compute_tile_fault = nullptr;
    return stopped && cancelled == STATUS_DEVICE_NOT_READY && control.calls == 1;
}

extern "C" bool osvgpu_vulkan_fixture_compute_view()
{
    VkDevice_T device{};
    osvgpu_transfer_owner transfer{};
    transfer.backend.spirv_compute_store = true;
    device.transfer = &transfer;
    VkBuffer_T buffer{};
    VkDeviceMemory_T memory{};
    buffer.owner = &device;
    buffer.generation = 3;
    buffer.size = 4096;
    buffer.memory = &memory;
    buffer.memory_offset = 4096;
    buffer.allocation = 45;
    buffer.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    buffer.live = true;
    device.owned_buffers = &buffer;

    VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
        VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    osvgpu_descriptor_payload payload{};
    VkDescriptorSet_T set{};
    set.owner = &device;
    set.generation = 2;
    set.binding_count = 1;
    set.bindings = &binding;
    set.payload_count = 1;
    set.payloads = &payload;
    VkDescriptorSet handle = &set;
    VkDescriptorPool_T pool{};
    pool.sets = &set;
    set.pool = &pool;
    VkDescriptorSet_T source = set;
    osvgpu_descriptor_payload source_payload{};
    source.payloads = &source_payload;
    set.next = &source;
    device.descriptor_pools = &pool;

    const VkDescriptorBufferInfo view{&buffer, 64, VK_WHOLE_SIZE};
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = &source;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.pBufferInfo = &view;
    VkCopyDescriptorSet copy{};
    copy.sType = VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET;
    copy.srcSet = &source;
    copy.dstSet = &set;
    copy.descriptorCount = 1;
    update_descriptor_sets(&device, 1, &write, 1, &copy);

    VkPipelineLayout_T layout{};
    layout.generation = 1;
    layout.set_layout_count = 1;
    device.pipeline_layouts = &layout;
    VkRecordedCommand bind{};
    bind.type = osvgpu_recorded_command_type::bind_descriptor_sets;
    bind.bind_point = VK_PIPELINE_BIND_POINT_COMPUTE;
    bind.pipeline_layout = &layout;
    bind.descriptor_layout_generation = 1;
    bind.descriptor_set_count = 1;
    bind.descriptor_sets = &handle;
    bind.descriptor_set_generations[0] = 2;

    VkPipeline_T pipeline{};
    osvgpu_pending_staging upload{};
    upload.allocation = 44;
    pipeline.graphics_storage[0] = &upload;
    pipeline.program.code_bytes = sizeof(osvgpu_compute_store_fixture);
    pipeline.program.gprs = OSVGPU_COMPUTE_STORE_GPRS;
    pipeline.compute_storage_offset = OSVGPU_COMPUTE_STORE_OFFSET;
    VkRecordedCommand command{};
    command.type = osvgpu_recorded_command_type::dispatch;
    command.pipeline = &pipeline;
    command.compute_descriptors = &bind;
    command.dispatch_x = command.dispatch_y = command.dispatch_z = 1;

    // The test owns all objects, but production planning is called with this lock.
    AcquireSRWLockExclusive(&device.sync_lock);
    osvgpu_submission submission{};
    VkRecordedCommand bind_pipeline{};
    bind_pipeline.type = osvgpu_recorded_command_type::bind_pipeline;
    bind_pipeline.bind_point = VK_PIPELINE_BIND_POINT_COMPUTE;
    bind_pipeline.pipeline = &pipeline;
    bind_pipeline.next = &bind;
    bind.next = &command;
    VkCommandBuffer_T commands{};
    commands.owner = &device;
    commands.commands = &bind_pipeline;
    const VkResult positive = validate_recorded_stream(&device, submission, &commands);
    const auto *plan = submission.dispatches;
    uint8_t application[8192], read_mapping[4096];
    std::memset(application, 0xa5, sizeof(application));
    std::memset(read_mapping, 0xff, sizeof(read_mapping));
    const uint8_t store[] = {60, 0, 0, 0};
    std::memcpy(read_mapping + 76, store, sizeof(store));
    memory.backing = application;
    bool copied = plan && copy_compute_store(&buffer, plan->packet, read_mapping) &&
        !copy_compute_store(&buffer, plan->packet, nullptr);
    for (size_t i = 0; copied && i < sizeof(application); ++i) {
        const uint8_t expected = i >= 4172 && i < 4176 ? store[i - 4172] : 0xa5;
        copied = application[i] == expected;
    }
    const bool accepted = copied && positive == VK_SUCCESS && plan && plan->storage == &buffer &&
        plan->packet.first_element == 16 && plan->packet.element_count == 1008 &&
        plan->packet.storage_offset == 12 && buffer.pending_uses == 1 &&
        submission.resources && submission.resources->object == &buffer;
    release_submission_commands(submission, false);

    pipeline.compute_grid = true;
    pipeline.program.code_bytes = sizeof(osvgpu_compute_grid_fixture);
    pipeline.program.gprs = OSVGPU_COMPUTE_GRID_GPRS;
    command.dispatch_x = 3;
    command.dispatch_y = 2;
    command.dispatch_z = 4;
    payload.buffer = {&buffer, 64, 440};
    bool grid_ok = plan_compute_dispatch(&device, submission, command) ==
        VK_ERROR_INITIALIZATION_FAILED && !submission.dispatches;
    transfer.backend.spirv_compute_grid = true;
    payload.buffer.range = 439;
    grid_ok = grid_ok && plan_compute_dispatch(&device, submission, command) ==
        VK_ERROR_INITIALIZATION_FAILED && !submission.dispatches;
    payload.buffer.range = 440;
    grid_ok = grid_ok && plan_compute_dispatch(&device, submission, command) == VK_SUCCESS &&
        submission.dispatches && submission.dispatches->packet.storage_min_bytes == 440;
    std::memset(application, 0xa5, sizeof(application));
    std::memset(read_mapping, 0x7b, sizeof(read_mapping));
    grid_ok = grid_ok && copy_compute_store(&buffer, submission.dispatches->packet, read_mapping);
    for (size_t i = 0; grid_ok && i < sizeof(application); ++i) {
        const size_t byte = i >= 4160 ? i - 4160 : sizeof(application);
        const bool written = byte < 440 && byte % 32 < 24 && byte / 32 % 4 < 2;
        grid_ok = application[i] == (written ? 0x7b : 0xa5);
    }
    release_submission_commands(submission, false);
    pipeline.compute_grid = false;
    pipeline.program.code_bytes = sizeof(osvgpu_compute_store_fixture);
    pipeline.program.gprs = OSVGPU_COMPUTE_STORE_GPRS;
    pipeline.compute_storage_offset = OSVGPU_COMPUTE_STORE_OFFSET;
    command.dispatch_x = command.dispatch_y = command.dispatch_z = 1;

    const VkDescriptorBufferInfo rejected[] = {
        {&buffer, 65, 16}, {&buffer, 64, 15}, {&buffer, 4084, VK_WHOLE_SIZE},
        {&buffer, 4084, 16}, {&buffer, UINT64_MAX, 16}, {&buffer, 64, UINT64_MAX - 1},
        {VK_NULL_HANDLE, 0, 16}
    };
    command.dispatch_x = command.dispatch_y = command.dispatch_z = OSVGPU_COMPUTE_MAX_GROUP_COUNT;
    payload.buffer = {&buffer, 64, 16};
    bool valid = accepted && grid_ok &&
        plan_compute_dispatch(&device, submission, command) == VK_SUCCESS &&
        submission.dispatches && submission.dispatches->packet.group_count[0] == 1 &&
        submission.dispatches->packet.group_count[1] == 1 &&
        submission.dispatches->packet.group_count[2] == 1;
    release_submission_commands(submission, false);

    pipeline.compute_storage_offset = 28;
    payload.buffer.range = 31;
    valid = valid && plan_compute_dispatch(&device, submission, command) ==
        VK_ERROR_INITIALIZATION_FAILED && !submission.dispatches;
    payload.buffer.range = 32;
    valid = valid && plan_compute_dispatch(&device, submission, command) == VK_SUCCESS &&
        submission.dispatches && submission.dispatches->packet.storage_offset == 28 &&
        submission.dispatches->packet.storage_min_bytes == 32 &&
        submission.dispatches->packet.group_count[0] == 1 &&
        submission.dispatches->packet.group_count[1] == 1 &&
        submission.dispatches->packet.group_count[2] == 1;
    release_submission_commands(submission, false);
    pipeline.compute_storage_offset = OSVGPU_COMPUTE_STORE_OFFSET;
    payload.buffer.range = 16;
    ++buffer.generation;
    valid = valid && plan_compute_dispatch(&device, submission, command) ==
        VK_ERROR_INITIALIZATION_FAILED && !submission.dispatches &&
        !submission.resources && !buffer.pending_uses;
    payload.buffer_generation = buffer.generation;
    command.dispatch_x = command.dispatch_y = command.dispatch_z = 1;
    for (const auto &view : rejected) {
        payload.buffer = view;
        valid = valid && plan_compute_dispatch(&device, submission, command) ==
            VK_ERROR_INITIALIZATION_FAILED && !submission.dispatches &&
            !submission.resources && !buffer.pending_uses;
    }
    payload.buffer = {&buffer, 64, 16};
    bind.descriptor_set_generations[0] = 3;
    valid = valid && plan_compute_dispatch(&device, submission, command) ==
        VK_ERROR_INITIALIZATION_FAILED;
    command.dispatch_x = 0;
    valid = valid && plan_compute_dispatch(&device, submission, command) == VK_SUCCESS &&
        !submission.dispatches && !submission.resources && !buffer.pending_uses;
    ReleaseSRWLockExclusive(&device.sync_lock);
    return valid;
}
#endif
