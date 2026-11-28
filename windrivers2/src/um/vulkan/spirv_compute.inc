// SPDX-License-Identifier: MIT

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
    if (!bind || bind->first_set || bind->descriptor_set_count != 1 ||
        bind->dynamic_offset_count || !descriptor_dependencies_live(device, *bind) ||
        !command.pipeline || !command.pipeline->graphics_storage[0])
        return VK_ERROR_INITIALIZATION_FAILED;

    const auto layout = find_pipeline_layout(device, bind->pipeline_layout);
    const auto set = find_device_descriptor_set(device, bind->descriptor_sets[0]);
    if (layout->set_layout_count != 1 || layout->push_constant_range_count ||
        set->layout_flags || set->binding_count != 1 || set->payload_count != 1)
        return VK_ERROR_INITIALIZATION_FAILED;
    const auto &binding = set->bindings[0];
    if (binding.binding || binding.descriptorType != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ||
        binding.descriptorCount != 1 || binding.stageFlags != VK_SHADER_STAGE_COMPUTE_BIT)
        return VK_ERROR_INITIALIZATION_FAILED;

    const auto &view = set->payloads[0].buffer;
    VkBuffer storage = device->owned_buffers;
    while (storage && storage != view.buffer) storage = storage->next;
    if (!storage || !set->payloads[0].buffer_generation ||
        storage->generation != set->payloads[0].buffer_generation || !storage->live || storage->destroy_requested || !storage->memory ||
        storage->memory->freed || !storage->allocation ||
        !(storage->usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) || view.offset > storage->size)
        return VK_ERROR_INITIALIZATION_FAILED;

    const VkDeviceSize available = storage->size - view.offset;
    const VkDeviceSize range = view.range == VK_WHOLE_SIZE ? available : view.range;
    constexpr uint32_t store_end = OSVGPU_COMPUTE_STORE_OFFSET + 4;
    if (view.offset % 4 || !range || range > available ||
        range > osvgpu_wddm_max_buffer_bytes)
        return VK_ERROR_INITIALIZATION_FAILED;

    // WDDM backing starts at the Vulkan memory binding offset, so the packet
    // addresses only the descriptor offset. Whole elements cover the store.
    const osvgpu_wddm_compute_prepare packet{
        OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION,
        sizeof(osvgpu_wddm_compute_prepare), OSVGPU_WDDM_COMMAND_COMPUTE_PREPARE,
        command.pipeline->program.code_bytes, command.pipeline->program.gprs,
        OSVGPU_COMPUTE_STORE_OFFSET, store_end, static_cast<uint32_t>(view.offset / 4),
        static_cast<uint32_t>(range / 4), OSVGPU_COMPUTE_DXGI_FORMAT_R32_UINT,
        {command.dispatch_x, command.dispatch_y, command.dispatch_z}
    };
    if (!command.deferred &&
        osvgpu_validate_wddm_compute_prepare(&packet, sizeof(packet)) != OSVGPU_OK)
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

/* Both mappings are based at the logical buffer origin. Only the pinned
 * program's four written bytes belong to this synchronization operation. */
static bool copy_compute_store(VkBuffer storage, const osvgpu_wddm_compute_prepare &packet,
    const void *read_mapping)
{
    const VkDeviceSize store = VkDeviceSize{packet.first_element} * 4 + packet.storage_offset;
    constexpr VkDeviceSize bytes = 4;
    if (!read_mapping || store > storage->size || bytes > storage->size - store ||
        storage->memory_offset > SIZE_MAX - store ||
        storage->memory_offset + store > SIZE_MAX - bytes)
        return false;
    auto *application = static_cast<uint8_t *>(storage->memory->backing) +
        static_cast<size_t>(storage->memory_offset + store);
    auto *wddm = static_cast<const uint8_t *>(read_mapping) + static_cast<size_t>(store);
    std::memmove(application, wddm, static_cast<size_t>(bytes));
    return true;
}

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
    if (osvgpu_validate_wddm_compute_prepare(&packet, sizeof(packet)) != OSVGPU_OK)
        return STATUS_INVALID_PARAMETER;

    auto &backend = device->transfer->backend;
    auto storage = plan->storage;
    const auto &calls = transfer_calls();
    const D3DKMT_HANDLE allocations[] = {
        command.pipeline->graphics_storage[0]->allocation, storage->allocation
    };
    NTSTATUS status = osvgpu_submit_wddm_packet(backend, calls, &packet,
        sizeof(packet), allocations, 2, 1);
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
    const bool copied = copy_compute_store(storage, packet, lock.pData);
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

extern "C" bool osvgpu_vulkan_fixture_compute_view()
{
    VkDevice_T device{};
    osvgpu_transfer_owner transfer{};
    transfer.backend.spirv_compute_store = true;
    device.transfer = &transfer;
    VkBuffer_T buffer{};
    VkDeviceMemory_T memory{};
    buffer.owner = &device;
    buffer.size = 4096;
    buffer.memory = &memory;
    buffer.memory_offset = 4096;
    buffer.allocation = 45;
    buffer.generation = 3;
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
    VkRecordedCommand command{};
    command.type = osvgpu_recorded_command_type::dispatch;
    command.pipeline = &pipeline;
    command.compute_descriptors = &bind;
    command.dispatch_x = pinned_compute_group_count_limit;
    command.dispatch_y = pinned_compute_group_count_limit;
    command.dispatch_z = pinned_compute_group_count_limit;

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

    const VkDescriptorBufferInfo rejected[] = {
        {&buffer, 65, 16}, {&buffer, 64, 15}, {&buffer, 4084, VK_WHOLE_SIZE},
        {&buffer, 4084, 16}, {&buffer, UINT64_MAX, 16}, {&buffer, 64, UINT64_MAX - 1},
        {VK_NULL_HANDLE, 0, 16}
    };
    bool valid = accepted;
    for (const auto &view : rejected) {
        payload.buffer = view;
        valid = valid && plan_compute_dispatch(&device, submission, command) ==
            VK_ERROR_INITIALIZATION_FAILED && !submission.dispatches &&
            !submission.resources && !buffer.pending_uses;
    }
    payload.buffer = {&buffer, 64, 16};
    ++buffer.generation;
    valid = valid && plan_compute_dispatch(&device, submission, command) ==
        VK_ERROR_INITIALIZATION_FAILED && !submission.dispatches && !submission.resources;
    payload.buffer_generation = buffer.generation;
    command.dispatch_x = pinned_compute_group_count_limit + 1;
    valid = valid && plan_compute_dispatch(&device, submission, command) ==
        VK_ERROR_INITIALIZATION_FAILED && !submission.dispatches && !submission.resources;
    command.dispatch_x = pinned_compute_group_count_limit;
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
