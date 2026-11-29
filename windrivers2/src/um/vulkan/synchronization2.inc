// SPDX-License-Identifier: MIT
// VK_KHR_synchronization2 on the Vulkan 1.0 device. Included by
// osvgpu_vulkan_icd.cpp after vkQueueSubmit. vkCmdPipelineBarrier2 is with the
// barrier recorder and vkCmdSetEvent2, vkCmdResetEvent2 and vkCmdWaitEvents2
// are in vulkan/events2.inc.
//
// Execution model. The queue runs one command at a time and waits for each GPU
// packet before the next command (see the barrier2 recorder), on the caller or
// on the queue worker. A narrower stage mask never needs less than that order,
// so stage masks are checked and then carried out as the whole queue order.
//
// Offered with graphics, like events. The core 1.3 names are not resolved: the
// device reports Vulkan 1.0. vkCmdWriteTimestamp2KHR goes to the timestamp
// queries (vulkan/timestamp_query.inc); without them timestampValidBits is
// zero and every call is refused there.

// The KHR command of VK_AMD_buffer_marker that this extension adds. At most one
// stage; NONE writes as early as the order allows, which is the same place.
static VKAPI_ATTR void VKAPI_CALL cmd_write_buffer_marker2(VkCommandBuffer buffer,
    VkPipelineStageFlags2 stage, VkBuffer destination,
    VkDeviceSize destination_offset, uint32_t marker)
{
    VkPipelineStageFlags legacy = 0;
    if (!command_buffer_recording(buffer) ||
        !buffer->owner->synchronization2_enabled || (stage & (stage - 1)) ||
        !barrier2_stage(stage, legacy)) {
        reject_recording(buffer);
        return;
    }
    cmd_write_buffer_marker(buffer, static_cast<VkPipelineStageFlagBits>(
        legacy ? legacy : static_cast<VkPipelineStageFlags>(
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT)), destination, destination_offset,
        marker);
}

// The KHR form of vkCmdWriteTimestamp: at most one stage, mapped like the
// buffer marker above; NONE writes as early as the order allows.
static VKAPI_ATTR void VKAPI_CALL cmd_write_timestamp2(VkCommandBuffer buffer,
    VkPipelineStageFlags2 stage, VkQueryPool pool, uint32_t query)
{
    VkPipelineStageFlags legacy = 0;
    if (!command_buffer_recording(buffer) ||
        !buffer->owner->synchronization2_enabled || (stage & (stage - 1)) ||
        !barrier2_stage(stage, legacy)) {
        reject_recording(buffer);
        return;
    }
    cmd_write_timestamp(buffer, static_cast<VkPipelineStageFlagBits>(
        legacy ? legacy : static_cast<VkPipelineStageFlags>(
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT)), pool, query);
}

// The VkSubmitInfo form of a vkQueueSubmit2KHR call. vkQueueSubmit copies what
// it keeps, so these live only for the call.
struct osvgpu_submit2_inputs {
    VkSubmitInfo *batches = nullptr;
    VkTimelineSemaphoreSubmitInfo *timeline = nullptr;
    void **storage = nullptr;
    uint32_t count = 0;

    ~osvgpu_submit2_inputs()
    {
        for (uint32_t i = 0; storage && i < count; ++i) std::free(storage[i]);
        std::free(storage);
        std::free(timeline);
        std::free(batches);
    }
};

static bool submit2_semaphore_valid(const VkSemaphoreSubmitInfo &info)
{
    VkPipelineStageFlags legacy = 0;
    // One device: index 0. Every stage the barrier recorder knows is accepted;
    // the signal and the wait order the whole batch.
    return info.sType == VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO && !info.pNext &&
        !info.deviceIndex && barrier2_stage(info.stageMask, legacy);
}

// Whether any of the semaphores is a timeline semaphore of the device.
static bool submit2_names_timeline(VkDevice device,
    const VkSemaphoreSubmitInfo *infos, uint32_t count)
{
    bool timeline = false;
    AcquireSRWLockShared(&device->sync_lock);
    for (uint32_t i = 0; i < count && !timeline; ++i) {
        const auto *semaphore = find_semaphore(device, infos[i].semaphore);
        timeline = semaphore && semaphore->timeline;
    }
    ReleaseSRWLockShared(&device->sync_lock);
    return timeline;
}

// vkQueueSubmit2KHR is vkQueueSubmit with the same ownership, ordering, fence
// and worker rules. A wait blocks every stage of its batch, which satisfies any
// second synchronization scope the application names.
static VKAPI_ATTR VkResult VKAPI_CALL queue_submit2(VkQueue queue, uint32_t count,
    const VkSubmitInfo2 *submits, VkFence fence)
{
    if (!queue || !queue->owner || (count && !submits))
        return VK_ERROR_INITIALIZATION_FAILED;
    if (!count) return queue_submit(queue, 0, nullptr, fence);
    osvgpu_submit2_inputs inputs{};
    inputs.batches = allocate_submit_array<VkSubmitInfo>(count);
    inputs.timeline = allocate_submit_array<VkTimelineSemaphoreSubmitInfo>(count);
    inputs.storage = allocate_submit_array<void *>(count);
    if (!inputs.batches || !inputs.timeline || !inputs.storage)
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    for (uint32_t i = 0; i < count; ++i) {
        inputs.storage[i] = nullptr;
        const VkSubmitInfo2 &source = submits[i];
        const uint32_t waits = source.waitSemaphoreInfoCount;
        const uint32_t commands = source.commandBufferInfoCount;
        const uint32_t signals = source.signalSemaphoreInfoCount;
        // No VkSubmitFlagBits: protected memory is not offered.
        if (source.sType != VK_STRUCTURE_TYPE_SUBMIT_INFO_2 || source.pNext ||
            source.flags || (waits && !source.pWaitSemaphoreInfos) ||
            (commands && !source.pCommandBufferInfos) ||
            (signals && !source.pSignalSemaphoreInfos))
            return VK_ERROR_INITIALIZATION_FAILED;
        // Keeps every size below from wrapping; no submission comes near it.
        constexpr uint32_t limit = 1u << 20;
        if (waits > limit || commands > limit || signals > limit)
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        for (uint32_t j = 0; j < waits; ++j)
            if (!submit2_semaphore_valid(source.pWaitSemaphoreInfos[j]))
                return VK_ERROR_INITIALIZATION_FAILED;
        for (uint32_t j = 0; j < signals; ++j)
            if (!submit2_semaphore_valid(source.pSignalSemaphoreInfos[j]))
                return VK_ERROR_INITIALIZATION_FAILED;
        for (uint32_t j = 0; j < commands; ++j) {
            const VkCommandBufferSubmitInfo &command = source.pCommandBufferInfos[j];
            // A device mask of zero is every device of the group: this one.
            if (command.sType != VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO ||
                command.pNext || command.deviceMask > 1)
                return VK_ERROR_INITIALIZATION_FAILED;
        }
        // One block per batch: 8-byte items first.
        const size_t semaphores = static_cast<size_t>(waits) + signals;
        const size_t bytes = semaphores * (sizeof(VkSemaphore) + sizeof(uint64_t)) +
            commands * sizeof(VkCommandBuffer) + waits * sizeof(VkPipelineStageFlags);
        auto *block = static_cast<uint8_t *>(std::malloc(bytes ? bytes : 1));
        if (!block) return VK_ERROR_OUT_OF_HOST_MEMORY;
        inputs.storage[i] = block;
        inputs.count = i + 1;
        auto *handles = reinterpret_cast<VkSemaphore *>(block);
        auto *values = reinterpret_cast<uint64_t *>(handles + semaphores);
        auto *buffers = reinterpret_cast<VkCommandBuffer *>(values + semaphores);
        auto *stages = reinterpret_cast<VkPipelineStageFlags *>(buffers + commands);
        for (uint32_t j = 0; j < waits; ++j) {
            handles[j] = source.pWaitSemaphoreInfos[j].semaphore;
            values[j] = source.pWaitSemaphoreInfos[j].value;
            stages[j] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        }
        for (uint32_t j = 0; j < signals; ++j) {
            handles[waits + j] = source.pSignalSemaphoreInfos[j].semaphore;
            values[waits + j] = source.pSignalSemaphoreInfos[j].value;
        }
        for (uint32_t j = 0; j < commands; ++j)
            buffers[j] = source.pCommandBufferInfos[j].commandBuffer;
        VkSubmitInfo &batch = inputs.batches[i];
        batch = {};
        batch.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        batch.waitSemaphoreCount = waits;
        batch.pWaitSemaphores = waits ? handles : nullptr;
        batch.pWaitDstStageMask = waits ? stages : nullptr;
        batch.commandBufferCount = commands;
        batch.pCommandBuffers = commands ? buffers : nullptr;
        batch.signalSemaphoreCount = signals;
        batch.pSignalSemaphores = signals ? handles + waits : nullptr;
        // Binary semaphores ignore their values, and vkQueueSubmit takes none
        // for a batch without a timeline semaphore.
        if (submit2_names_timeline(queue->owner, source.pWaitSemaphoreInfos, waits) ||
            submit2_names_timeline(queue->owner, source.pSignalSemaphoreInfos, signals)) {
            VkTimelineSemaphoreSubmitInfo &timeline = inputs.timeline[i];
            timeline = {};
            timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
            timeline.waitSemaphoreValueCount = waits;
            timeline.pWaitSemaphoreValues = waits ? values : nullptr;
            timeline.signalSemaphoreValueCount = signals;
            timeline.pSignalSemaphoreValues = signals ? values + waits : nullptr;
            batch.pNext = &timeline;
        }
    }
    return queue_submit(queue, count, inputs.batches, fence);
}

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_queue_submit2(
    VkQueue queue, uint32_t count, const VkSubmitInfo2 *submits, VkFence fence)
{
    return queue_submit2(queue, count, submits, fence);
}
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_queue_submit2_khr(
    VkQueue queue, uint32_t count, const VkSubmitInfo2KHR *submits, VkFence fence)
{
    return queue_submit2(queue, count, submits, fence);
}
#endif

// The recording fixture reports its own profile's features.
#if defined(_WIN32) && !defined(OSVGPU_RECORDING_FIXTURE)
// The feature is mandatory for the extension, so it is reported where the
// extension is offered.
static void report_synchronization2_features(VkPhysicalDevice physical, void *next)
{
    for (auto *chain = static_cast<VkBaseOutStructure *>(next); chain;
         chain = chain->pNext)
        if (chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES)
            reinterpret_cast<VkPhysicalDeviceSynchronization2Features *>(chain)->
                synchronization2 = physical_graphics_enabled(physical) ? VK_TRUE : VK_FALSE;
}
#endif

static PFN_vkVoidFunction synchronization2_command(const char *name)
{
#define SYNC2_PROC(vk_name, function) \
    if (!std::strcmp(name, #vk_name)) return reinterpret_cast<PFN_vkVoidFunction>(function)
    SYNC2_PROC(vkCmdPipelineBarrier2KHR, cmd_pipeline_barrier2);
    SYNC2_PROC(vkCmdSetEvent2KHR, cmd_set_event2);
    SYNC2_PROC(vkCmdResetEvent2KHR, cmd_reset_event2);
    SYNC2_PROC(vkCmdWaitEvents2KHR, cmd_wait_events2);
    SYNC2_PROC(vkCmdWriteTimestamp2KHR, cmd_write_timestamp2);
    SYNC2_PROC(vkQueueSubmit2KHR, queue_submit2);
#undef SYNC2_PROC
    return nullptr;
}

static PFN_vkVoidFunction synchronization2_device_proc(VkDevice device,
    const char *name)
{
    if (!device->synchronization2_enabled) return nullptr;
    if (device->buffer_marker_enabled &&
        !std::strcmp(name, "vkCmdWriteBufferMarker2AMD"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_write_buffer_marker2);
    return synchronization2_command(name);
}

// As host_query_reset_instance_proc.
static PFN_vkVoidFunction synchronization2_instance_proc(VkInstance instance,
    const char *name)
{
    PFN_vkVoidFunction command =
        !std::strcmp(name, "vkCmdWriteBufferMarker2AMD") ?
            reinterpret_cast<PFN_vkVoidFunction>(cmd_write_buffer_marker2) :
            synchronization2_command(name);
    if (!command ||
        !device_extension_dependencies_met(instance, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME))
        return nullptr;
#if defined(OSVGPU_WDDM_FIXTURE) || defined(OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY)
    discovery_lock_guard guard(instance->discovery_lock);
    if (discover_instance_adapters(instance) == VK_SUCCESS)
        for (uint32_t i = 0; i < instance->physical_count; ++i) {
            auto *physical = instance->physical_devices[i];
            if (physical->seen_generation == instance->adapter_generation &&
                physical_graphics_enabled(physical))
                return command;
        }
#else
    (void)instance;
#endif
    return nullptr;
}
