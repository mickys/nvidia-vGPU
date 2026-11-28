// SPDX-License-Identifier: MIT
// State of the private synchronization2 event commands (vulkan/events2.inc),
// and the rule for which vkCmdWaitEvents or vkCmdWaitEvents2 an event's signal
// satisfies. Compiled into fixtures only. Included by osvgpu_vulkan_icd.cpp.
#ifdef OSVGPU_WDDM_FIXTURE

// An immutable copy of one VkDependencyInfo with no pNext chains and no flags,
// in one allocation. The record that holds it and every event that the record
// signaled share it. An event can outlive the command buffer and its pool, so
// the storage comes from the device's allocator.
struct osvgpu_dependency2 {
    std::atomic<uint32_t> references;
    VkAllocationCallbacks allocator;
    uint32_t memory_count, buffer_count, image_count;
    VkMemoryBarrier2 *memory;
    VkBufferMemoryBarrier2 *buffers;
    VkImageMemoryBarrier2 *images;
};
static_assert(!(sizeof(osvgpu_dependency2) % alignof(VkMemoryBarrier2)) &&
    !(sizeof(VkMemoryBarrier2) % alignof(VkBufferMemoryBarrier2)) &&
    !(sizeof(VkBufferMemoryBarrier2) % alignof(VkImageMemoryBarrier2)),
    "the barrier arrays follow the header without padding");

// What signaled a signaled event. It means nothing while the event is not.
enum class osvgpu_event_signal : uint8_t { host, command, dependency2 };

static osvgpu_dependency2 *create_dependency2(const VkAllocationCallbacks &allocator,
    const VkDependencyInfo &info)
{
    const size_t memory = info.memoryBarrierCount * sizeof(VkMemoryBarrier2);
    const size_t buffers = info.bufferMemoryBarrierCount * sizeof(VkBufferMemoryBarrier2);
    const size_t images = info.imageMemoryBarrierCount * sizeof(VkImageMemoryBarrier2);
    const size_t bytes = sizeof(osvgpu_dependency2) + memory + buffers + images;
    void *storage = allocator.pfnAllocation ?
        allocator.pfnAllocation(allocator.pUserData, bytes, alignof(osvgpu_dependency2),
            VK_SYSTEM_ALLOCATION_SCOPE_DEVICE) : std::malloc(bytes);
    if (!storage) return nullptr;
    auto *out = new (storage) osvgpu_dependency2{};
    out->references = 1;
    out->allocator = allocator;
    out->memory_count = info.memoryBarrierCount;
    out->buffer_count = info.bufferMemoryBarrierCount;
    out->image_count = info.imageMemoryBarrierCount;
    auto *at = reinterpret_cast<unsigned char *>(out + 1);
    out->memory = reinterpret_cast<VkMemoryBarrier2 *>(at);
    if (memory) std::memcpy(at, info.pMemoryBarriers, memory);
    at += memory;
    out->buffers = reinterpret_cast<VkBufferMemoryBarrier2 *>(at);
    if (buffers) std::memcpy(at, info.pBufferMemoryBarriers, buffers);
    at += buffers;
    out->images = reinterpret_cast<VkImageMemoryBarrier2 *>(at);
    if (images) std::memcpy(at, info.pImageMemoryBarriers, images);
    return out;
}

static osvgpu_dependency2 *retain_dependency2(osvgpu_dependency2 *dependency)
{
    if (dependency) ++dependency->references;
    return dependency;
}

// May run an application free callback: never call it with a device lock held.
static void release_dependency2(osvgpu_dependency2 *dependency)
{
    if (!dependency || --dependency->references) return;
    const VkAllocationCallbacks allocator = dependency->allocator;
    dependency->~osvgpu_dependency2();
    if (allocator.pfnFree) allocator.pfnFree(allocator.pUserData, dependency);
    else std::free(dependency);
}

// VUID-vkCmdWaitEvents2-pEvents-10788: every member of every barrier, in order.
// The structures have padding, so the members are compared one by one.
static bool dependency2_equal(const osvgpu_dependency2 &a, const osvgpu_dependency2 &b)
{
    if (a.memory_count != b.memory_count || a.buffer_count != b.buffer_count ||
        a.image_count != b.image_count) return false;
    const auto scopes = [](const auto &x, const auto &y) {
        return x.srcStageMask == y.srcStageMask && x.srcAccessMask == y.srcAccessMask &&
            x.dstStageMask == y.dstStageMask && x.dstAccessMask == y.dstAccessMask;
    };
    const auto families = [](const auto &x, const auto &y) {
        return x.srcQueueFamilyIndex == y.srcQueueFamilyIndex &&
            x.dstQueueFamilyIndex == y.dstQueueFamilyIndex;
    };
    for (uint32_t i = 0; i < a.memory_count; ++i)
        if (!scopes(a.memory[i], b.memory[i])) return false;
    for (uint32_t i = 0; i < a.buffer_count; ++i) {
        const auto &x = a.buffers[i], &y = b.buffers[i];
        if (!scopes(x, y) || !families(x, y) || x.buffer != y.buffer ||
            x.offset != y.offset || x.size != y.size) return false;
    }
    for (uint32_t i = 0; i < a.image_count; ++i) {
        const auto &x = a.images[i], &y = b.images[i];
        const auto &r = x.subresourceRange, &s = y.subresourceRange;
        if (!scopes(x, y) || !families(x, y) || x.image != y.image ||
            x.oldLayout != y.oldLayout || x.newLayout != y.newLayout ||
            r.aspectMask != s.aspectMask || r.baseMipLevel != s.baseMipLevel ||
            r.levelCount != s.levelCount || r.baseArrayLayer != s.baseArrayLayer ||
            r.layerCount != s.layerCount) return false;
    }
    return true;
}

// Calls fn(srcStageMask, dstStageMask) for each barrier until it returns true.
template <class F>
static bool any_barrier2_scope(const VkMemoryBarrier2 *memory, uint32_t memory_count,
    const VkBufferMemoryBarrier2 *buffers, uint32_t buffer_count,
    const VkImageMemoryBarrier2 *images, uint32_t image_count, F fn)
{
    for (uint32_t i = 0; i < memory_count; ++i)
        if (fn(memory[i].srcStageMask, memory[i].dstStageMask)) return true;
    for (uint32_t i = 0; i < buffer_count; ++i)
        if (fn(buffers[i].srcStageMask, buffers[i].dstStageMask)) return true;
    for (uint32_t i = 0; i < image_count; ++i)
        if (fn(images[i].srcStageMask, images[i].dstStageMask)) return true;
    return false;
}

// Whether a wait may consume a signal. "waited" is the wait's dependency for
// this event, or null for vkCmdWaitEvents.
static bool event_wait_admits(osvgpu_event_signal signal,
    const osvgpu_dependency2 *signaled, const osvgpu_dependency2 *waited)
{
    // VUID-vkCmdWaitEvents-pEvents-03847.
    if (!waited) return signal != osvgpu_event_signal::dependency2;
    switch (signal) {
    case osvgpu_event_signal::dependency2:
        return signaled && dependency2_equal(*signaled, *waited);
    case osvgpu_event_signal::host:
        // VUID-vkCmdWaitEvents2-pEvents-03839: only host operations in the
        // first scope. VUID 03841 follows: any other source stage needs a
        // vkCmdSetEvent2.
        return !any_barrier2_scope(waited->memory, waited->memory_count, waited->buffers,
            waited->buffer_count, waited->images, waited->image_count,
            [](VkPipelineStageFlags2 src, VkPipelineStageFlags2) {
                return (src & ~VK_PIPELINE_STAGE_2_HOST_BIT) != 0;
            });
    default:
        // VUID-vkCmdWaitEvents2-pEvents-03837: signaled by vkCmdSetEvent.
        return false;
    }
}
#endif
