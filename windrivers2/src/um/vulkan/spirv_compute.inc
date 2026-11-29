// SPDX-License-Identifier: MIT
#include "osvgpu/compute_tiles.h"

static VkResult pin_submission_buffer(osvgpu_submission &, VkBuffer);
static VkResult pin_submission_image(osvgpu_submission &, VkImage);
static osvgpu_submission_layout *submission_layout(osvgpu_submission &, VkImage);

static VkResult plan_compute_images(VkDevice device, osvgpu_submission &submission,
    const VkRecordedCommand &command, VkDescriptorSet set)
{
    const auto *pipeline = command.pipeline;
    if (!device->transfer->backend.spirv_compute_storage_image &&
        !device->transfer->backend.spirv_compute_image_atomics)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    VkImage images[OSVGPU_SPIRV_COMPUTE_STORAGE_SLOTS]{};
    for (uint32_t i = 0; i < pipeline->compute_image_count; ++i) {
        const auto &binding = pipeline->compute_images[i];
        uint64_t index = 0;
        if (!descriptor_range_index(set, binding.binding, 0, 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, index))
            return VK_ERROR_INITIALIZATION_FAILED;
        const auto &descriptor = set->payloads[index].image;
        const auto view = find_live_image_view(device, descriptor.imageView);
        if (!view || descriptor.imageLayout != VK_IMAGE_LAYOUT_GENERAL ||
            view->type != VK_IMAGE_VIEW_TYPE_2D || view->format != view->image->format ||
            storage_image_format(view->format) != (binding.access >> OSVGPU_COMPUTE_IMAGE_FORMAT_SHIFT))
            return VK_ERROR_INITIALIZATION_FAILED;
        const auto image = view->image;
        if (!(image->usage & VK_IMAGE_USAGE_STORAGE_BIT) || !image->optimal_color_layout.count ||
            !image->live || image->destroy_requested || !image->storage ||
            !image->memory || image->memory->freed || !image->storage->allocation)
            return VK_ERROR_INITIALIZATION_FAILED;
        const auto *layout = submission_layout(submission, image);
        if (!layout) return VK_ERROR_OUT_OF_HOST_MEMORY;
        if (layout->layout != VK_IMAGE_LAYOUT_GENERAL)
            return VK_ERROR_INITIALIZATION_FAILED;
        const VkResult pin = pin_submission_image(submission, image);
        if (pin != VK_SUCCESS) return pin;
        images[i] = image;
    }
    auto *plan = static_cast<osvgpu_submission_dispatch *>(
        std::calloc(1, sizeof(osvgpu_submission_dispatch)));
    if (!plan) return VK_ERROR_OUT_OF_HOST_MEMORY;
    std::memcpy(plan->images, images, sizeof(images));
    plan->command = &command;
    plan->next = submission.dispatches;
    submission.dispatches = plan;
    return VK_SUCCESS;
}

static bool encode_general_dispatch_base(const osvgpu_wddm_probe_state &backend,
    const VkRecordedCommand &command, osvgpu_wddm_compute_general &packet)
{
    packet.size = OSVGPU_WDDM_COMPUTE_GENERAL_BASE_BYTES;
    if (!command.dispatch_base[0] && !command.dispatch_base[1] && !command.dispatch_base[2]) return true;
    if (!backend.general_dispatch_base || !command.pipeline->compute_dispatch_base) return false;
    packet.size = sizeof(packet);
    std::memcpy(packet.base, command.dispatch_base, sizeof(packet.base));
    return true;
}

static NTSTATUS launch_compute_images(VkDevice device, const osvgpu_submission_dispatch &plan,
    uint32_t x, uint32_t y, uint32_t z)
{
    const auto &command = *plan.command;
    const auto *pipeline = command.pipeline;
    auto &backend = device->transfer->backend;

    if (!backend.spirv_compute_storage_image && !backend.spirv_compute_image_atomics)
        return STATUS_NOT_SUPPORTED;
    osvgpu_wddm_compute_general launch{};
    launch.magic = OSVGPU_WDDM_COMMAND_MAGIC;
    launch.version = OSVGPU_WDDM_COMMAND_VERSION;
    if (!encode_general_dispatch_base(backend, command, launch)) return STATUS_NOT_SUPPORTED;
    launch.operation = OSVGPU_WDDM_COMMAND_COMPUTE_GENERAL;
    launch.code_bytes = pipeline->program.code_bytes;
    launch.gprs = pipeline->program.gprs;
    launch.shared_bytes = pipeline->compute_shared_bytes;
    launch.barriers = pipeline->compute_barriers;
    launch.local_bytes = pipeline->program.local_bytes;
    launch.grid[0] = x;
    launch.grid[1] = y;
    launch.grid[2] = z;
    std::memcpy(launch.local, pipeline->compute_local, sizeof(launch.local));
    launch.bindings = pipeline->compute_image_count;

    D3DKMT_HANDLE handles[OSVGPU_SPIRV_COMPUTE_STORAGE_SLOTS + 1] = {
        pipeline->graphics_storage[0]->allocation,
    };
    uint64_t writes = 0;
    for (uint32_t i = 0; i < launch.bindings; ++i) {
        const auto image = plan.images[i];
        const auto access = pipeline->compute_images[i].access;
        handles[i + 1] = image->storage->allocation;
        launch.buffer[i] = {0, static_cast<uint32_t>(image->size), access};
        if (access & OSVGPU_SPIRV_COMPUTE_WRITE) writes |= UINT64_C(1) << (i + 1);
    }

    const NTSTATUS status = osvgpu_submit_wddm_packet_mask(backend, transfer_calls(), &launch,
        launch.size, handles, launch.bindings + 1, writes);
    std::fprintf(stderr, "osvgpu storage image dispatch NTSTATUS=0x%08lx\n",
        static_cast<unsigned long>(status));
    return status;
}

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

// The descriptor offsets address WDDM backing, which starts at the Vulkan
// memory binding offset. Application memory gets only the written spans back.
static VkResult plan_general_compute(VkDevice device, osvgpu_submission &submission,
    const VkRecordedCommand &command, VkDescriptorSet set)
{
    const auto &profile = *command.pipeline->general_compute;
    osvgpu_submission_dispatch planned{};
    planned.command = &command;
    auto &packet = planned.general;
    packet.magic = OSVGPU_WDDM_COMMAND_MAGIC;
    packet.version = OSVGPU_WDDM_COMMAND_VERSION;
    if (!encode_general_dispatch_base(device->transfer->backend, command, packet))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    packet.operation = OSVGPU_WDDM_COMMAND_COMPUTE_GENERAL;
    packet.code_bytes = profile.native.program.code_bytes;
    packet.gprs = profile.native.program.gprs;
    packet.shared_bytes = profile.native.shared_bytes;
    packet.local_bytes = profile.native.program.local_bytes;
    packet.barriers = profile.native.control_barriers;
    packet.bindings = profile.storage_count;
    std::memcpy(packet.local, profile.native.local_size, sizeof(packet.local));
    packet.grid[0] = command.dispatch_x;
    packet.grid[1] = command.dispatch_y;
    packet.grid[2] = command.dispatch_z;
    for (uint32_t i = 0; i < packet.bindings; ++i) {
        uint64_t index = 0;
        if (!descriptor_payload_index(set, profile.storage[i].binding, 0, index) ||
            index >= set->payload_count)
            return VK_ERROR_INITIALIZATION_FAILED;
        const auto &payload = set->payloads[index];
        const auto &descriptor = payload.buffer;
        VkBuffer buffer = device->owned_buffers;
        while (buffer && buffer != descriptor.buffer) buffer = buffer->next;
        if (!buffer || !payload.buffer_generation ||
            buffer->generation != payload.buffer_generation || !buffer->live ||
            buffer->destroy_requested || buffer->destroying || !buffer->memory ||
            buffer->memory->freed || !buffer->allocation ||
            !(buffer->usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) ||
            descriptor.offset >= buffer->size || descriptor.offset % 4)
            return VK_ERROR_INITIALIZATION_FAILED;
        const auto available = buffer->size - descriptor.offset;
        const auto range = descriptor.range == VK_WHOLE_SIZE ? available : descriptor.range;
        if (!range || range > available || range > osvgpu_wddm_max_buffer_bytes)
            return VK_ERROR_INITIALIZATION_FAILED;
        uint32_t access_mask = 0, end = 0;
        for (uint32_t j = 0; j < profile.access_count; ++j) {
            const auto &access = profile.accesses[j];
            if (access.slot != i) continue;
            if (access.offset > range || access.bytes > range - access.offset)
                return VK_ERROR_INITIALIZATION_FAILED;
            access_mask |= access.access;
            end = std::max(end, access.offset + access.bytes);
        }
        if (!end || !access_mask) return VK_ERROR_INITIALIZATION_FAILED;
        const VkResult pin = pin_submission_buffer(submission, buffer);
        if (pin != VK_SUCCESS) return pin;
        planned.buffers[i] = buffer;
        packet.buffer[i] = {static_cast<uint32_t>(descriptor.offset), end, access_mask};
    }
    if (!command.deferred && osvgpu_validate_wddm_compute_general(&packet, packet.size) != OSVGPU_OK)
        return VK_ERROR_INITIALIZATION_FAILED;
    auto *plan = static_cast<osvgpu_submission_dispatch *>(std::malloc(sizeof(planned)));
    if (!plan) return VK_ERROR_OUT_OF_HOST_MEMORY;
    planned.next = submission.dispatches;
    *plan = planned;
    submission.dispatches = plan;
    return VK_SUCCESS;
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

    if (command.pipeline->compute_image_count)
        return plan_compute_images(device, submission, command, set);
    const auto layout = find_pipeline_layout(device, bind->pipeline_layout);
    if (!layout) return VK_ERROR_INITIALIZATION_FAILED;
    if (command.pipeline->general_compute) {
        if (pushed || !compute_storage_layout(layout) ||
            !descriptor_set_layout_compatible(layout->set_layouts[0], set))
            return VK_ERROR_INITIALIZATION_FAILED;
        return plan_general_compute(device, submission, command, set);
    }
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
    const bool general = command.pipeline->compute_local[0] != 0;
    if (tiled && !compute_tiles_enabled(device)) return VK_ERROR_INITIALIZATION_FAILED;
    const uint32_t logical[] = {command.dispatch_x, command.dispatch_y, command.dispatch_z};
    if (grid && !compute_grid_enabled(device))
        return VK_ERROR_INITIALIZATION_FAILED;
    const uint32_t storage_offset = grid ? 0 : command.pipeline->compute_storage_offset;
    const uint32_t store_end = command.deferred || general ? 0 :
        subgroup ? subgroup :
        tiled ? osvgpu_compute_tiled_dispatch_bytes(logical, command.dispatch_base) :
            osvgpu_wddm_compute_required_bytes(storage_offset, logical, grid);

    if ((!command.deferred && !general && !store_end) ||
        view.offset % 4 || (general && range % 4) || !range || range < store_end || range > available ||
        range > osvgpu_wddm_max_buffer_bytes)
        return VK_ERROR_INITIALIZATION_FAILED;

    // WDDM backing starts at the Vulkan memory binding offset, so the packet
    // addresses only the descriptor offset. Whole elements cover the store.
    const osvgpu_wddm_compute_prepare packet{
        OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION,
        static_cast<uint32_t>(tiled ? sizeof(osvgpu_wddm_compute_tile) : sizeof(osvgpu_wddm_compute_prepare)),
        general ? OSVGPU_WDDM_COMMAND_COMPUTE_GENERAL :
            tiled ? OSVGPU_WDDM_COMMAND_COMPUTE_TILE : OSVGPU_WDDM_COMMAND_COMPUTE_PREPARE,
        command.pipeline->program.code_bytes, command.pipeline->program.gprs,
        storage_offset, store_end, static_cast<uint32_t>(view.offset / 4),
        static_cast<uint32_t>(range / 4), OSVGPU_COMPUTE_DXGI_FORMAT_R32_UINT,
        {logical[0], logical[1], logical[2]}
    };
    if (!command.deferred && !tiled && !general &&
        osvgpu_validate_wddm_compute_prepare_profile(&packet, sizeof(packet), grid) != OSVGPU_OK)
        return VK_ERROR_INITIALIZATION_FAILED;
    const VkResult pin = pin_submission_buffer(submission, storage);
    if (pin != VK_SUCCESS) return pin;
    auto *plan = static_cast<osvgpu_submission_dispatch *>(
        std::malloc(sizeof(osvgpu_submission_dispatch)));
    if (!plan) return VK_ERROR_OUT_OF_HOST_MEMORY;
    *plan = {submission.dispatches, &command, storage, packet, {}, {}, {}};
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
    if (packet.operation == OSVGPU_WDDM_COMMAND_COMPUTE_GENERAL ||
        (packet.operation == OSVGPU_WDDM_COMMAND_COMPUTE_TILE &&
            osvgpu_compute_subgroup_bytes(packet.code_bytes))) {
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

static NTSTATUS launch_general_compute(VkDevice device,
    const osvgpu_submission_dispatch &plan, uint32_t x, uint32_t y, uint32_t z)
{
    auto packet = plan.general;
    packet.grid[0] = x;
    packet.grid[1] = y;
    packet.grid[2] = z;
    if (osvgpu_validate_wddm_compute_general(&packet, packet.size) != OSVGPU_OK)
        return STATUS_INVALID_PARAMETER;
    D3DKMT_HANDLE handles[OSVGPU_SPIRV_COMPUTE_STORAGE_SLOTS + 1]{};
    handles[0] = plan.command->pipeline->graphics_storage[0]->allocation;
    uint64_t writes = 0;
    for (uint32_t i = 0; i < packet.bindings; ++i) {
        handles[i + 1] = plan.buffers[i]->allocation;
        if (packet.buffer[i].access & OSVGPU_SPIRV_COMPUTE_WRITE)
            writes |= UINT64_C(1) << (i + 1);
    }
    auto &backend = device->transfer->backend;
    const auto &calls = transfer_calls();
    NTSTATUS status = osvgpu_submit_wddm_packet_mask(backend, calls, &packet,
        packet.size, handles, packet.bindings + 1, writes);
    if (status != STATUS_SUCCESS) return status;
    const auto &profile = *plan.command->pipeline->general_compute;
    for (uint32_t i = 0; i < packet.bindings; ++i) {
        if (!(packet.buffer[i].access & OSVGPU_SPIRV_COMPUTE_WRITE)) continue;
        VkBuffer buffer = plan.buffers[i];
        D3DKMT_LOCK lock{};
        lock.hDevice = backend.device;
        lock.hAllocation = buffer->allocation;
        lock.Flags.ReadOnly = 1;
        lock.Flags.LockEntire = 1;
        status = calls.lock(&lock);
        if (status != STATUS_SUCCESS) return status;
        const D3DKMT_HANDLE locked = lock.hAllocation ? lock.hAllocation : buffer->allocation;
        if (locked != buffer->allocation) {
            AcquireSRWLockExclusive(&device->sync_lock);
            buffer->allocation = locked;
            ReleaseSRWLockExclusive(&device->sync_lock);
        }
        if (lock.pData) {
            auto *memory = static_cast<uint8_t *>(buffer->memory->backing) + buffer->memory_offset;
            auto *backing = static_cast<const uint8_t *>(lock.pData);
            for (uint32_t j = 0; j < profile.access_count; ++j) {
                const auto &access = profile.accesses[j];
                if (access.slot != i || !(access.access & OSVGPU_SPIRV_COMPUTE_WRITE)) continue;
                const size_t offset = size_t{packet.buffer[i].offset} + access.offset;
                std::memmove(memory + offset, backing + offset, access.bytes);
            }
        }
        const D3DKMT_UNLOCK unlock{backend.device, 1, &locked};
        status = calls.unlock(&unlock);
        if (status != STATUS_SUCCESS) return status;
        if (!lock.pData) return STATUS_INVALID_PARAMETER;
    }
    return STATUS_SUCCESS;
}

// Submits the planned job of a nonempty grid and returns its store to the host.
static NTSTATUS launch_compute_dispatch(VkDevice device, const osvgpu_submission &submission,
    const VkRecordedCommand &command, uint32_t x, uint32_t y, uint32_t z)
{
    auto *plan = submission.dispatches;
    while (plan && plan->command != &command) plan = plan->next;
    if (!plan) return STATUS_INVALID_PARAMETER;
    if (command.pipeline->compute_image_count)
        return launch_compute_images(device, *plan, x, y, z);
    if (command.pipeline->general_compute)
        return launch_general_compute(device, *plan, x, y, z);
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
    const bool general = packet.operation == OSVGPU_WDDM_COMMAND_COMPUTE_GENERAL;
    packet.storage_min_bytes = general ? packet.element_count * 4 : subgroup ? subgroup :
        tiled ? osvgpu_compute_tiled_dispatch_bytes(
        packet.group_count, command.dispatch_base) :
        osvgpu_wddm_compute_required_bytes(packet.storage_offset, packet.group_count, grid);
    if (!packet.storage_min_bytes || packet.storage_min_bytes > uint64_t{packet.element_count} * 4 ||
        (!tiled && !general && osvgpu_validate_wddm_compute_prepare_profile(&packet, sizeof(packet), grid) != OSVGPU_OK))
        return STATUS_INVALID_PARAMETER;

    auto &backend = device->transfer->backend;
    auto storage = plan->storage;
    const auto &calls = transfer_calls();
    const D3DKMT_HANDLE allocations[] = {
        command.pipeline->graphics_storage[0]->allocation, storage->allocation
    };
    NTSTATUS status = STATUS_SUCCESS;
    if (general) {
        const auto *pipeline = command.pipeline;
        if (!backend.isolated_general_compute || !pipeline->compute_access)
            return STATUS_NOT_SUPPORTED;
        osvgpu_wddm_compute_general launch{};
        launch.magic = OSVGPU_WDDM_COMMAND_MAGIC;
        launch.version = OSVGPU_WDDM_COMMAND_VERSION;
        if (!encode_general_dispatch_base(backend, command, launch)) return STATUS_NOT_SUPPORTED;
        launch.operation = OSVGPU_WDDM_COMMAND_COMPUTE_GENERAL;
        launch.code_bytes = pipeline->program.code_bytes;
        launch.gprs = pipeline->program.gprs;
        launch.shared_bytes = pipeline->compute_shared_bytes;
        launch.barriers = pipeline->compute_barriers;
        launch.local_bytes = pipeline->program.local_bytes;
        std::memcpy(launch.grid, packet.group_count, sizeof(launch.grid));
        std::memcpy(launch.local, pipeline->compute_local, sizeof(launch.local));
        launch.bindings = 1;
        launch.buffer[0] = {packet.first_element * 4, packet.storage_min_bytes, pipeline->compute_access};
        const bool writes = (pipeline->compute_access & OSVGPU_SPIRV_COMPUTE_WRITE) != 0;
        status = osvgpu_submit_wddm_packet_mask(backend, calls, &launch, launch.size,
            allocations, 2, writes ? 2u : 0u);
        if (!writes) return status;
    } else if (plan->packet.operation == OSVGPU_WDDM_COMMAND_COMPUTE_TILE) {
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
static VkResult validate_recorded_stream(VkDevice, osvgpu_submission &, VkCommandBuffer,
    const VkRecordedCommand *);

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
    const VkResult positive = validate_recorded_stream(&device, submission, &commands, nullptr);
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
