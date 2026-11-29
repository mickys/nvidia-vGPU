// SPDX-License-Identifier: MIT
// Event commands, query pools and render area granularity for the
// graphics-capable device. Included by osvgpu_vulkan_icd.cpp. The event object
// itself and its four host commands live in the main file.
//
// Execution model. The queue executes every command in submission order, on the
// thread that called vkQueueSubmit or, for compute and synchronization work, on
// the queue worker (vulkan/queue_worker.inc), so events change state in queue
// order. Valid usage never needs the queue to wait for a later action of the application:
// an event a command buffer waits on must be signaled by an earlier command,
// or by the host before the submission (queue forward progress), and the host
// must not set an event that a pending command buffer waits on
// (VUID-vkSetEvent-event-09543). The submission is therefore checked before it
// starts: if a wait could not be satisfied in queue order it fails, instead of
// blocking vkQueueSubmit for ever.
//
// Queries. Query pools, reset, availability and waiting are real. Timestamps
// are vulkan/timestamp_query.inc. An occlusion query without GPU counting is
// accepted only while no render pass work (a draw, or the clear of a pass with
// no draw) is recorded inside it, where zero is a correct count. Otherwise the
// command buffer fails; no count is ever guessed.
//
// Locking: query_pools, VkQueryPool_T::slots and the event list are guarded by
// VkDevice_T::sync_lock; state changes wake sync_changed.

enum class osvgpu_query_state : uint8_t { uninitialized, reset, active, available };

struct osvgpu_query_slot {
    uint64_t value;
    osvgpu_query_state state;
};

struct VkQueryPool_T {
    VkDevice_T *owner;
    VkQueryPool_T *next;
    VkAllocationCallbacks allocator;
    bool has_explicit_allocator;
    VkQueryType type;
    uint32_t count;
    // Handles are heap addresses. A recorded command keeps the id too, so a
    // pool that was destroyed and recycled is not mistaken for the recorded one.
    uint64_t id;
    osvgpu_query_slot *slots;
    osvgpu_pending_staging *report;
};

// Every stage a graphics and transfer queue supports on a device with no
// geometry or tessellation features. A device with the compute profile adds
// COMPUTE_SHADER in graphics_queue_stage_mask.
static constexpr VkPipelineStageFlags osvgpu_graphics_queue_stages =
    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT |
    VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
    VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
    VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
    VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT |
    VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT |
    VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;

// The device's draw profile can add stages (vulkan/draw_extensions.inc).
static bool graphics_queue_stage_mask(VkDevice device, VkPipelineStageFlags stages,
    bool host_allowed)
{
    const VkPipelineStageFlags compute = compute_enabled(device) ?
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : 0;
    // synchronization2 makes the empty mask (VK_PIPELINE_STAGE_NONE) valid.
    return (stages || device->synchronization2_feature) &&
        !(stages & ~(osvgpu_graphics_queue_stages | compute |
            osvgpu_draw_sync_stages(device))) &&
        (host_allowed || !(stages & VK_PIPELINE_STAGE_HOST_BIT));
}

static void reject_recording(VkCommandBuffer buffer)
{
    if (buffer && buffer->state == osvgpu_command_state::recording)
        buffer->bad_command = true;
}

static bool owned_event(VkDevice device, VkEvent event)
{
    AcquireSRWLockShared(&device->sync_lock);
    const bool owned = event && find_event(device, event) != VK_NULL_HANDLE;
    ReleaseSRWLockShared(&device->sync_lock);
    return owned;
}

static void record_event_operation(VkCommandBuffer buffer, VkEvent event,
    VkPipelineStageFlags stages, osvgpu_recorded_command_type type)
{
    // Set and reset are recorded outside render passes only.
    if (!command_buffer_recording(buffer) || !graphics_enabled(buffer->owner) ||
        buffer->graphics_target || !graphics_queue_stage_mask(buffer->owner, stages, false) ||
        !owned_event(buffer->owner, event)) {
        reject_recording(buffer);
        return;
    }
    auto *command = allocate_recorded_command(buffer, type);
    if (!command) return;
    command->event = event;
    command->event_stage = stages;
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_event(VkCommandBuffer buffer,
    VkEvent event, VkPipelineStageFlags stages)
{
    record_event_operation(buffer, event, stages,
        osvgpu_recorded_command_type::set_event);
}

static VKAPI_ATTR void VKAPI_CALL cmd_reset_event(VkCommandBuffer buffer,
    VkEvent event, VkPipelineStageFlags stages)
{
    record_event_operation(buffer, event, stages,
        osvgpu_recorded_command_type::reset_event);
}

static VKAPI_ATTR void VKAPI_CALL cmd_wait_events(VkCommandBuffer buffer,
    uint32_t event_count, const VkEvent *events, VkPipelineStageFlags src_stage,
    VkPipelineStageFlags dst_stage, uint32_t memory_barrier_count,
    const VkMemoryBarrier *memory_barriers, uint32_t buffer_barrier_count,
    const VkBufferMemoryBarrier *buffer_barriers, uint32_t image_barrier_count,
    const VkImageMemoryBarrier *image_barriers)
{
    const bool barriers = memory_barrier_count || buffer_barrier_count ||
        image_barrier_count;
    // Inside a render pass this driver accepts a wait without barriers.
    if (!command_buffer_recording(buffer) || !graphics_enabled(buffer->owner) ||
        !event_count || !events || event_count > SIZE_MAX / sizeof(VkEvent) ||
        !graphics_queue_stage_mask(buffer->owner, src_stage, !buffer->graphics_target) ||
        !graphics_queue_stage_mask(buffer->owner, dst_stage, true) ||
        (buffer->graphics_target && barriers)) {
        reject_recording(buffer);
        return;
    }
    for (uint32_t i = 0; i < event_count; ++i)
        if (!owned_event(buffer->owner, events[i])) {
            reject_recording(buffer);
            return;
        }
    auto *list = static_cast<VkEvent *>(allocate_command_storage(buffer->pool,
        static_cast<size_t>(event_count) * sizeof(VkEvent), alignof(VkEvent)));
    if (!list) {
        buffer->bad_command = true;
        buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        return;
    }
    std::memcpy(list, events, static_cast<size_t>(event_count) * sizeof(VkEvent));
    VkRecordedCommand *tail = buffer->commands;
    while (tail && tail->next) tail = tail->next;
    VkRecordedCommand *command = nullptr;
    if (barriers) {
        // The barriers take the same checks and copies as
        // vkCmdPipelineBarrier, which knows transfer, host and generic
        // accesses only. These masks admit every one of those.
        constexpr VkPipelineStageFlags barrier_stages =
            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT;
        const bool was_bad = buffer->bad_command;
        cmd_pipeline_barrier(buffer, barrier_stages, barrier_stages, 0,
            memory_barrier_count, memory_barriers, buffer_barrier_count,
            buffer_barriers, image_barrier_count, image_barriers);
        if (!was_bad && !buffer->bad_command)
            command = tail ? tail->next : buffer->commands;
    } else {
        command = allocate_recorded_command(buffer,
            osvgpu_recorded_command_type::barrier);
    }
    if (!command) {
        free_command_storage(buffer->pool, list);
        return;
    }
    command->type = osvgpu_recorded_command_type::wait_events;
    command->src_stage = src_stage;
    command->dst_stage = dst_stage;
    command->wait_events = list;
    command->wait_event_count = event_count;
}

// Submit-time model of event states, in queue order. Caller holds sync_lock.
// Defined with the other submission layout planning.
static VkResult plan_dependency2_layouts(VkDevice device,
    osvgpu_submission &submission, const osvgpu_dependency2 &dependency);

static osvgpu_submission_event *plan_event(VkDevice device,
    osvgpu_submission &submission, VkEvent event)
{
    for (auto *item = submission.events.head; item; item = item->next)
        if (item->event == event) return item;
    auto *item = static_cast<osvgpu_submission_event *>(
        std::calloc(1, sizeof(osvgpu_submission_event)));
    if (!item) return nullptr;
    item->event = event;
    item->signaled = find_event(device, event)->signaled;
    item->signal = event->signal;
    item->dependency2 = event->dependency2;
    // Only event mutations affect later submissions. A prior wait stores a
    // validation snapshot but does not change the event.
    if (submission.timeline_queue_owner) {
        for (auto *prior = device->timeline_head; prior; prior = prior->timeline_next) {
            for (auto *state = prior->events.head; state; state = state->next) {
                if (state->event != event || !state->changes_state) continue;
                item->signaled = state->signaled;
                item->signal = state->signal;
                item->dependency2 = state->dependency2;
                break;
            }
        }
    }
    item->next = submission.events.head;
    submission.events.head = item;
    return item;
}

static VkResult validate_event_command(VkDevice device,
    osvgpu_submission &submission, const VkRecordedCommand &command)
{
    if (command.type == osvgpu_recorded_command_type::wait_events) {
        if (!command.wait_event_count || !command.wait_events)
            return VK_ERROR_INITIALIZATION_FAILED;
        for (uint32_t i = 0; i < command.wait_event_count; ++i) {
            if (!find_event(device, command.wait_events[i]))
                return VK_ERROR_INITIALIZATION_FAILED;
            auto *plan = plan_event(device, submission, command.wait_events[i]);
            if (!plan) return VK_ERROR_OUT_OF_HOST_MEMORY;
            if (!plan->signaled) return VK_ERROR_INITIALIZATION_FAILED;
            const osvgpu_dependency2 *const waited =
                command.wait_dependencies2 ? command.wait_dependencies2[i] : nullptr;
            if (!event_wait_admits(plan->signal, plan->dependency2, waited))
                return VK_ERROR_INITIALIZATION_FAILED;
            // A host signal made no transition: this wait does.
            if (waited && plan->signal == osvgpu_event_signal::host) {
                const VkResult layouts =
                    plan_dependency2_layouts(device, submission, *waited);
                if (layouts != VK_SUCCESS) return layouts;
            }
        }
        return VK_SUCCESS;
    }
    if (!find_event(device, command.event)) return VK_ERROR_INITIALIZATION_FAILED;
    auto *plan = plan_event(device, submission, command.event);
    if (!plan) return VK_ERROR_OUT_OF_HOST_MEMORY;
    // As in change_event_signal: the first signal of a signaled event stays.
    if (command.type == osvgpu_recorded_command_type::set_event && !plan->signaled) {
        plan->signal = command.dependency2 ? osvgpu_event_signal::dependency2 :
            osvgpu_event_signal::command;
        plan->dependency2 = command.dependency2;
        if (command.dependency2) {
            const VkResult layouts =
                plan_dependency2_layouts(device, submission, *command.dependency2);
            if (layouts != VK_SUCCESS) return layouts;
        }
    }
    plan->signaled = command.type == osvgpu_recorded_command_type::set_event;
    plan->changes_state = true;
    return VK_SUCCESS;
}

static VkQueryPool find_query_pool(VkDevice device, VkQueryPool pool)
{
    for (VkQueryPool item = device ? device->query_pools : nullptr; item;
         item = item->next)
        if (item == pool) return item;
    return VK_NULL_HANDLE;
}

static bool owns_query_pool(VkDevice device, uint64_t key)
{
    for (VkQueryPool item = device->query_pools; item; item = item->next)
        if (key == debug_utils_handle_key(item)) return true;
    return false;
}

// A page that the GPU writes small reports into.
static void release_report_page(osvgpu_transfer_owner *owner,
    osvgpu_pending_staging *report)
{
    if (!report) return;
    if (report->allocation && osvgpu_destroy_wddm_buffer(owner->backend.device,
            report->allocation, transfer_calls()) != STATUS_SUCCESS) {
        defer_staging_destroy(owner, report);
    } else {
        if (report->backing) VirtualFree(report->backing, 0, MEM_RELEASE);
        std::free(report);
    }
}

static VkResult create_report_page(VkDevice device, osvgpu_pending_staging **out)
{
    *out = nullptr;
    auto *report = static_cast<osvgpu_pending_staging *>(
        std::calloc(1, sizeof(osvgpu_pending_staging)));
    if (!report) return VK_ERROR_OUT_OF_HOST_MEMORY;
    report->backing = VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    bool owned = false;
    const NTSTATUS status = report->backing ? osvgpu_create_wddm_buffer(
        device->transfer->backend.device, report->backing, 4096,
        report->allocation, owned, transfer_calls()) : STATUS_NO_MEMORY;
    if (!owned) report->allocation = 0;
    if (status != STATUS_SUCCESS || !report->allocation) {
        release_report_page(device->transfer, report);
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    *out = report;
    return VK_SUCCESS;
}

static void free_query_pool_object(VkQueryPool pool)
{
    release_report_page(pool->owner->transfer, pool->report);
    const VkAllocationCallbacks allocator = pool->allocator;
    if (allocator.pfnFree) allocator.pfnFree(allocator.pUserData, pool->slots);
    else std::free(pool->slots);
    free_vulkan_object(pool, allocator);
}

static void release_device_query_pools(VkDevice device)
{
    AcquireSRWLockExclusive(&device->sync_lock);
    VkQueryPool pool = device->query_pools;
    device->query_pools = nullptr;
    ReleaseSRWLockExclusive(&device->sync_lock);
    while (pool) {
        VkQueryPool next = pool->next;
        free_query_pool_object(pool);
        pool = next;
    }
}

static VKAPI_ATTR VkResult VKAPI_CALL create_query_pool(VkDevice device,
    const VkQueryPoolCreateInfo *info, const VkAllocationCallbacks *allocator,
    VkQueryPool *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
    if (!device || !graphics_enabled(device) || !info ||
        info->sType != VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO ||
        !skip_create_info_chain(info->pNext) || info->flags ||
        !info->queryCount || !valid_object_allocator(allocator))
        return VK_ERROR_INITIALIZATION_FAILED;
    // pipelineStatisticsQuery is not a supported feature, and no extension
    // that adds a query type is advertised.
    if (info->queryType != VK_QUERY_TYPE_OCCLUSION &&
        info->queryType != VK_QUERY_TYPE_TIMESTAMP)
        return VK_ERROR_FEATURE_NOT_PRESENT;
    const VkAllocationCallbacks effective =
        effective_pipeline_cache_allocator(device, allocator);
    const VkAllocationCallbacks *callbacks =
        effective.pfnAllocation ? &effective : nullptr;
    auto *pool = allocate_vulkan_object<VkQueryPool_T>(callbacks,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!pool) return VK_ERROR_OUT_OF_HOST_MEMORY;
    const size_t bytes = static_cast<size_t>(info->queryCount) *
        sizeof(osvgpu_query_slot);
    void *slots = callbacks ? callbacks->pfnAllocation(callbacks->pUserData,
        bytes, alignof(osvgpu_query_slot), VK_SYSTEM_ALLOCATION_SCOPE_OBJECT) :
        std::malloc(bytes);
    if (!slots) {
        free_vulkan_object(pool, effective);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    std::memset(slots, 0, bytes); // every query starts uninitialized
    pool->owner = device;
    pool->allocator = effective;
    pool->has_explicit_allocator = allocator != nullptr;
    pool->type = info->queryType;
    pool->count = info->queryCount;
    pool->slots = static_cast<osvgpu_query_slot *>(slots);
    // A pool the GPU writes into has a report page.
    if ((pool->type == VK_QUERY_TYPE_OCCLUSION && device->transfer->backend.occlusion) ||
        (pool->type == VK_QUERY_TYPE_TIMESTAMP && device->transfer->backend.timestamp)) {
        const VkResult result = create_report_page(device, &pool->report);
        if (result != VK_SUCCESS) {
            free_query_pool_object(pool);
            return result;
        }
    }
    AcquireSRWLockExclusive(&device->sync_lock);
    pool->id = ++device->next_query_pool_id;
    pool->next = device->query_pools;
    device->query_pools = pool;
    ReleaseSRWLockExclusive(&device->sync_lock);
    *out = pool;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL destroy_query_pool(VkDevice device,
    VkQueryPool pool, const VkAllocationCallbacks *allocator)
{
    if (!device || !pool) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkQueryPool found = find_query_pool(device, pool);
    if (!found || !event_destroy_allocator_valid(found->has_explicit_allocator,
            allocator)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
    VkQueryPool *link = &device->query_pools;
    while (*link != found) link = &(*link)->next;
    *link = found->next;
    ReleaseSRWLockExclusive(&device->sync_lock);
    debug_utils_clear_object_metadata(device, VK_OBJECT_TYPE_QUERY_POOL,
        debug_utils_handle_key(found));
    free_query_pool_object(found);
}

static bool query_range(VkQueryPool pool, uint32_t first, uint32_t count)
{
    return first < pool->count && count <= pool->count - first;
}

// The result rules that vkGetQueryPoolResults and vkCmdCopyQueryPoolResults
// share: flags, layout of the destination and what is written to it.
static constexpr VkQueryResultFlags osvgpu_query_result_flags =
    VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT |
    VK_QUERY_RESULT_WITH_AVAILABILITY_BIT | VK_QUERY_RESULT_PARTIAL_BIT;

static size_t query_result_element(VkQueryResultFlags flags)
{
    return (flags & VK_QUERY_RESULT_64_BIT) ? 8 : 4;
}

// position is the address or buffer offset of the first result and room the
// bytes from there on. An empty range writes nothing, so it needs no room for a
// result. The stride matters only between two results.
static bool query_result_layout_valid(uint64_t position, uint64_t room,
    uint32_t count, VkDeviceSize stride, VkQueryResultFlags flags)
{
    const size_t element = query_result_element(flags);
    const bool availability = flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
    const size_t query_bytes = element * (availability ? 2 : 1);
    return !(position % element) && !(count && room < query_bytes) &&
        !(count > 1 && (!stride || stride % element ||
            (availability && stride < query_bytes) ||
            stride > (room - query_bytes) / (count - 1)));
}

static bool query_slots_available(const osvgpu_query_slot *slots, uint32_t count)
{
    uint32_t ready = 0;
    while (ready < count && slots[ready].state == osvgpu_query_state::available)
        ++ready;
    return ready == count;
}

// Returns VK_NOT_READY if any of the queries is unavailable.
static VkResult write_query_results(const osvgpu_query_slot *slots, uint32_t count,
    uint8_t *data, VkDeviceSize stride, VkQueryResultFlags flags)
{
    const size_t element = query_result_element(flags);
    const bool availability = flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
    VkResult result = VK_SUCCESS;
    for (uint32_t i = 0; i < count; ++i) {
        const auto &slot = slots[i];
        const bool ready = slot.state == osvgpu_query_state::available;
        if (!ready) result = VK_NOT_READY;
        uint8_t *out = data + stride * i;
        const auto put = [&](size_t index, uint64_t value) {
            if (element == 8) {
                std::memcpy(out + index * 8, &value, 8);
            } else {
                const uint32_t narrow = static_cast<uint32_t>(value);
                std::memcpy(out + index * 4, &narrow, 4);
            }
        };
        // An unavailable result is left untouched, or zero with PARTIAL.
        if (ready) put(0, slot.value);
        else if (flags & VK_QUERY_RESULT_PARTIAL_BIT) put(0, 0);
        if (availability) put(1, ready ? 1 : 0);
    }
    return result;
}

static VKAPI_ATTR VkResult VKAPI_CALL get_query_pool_results(VkDevice device,
    VkQueryPool handle, uint32_t first, uint32_t count, size_t data_size,
    void *data, VkDeviceSize stride, VkQueryResultFlags flags)
{
    if (!device || !handle || !data || !data_size ||
        (flags & ~osvgpu_query_result_flags) ||
        !query_result_layout_valid(reinterpret_cast<uintptr_t>(data), data_size,
            count, stride, flags))
        return VK_ERROR_INITIALIZATION_FAILED;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkQueryPool pool = VK_NULL_HANDLE;
    for (;;) {
        pool = find_query_pool(device, handle);
        if (!pool || !query_range(pool, first, count) ||
            (pool->type == VK_QUERY_TYPE_TIMESTAMP &&
                (flags & VK_QUERY_RESULT_PARTIAL_BIT))) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        if (device->lost) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_DEVICE_LOST;
        }
        if (!(flags & VK_QUERY_RESULT_WAIT_BIT) ||
            query_slots_available(pool->slots + first, count)) break;
        if (!SleepConditionVariableSRW(&device->sync_changed, &device->sync_lock,
                INFINITE, 0)) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_UNKNOWN;
        }
    }
    const VkResult result = write_query_results(pool->slots + first, count,
        static_cast<uint8_t *>(data), stride, flags);
    ReleaseSRWLockExclusive(&device->sync_lock);
    return result;
}

static bool owned_query_range(VkDevice device, VkQueryPool handle, uint32_t first,
    uint32_t count, uint64_t &id, VkQueryType &type)
{
    AcquireSRWLockShared(&device->sync_lock);
    VkQueryPool pool = handle ? find_query_pool(device, handle) : VK_NULL_HANDLE;
    const bool valid = pool && query_range(pool, first, count);
    if (valid) {
        id = pool->id;
        type = pool->type;
    }
    ReleaseSRWLockShared(&device->sync_lock);
    return valid;
}

static VkRecordedCommand *record_query_command(VkCommandBuffer buffer,
    osvgpu_recorded_command_type type, VkQueryPool pool, uint64_t id,
    uint32_t first, uint32_t count)
{
    auto *command = allocate_recorded_command(buffer, type);
    if (!command) return nullptr;
    command->query_pool = pool;
    command->query_pool_id = id;
    command->query_first = first;
    command->query_count = count;
    return command;
}

static VKAPI_ATTR void VKAPI_CALL cmd_reset_query_pool(VkCommandBuffer buffer,
    VkQueryPool pool, uint32_t first, uint32_t count)
{
    uint64_t id = 0;
    VkQueryType type{};
    if (!command_buffer_recording(buffer) || !graphics_enabled(buffer->owner) ||
        buffer->graphics_target ||
        !owned_query_range(buffer->owner, pool, first, count, id, type) ||
        (buffer->query_pool == pool && buffer->query_index >= first &&
            buffer->query_index - first < count)) {
        reject_recording(buffer);
        return;
    }
    record_query_command(buffer, osvgpu_recorded_command_type::reset_query_pool,
        pool, id, first, count);
}

static VKAPI_ATTR void VKAPI_CALL cmd_begin_query(VkCommandBuffer buffer,
    VkQueryPool pool, uint32_t query, VkQueryControlFlags flags)
{
    uint64_t id = 0;
    VkQueryType type{};
    const uint32_t views = buffer && buffer->graphics_view_mask ?
        static_cast<uint32_t>(__builtin_popcount(buffer->graphics_view_mask)) : 1;
    // occlusionQueryPrecise is not supported, so no flag is valid.
    if (!command_buffer_recording(buffer) || !graphics_enabled(buffer->owner) ||
        flags || buffer->query_pool ||
        !owned_query_range(buffer->owner, pool, query, views, id, type) ||
        type != VK_QUERY_TYPE_OCCLUSION) {
        reject_recording(buffer);
        return;
    }
    if (!record_query_command(buffer, osvgpu_recorded_command_type::begin_query,
            pool, id, query, views))
        return;
    buffer->query_pool = pool;
    buffer->query_index = query;
    buffer->query_render_target = buffer->graphics_target;
    buffer->query_saw_work = false;
}

static VKAPI_ATTR void VKAPI_CALL cmd_end_query(VkCommandBuffer buffer,
    VkQueryPool pool, uint32_t query)
{
    uint64_t id = 0;
    VkQueryType type{};
    const uint32_t views = buffer && buffer->graphics_view_mask ?
        static_cast<uint32_t>(__builtin_popcount(buffer->graphics_view_mask)) : 1;
    // The query must end in the scope (render pass or not) it began in.
    if (!command_buffer_recording(buffer) || !pool || buffer->query_pool != pool ||
        buffer->query_index != query ||
        buffer->query_render_target != buffer->graphics_target ||
        (buffer->query_saw_work && !buffer->owner->transfer->backend.occlusion) ||
        !owned_query_range(buffer->owner, pool, query, views, id, type)) {
        reject_recording(buffer);
        return;
    }
    if (record_query_command(buffer, osvgpu_recorded_command_type::end_query,
            pool, id, query, views))
        buffer->query_pool = VK_NULL_HANDLE;
}

static bool query_command(const VkRecordedCommand &command)
{
    return command.type == osvgpu_recorded_command_type::reset_query_pool ||
        command.type == osvgpu_recorded_command_type::begin_query ||
        command.type == osvgpu_recorded_command_type::end_query ||
        command.type == osvgpu_recorded_command_type::write_timestamp;
}

// Caller holds sync_lock.
static VkQueryPool recorded_query_pool(VkDevice device,
    const VkRecordedCommand &command)
{
    VkQueryPool pool = find_query_pool(device, command.query_pool);
    return pool && pool->id == command.query_pool_id &&
        query_range(pool, command.query_first, command.query_count) ?
        pool : VK_NULL_HANDLE;
}

#include "timestamp_query.inc"

static NTSTATUS execute_query_command(VkDevice device, osvgpu_submission &submission,
    const VkRecordedCommand &command)
{
    if (command.type == osvgpu_recorded_command_type::write_timestamp)
        return execute_write_timestamp(device, command);
    AcquireSRWLockExclusive(&device->sync_lock);
    VkQueryPool pool = recorded_query_pool(device, command);
    if (pool) {
        const osvgpu_query_state state =
            command.type == osvgpu_recorded_command_type::reset_query_pool ?
                osvgpu_query_state::reset :
            command.type == osvgpu_recorded_command_type::begin_query ?
                osvgpu_query_state::active : osvgpu_query_state::available;
        if (state == osvgpu_query_state::active) {
            submission.active_query = pool;
            submission.occlusion_count = command.query_count;
            std::memset(submission.occlusion_samples, 0, sizeof(submission.occlusion_samples));
        } else if (state == osvgpu_query_state::available) {
            submission.active_query = VK_NULL_HANDLE;
        }
        for (uint32_t i = 0; i < command.query_count; ++i)
            pool->slots[command.query_first + i] = {
                state == osvgpu_query_state::available ? submission.occlusion_samples[i] : 0, state};
        WakeAllConditionVariable(&device->sync_changed);
    }
    ReleaseSRWLockExclusive(&device->sync_lock);
    return pool ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}

// The driver renders whole framebuffers, so no render area is better aligned
// than another.
static VKAPI_ATTR void VKAPI_CALL get_render_area_granularity(VkDevice,
    VkRenderPass, VkExtent2D *granularity)
{
    if (granularity) *granularity = {1, 1};
}

static PFN_vkVoidFunction event_query_proc_addr(const char *name)
{
#define EVENT_QUERY_PROC(vk_name, function) \
    if (!std::strcmp(name, #vk_name)) return reinterpret_cast<PFN_vkVoidFunction>(function)
    EVENT_QUERY_PROC(vkCmdSetEvent, cmd_set_event);
    EVENT_QUERY_PROC(vkCmdResetEvent, cmd_reset_event);
    EVENT_QUERY_PROC(vkCmdWaitEvents, cmd_wait_events);
    EVENT_QUERY_PROC(vkCreateQueryPool, create_query_pool);
    EVENT_QUERY_PROC(vkDestroyQueryPool, destroy_query_pool);
    EVENT_QUERY_PROC(vkGetQueryPoolResults, get_query_pool_results);
    EVENT_QUERY_PROC(vkCmdResetQueryPool, cmd_reset_query_pool);
    EVENT_QUERY_PROC(vkCmdBeginQuery, cmd_begin_query);
    EVENT_QUERY_PROC(vkCmdEndQuery, cmd_end_query);
    EVENT_QUERY_PROC(vkCmdWriteTimestamp, cmd_write_timestamp);
    EVENT_QUERY_PROC(vkGetRenderAreaGranularity, get_render_area_granularity);
#undef EVENT_QUERY_PROC
    return nullptr;
}
