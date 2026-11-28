// SPDX-License-Identifier: MIT
// vkCmdSetEvent2, vkCmdResetEvent2 and vkCmdWaitEvents2. Private fixture entry
// points only: synchronization2 stays unexposed. Included by
// osvgpu_vulkan_icd.cpp after the barrier2 recorder and
// vulkan/events_queries.inc, whose event records, queue planning, pinning and
// execution these use.
//
// Execution model. A set, reset or wait changes or reads the event's state on
// the submitting thread, in queue order. Each earlier GPU packet has finished
// by then (see the barrier2 recorder), so every first synchronization scope is
// complete when the event is signaled, and nothing of a second scope starts
// before the wait returns. A queue that stops waiting per packet must give the
// set a real GPU signal operation and the wait a real GPU wait.
//
// A set records one node with a copy of its dependency. A wait records one node
// with its events and dependency copies, then one barrier node for each barrier
// of each dependency, so that scopes are never merged.
//
// Image layout transitions. vk.xml and the specification put those of a
// vkCmdSetEvent2 dependency in that command's own scopes, so they belong to the
// signal: a set that takes effect makes them, once, however many waits follow,
// and a set of a signaled event makes none. A host signal has no such command,
// so there the vkCmdWaitEvents2 makes the transitions of its dependency. Both
// are planned with the event state (validate_event_command); the barrier nodes
// of a wait make none.
#ifdef OSVGPU_WDDM_FIXTURE

// VUID-vkCmdSetEvent2-srcStageMask-09391 and dstStageMask-09392.
static bool dependency_info_names_host(const VkDependencyInfo &info)
{
    return any_barrier2_scope(info.pMemoryBarriers, info.memoryBarrierCount,
        info.pBufferMemoryBarriers, info.bufferMemoryBarrierCount,
        info.pImageMemoryBarriers, info.imageMemoryBarrierCount,
        [](VkPipelineStageFlags2 src, VkPipelineStageFlags2 dst) {
            return ((src | dst) & VK_PIPELINE_STAGE_2_HOST_BIT) != 0;
        });
}

static uint32_t barrier2_total(const VkDependencyInfo &info)
{
    return info.memoryBarrierCount + info.bufferMemoryBarrierCount +
        info.imageMemoryBarrierCount;
}

// False where the command must not be recorded. An already invalid or null
// buffer is left as it is.
static bool event2_recording(VkCommandBuffer cb)
{
    return command_buffer_recording(cb) && !cb->bad_command;
}

static void cmd_set_event2_fixture(VkCommandBuffer cb, VkEvent event,
    const VkDependencyInfo *info)
{
    if (!event2_recording(cb) ||
        !admit_command(cb, osvgpu_command_class::outside_pass)) return;
    // No dependency flag is supported (VUID-vkCmdSetEvent2-dependencyFlags-03825
    // also allows an asymmetric event, which needs maintenance9).
    if (!graphics_enabled(cb->owner) || cb->graphics_target ||
        !barrier2_dependency_well_formed(cb, info, 0) ||
        dependency_info_names_host(*info) || !owned_event(cb->owner, event)) {
        reject_recording(cb);
        return;
    }
    // The same profile checks as a barrier, with nothing recorded.
    if (!lower_barrier2_dependency(cb, info, barrier2_total(*info), true)) return;
    osvgpu_dependency2 *dependency = create_dependency2(
        effective_pipeline_cache_allocator(cb->owner, nullptr), *info);
    if (!dependency) {
        cb->bad_command = true;
        cb->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        return;
    }
    auto *command = allocate_recorded_command(cb, osvgpu_recorded_command_type::set_event);
    if (!command) {
        release_dependency2(dependency);
        return;
    }
    command->event = event;
    command->dependency2 = dependency;
}

static void cmd_reset_event2_fixture(VkCommandBuffer cb, VkEvent event,
    VkPipelineStageFlags2 stage)
{
    if (!event2_recording(cb)) return;
    VkPipelineStageFlags legacy = 0;
    // The stage rule of vkCmdResetEvent, which is also "not HOST"
    // (VUID-vkCmdResetEvent2-stageMask-03830). synchronization2 allows NONE.
    if (!graphics_enabled(cb->owner) || cb->graphics_target ||
        !barrier2_stage(stage, legacy) ||
        (legacy && !graphics_queue_stage_mask(cb->owner, legacy, false)) ||
        !owned_event(cb->owner, event)) {
        reject_recording(cb);
        return;
    }
    auto *command = allocate_recorded_command(cb, osvgpu_recorded_command_type::reset_event);
    if (!command) return;
    command->event = event;
    command->event_stage = legacy;
    command->src_stage2 = stage;
}

static void cmd_wait_events2_fixture(VkCommandBuffer cb, uint32_t count,
    const VkEvent *events, const VkDependencyInfo *infos)
{
    if (!event2_recording(cb) ||
        !admit_command(cb, osvgpu_command_class::synchronization)) return;
    bool valid = graphics_enabled(cb->owner) && count && events && infos &&
        count <= SIZE_MAX / sizeof(VkDependencyInfo);
    // As for vkCmdWaitEvents, a wait inside a render pass takes no barriers.
    const bool in_pass = valid && (cb->graphics_target || in_render_scope(cb->draw_state));
    for (uint32_t i = 0; valid && i < count; ++i)
        valid = owned_event(cb->owner, events[i]) &&
            // VUID-vkCmdWaitEvents2-dependencyFlags-10394 forbids BY_REGION.
            barrier2_dependency_well_formed(cb, &infos[i], 0) &&
            !(in_pass && barrier2_total(infos[i]));
    if (!valid) {
        reject_recording(cb);
        return;
    }
    VkRecordedCommand *tail = cb->commands;
    while (tail && tail->next) tail = tail->next;
    auto *command = allocate_recorded_command(cb, osvgpu_recorded_command_type::wait_events);
    if (!command) return;
    command->wait_events = static_cast<VkEvent *>(allocate_command_storage(cb->pool,
        static_cast<size_t>(count) * sizeof(VkEvent), alignof(VkEvent)));
    auto **dependencies = command->wait_events ?
        static_cast<osvgpu_dependency2 **>(allocate_command_storage(cb->pool,
            static_cast<size_t>(count) * sizeof(osvgpu_dependency2 *),
            alignof(osvgpu_dependency2 *))) : nullptr;
    bool complete = dependencies != nullptr;
    if (complete) {
        std::memcpy(command->wait_events, events,
            static_cast<size_t>(count) * sizeof(VkEvent));
        std::memset(dependencies, 0,
            static_cast<size_t>(count) * sizeof(osvgpu_dependency2 *));
        command->wait_event_count = count;
        command->wait_dependencies2 = dependencies;
        const VkAllocationCallbacks allocator =
            effective_pipeline_cache_allocator(cb->owner, nullptr);
        for (uint32_t i = 0; complete && i < count; ++i)
            complete = (dependencies[i] = create_dependency2(allocator, infos[i])) != nullptr;
    }
    if (!complete) {
        cb->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        rollback_barrier2_recording(cb, tail);
        return;
    }
    // A profile refusal or a failed allocation in any dependency drops the
    // whole command, the wait node included.
    for (uint32_t i = 0; i < count; ++i)
        if (!lower_barrier2_dependency(cb, &infos[i], barrier2_total(infos[i]), false)) {
            rollback_barrier2_recording(cb, tail);
            return;
        }
    // The wait node plans any transition (see above).
    for (auto *barrier = command->next; barrier; barrier = barrier->next)
        barrier->barrier2_no_layout_transition = true;
}

// Submit-time and pinning helpers. The caller holds sync_lock.
static bool dependency2_resources_live(VkDevice device, const osvgpu_dependency2 &dependency)
{
    for (uint32_t i = 0; i < dependency.buffer_count; ++i) {
        VkBuffer b = dependency.buffers[i].buffer;
        if (!b || b->owner != device || !b->live || b->destroy_requested ||
            !b->memory || b->memory->freed || !b->allocation) return false;
    }
    for (uint32_t i = 0; i < dependency.image_count; ++i) {
        VkImage image = dependency.images[i].image;
        if (!image || image->owner != device || !image->live || !image->storage ||
            !image->storage->allocation) return false;
    }
    return true;
}

extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_set_event2(
    VkCommandBuffer cb, VkEvent event, const VkDependencyInfo *info)
{ cmd_set_event2_fixture(cb, event, info); }
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_set_event2_khr(
    VkCommandBuffer cb, VkEvent event, const VkDependencyInfoKHR *info)
{ cmd_set_event2_fixture(cb, event, info); }
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_reset_event2(
    VkCommandBuffer cb, VkEvent event, VkPipelineStageFlags2 stage)
{ cmd_reset_event2_fixture(cb, event, stage); }
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_reset_event2_khr(
    VkCommandBuffer cb, VkEvent event, VkPipelineStageFlags2KHR stage)
{ cmd_reset_event2_fixture(cb, event, stage); }
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_wait_events2(
    VkCommandBuffer cb, uint32_t count, const VkEvent *events, const VkDependencyInfo *infos)
{ cmd_wait_events2_fixture(cb, count, events, infos); }
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_wait_events2_khr(
    VkCommandBuffer cb, uint32_t count, const VkEvent *events,
    const VkDependencyInfoKHR *infos)
{ cmd_wait_events2_fixture(cb, count, events, infos); }

// Fixture introspection: the comparison that a wait makes, on any two infos.
extern "C" bool osvgpu_vulkan_fixture_dependency2_equal(const VkDependencyInfo *a,
    const VkDependencyInfo *b)
{
    osvgpu_dependency2 *x = create_dependency2({}, *a), *y = create_dependency2({}, *b);
    const bool equal = x && y && dependency2_equal(*x, *y);
    release_dependency2(x);
    release_dependency2(y);
    return equal;
}
// All records of the buffer, of any type.
extern "C" uint32_t osvgpu_vulkan_fixture_record_count(VkCommandBuffer cb)
{
    uint32_t count = 0;
    for (auto *command = cb ? cb->commands : nullptr; command; command = command->next)
        ++count;
    return count;
}
// Whether the index-th event2 record that holds dependencies (a set2, or element
// "element" of a wait2) holds exactly "expected".
extern "C" bool osvgpu_vulkan_fixture_event2_dependency_matches(VkCommandBuffer cb,
    uint32_t index, uint32_t element, const VkDependencyInfo *expected)
{
    for (auto *command = cb ? cb->commands : nullptr; command; command = command->next) {
        if (!command->dependency2 && !command->wait_dependencies2) continue;
        if (index--) continue;
        const osvgpu_dependency2 *held = command->dependency2;
        if (!held) {
            if (element >= command->wait_event_count) return false;
            held = command->wait_dependencies2[element];
        }
        osvgpu_dependency2 *copy = create_dependency2({}, *expected);
        const bool equal = copy && dependency2_equal(*held, *copy);
        release_dependency2(copy);
        return equal;
    }
    return false;
}
// The exact stage mask of the index-th vkCmdResetEvent2 or vkCmdResetEvent
// record; the latter has none and reports zero.
extern "C" bool osvgpu_vulkan_fixture_event2_reset_stage(VkCommandBuffer cb,
    uint32_t index, VkPipelineStageFlags2 *stage)
{
    for (auto *command = cb ? cb->commands : nullptr; command; command = command->next) {
        if (command->type != osvgpu_recorded_command_type::reset_event) continue;
        if (index--) continue;
        *stage = command->src_stage2;
        return true;
    }
    return false;
}
#endif
