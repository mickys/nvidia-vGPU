// SPDX-License-Identifier: MIT
// Native checks of VK_KHR_synchronization2 on the Vulkan 1.0 device, through a
// Vulkan loader and the installed ICD, on a miniport with the compute and
// graphics profiles.
//
//   test_vulkan_synchronization2.exe <vulkan-1.dll> [--only=<group>] [--icd=<icd.dll>]
//
// --icd as in test_vulkan_compute_sync_native.cpp, whose harness this uses;
// compute.spv must be in the working directory.
//
// The queue runs one command at a time, so most missing execution or memory
// dependencies would not change a result on this driver. What a barrier, a set
// or a wait does that can be seen is its image layout transition: the driver
// accepts a later command on an image only in the layout the earlier ones left.
// Every result is read back from memory after a dependency to the host and a
// fence or idle wait.
//
// Groups:
//   dispatch   the extension, its feature and which names resolve.
//   barrier2   vkCmdPipelineBarrier2KHR between transfers, compute, indirect
//              reads and the host; image layout transitions.
//   events2    vkCmdSetEvent2KHR, vkCmdResetEvent2KHR and vkCmdWaitEvents2KHR
//              after host and device signals, with their layout transitions,
//              a device-only event, and a set behind long work.
//   submit2    vkQueueSubmit2KHR: command buffer order, binary semaphores, the
//              fence, and a submission that is still pending when it returns.
//   timeline   vkQueueSubmit2KHR with VK_KHR_timeline_semaphore values: a wait
//              submitted before its signal, and mixed with a binary semaphore.
//   marker2    vkCmdWriteBufferMarker2AMD.
//   legacy     what the feature allows in 1.0 commands: empty stage masks.
//   layouts    VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL in a render pass and in
//              barriers, and READ_ONLY_OPTIMAL for a depth image.
#pragma GCC diagnostic ignored "-Wunused-function"
#define OSVGPU_COMPUTE_SYNC_NO_MAIN
#include "test_vulkan_compute_sync_native.cpp"

#define SYNC2_COMMANDS(X) \
    X(vkCmdPipelineBarrier2KHR) X(vkCmdSetEvent2KHR) X(vkCmdResetEvent2KHR) \
    X(vkCmdWaitEvents2KHR) X(vkCmdWriteTimestamp2KHR) X(vkQueueSubmit2KHR)
#define SYNC2_DECLARE(name) static PFN_##name name;
SYNC2_COMMANDS(SYNC2_DECLARE)
SYNC2_DECLARE(vkCmdWriteBufferMarker2AMD)
#define LAYOUT_COMMANDS(X) \
    X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateRenderPass) \
    X(vkDestroyRenderPass) X(vkCreateFramebuffer) X(vkDestroyFramebuffer) \
    X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdClearDepthStencilImage)
LAYOUT_COMMANDS(SYNC2_DECLARE)
#undef SYNC2_DECLARE

static const char *const CORE_NAMES[] = {"vkCmdPipelineBarrier2", "vkCmdSetEvent2",
    "vkCmdResetEvent2", "vkCmdWaitEvents2", "vkCmdWriteTimestamp2", "vkQueueSubmit2"};

typedef VkPipelineStageFlags2 Stage2;
typedef VkAccessFlags2 Access2;
static const Stage2 COPY = VK_PIPELINE_STAGE_2_COPY_BIT;
static const Stage2 CLEAR = VK_PIPELINE_STAGE_2_CLEAR_BIT;
static const Stage2 ALL_TRANSFER = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
static const Stage2 COMPUTE = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
static const Stage2 HOST = VK_PIPELINE_STAGE_2_HOST_BIT;
static const Stage2 EVERY = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
static const Stage2 NOTHING = VK_PIPELINE_STAGE_2_NONE;
static const Access2 TRANSFER_WRITE = VK_ACCESS_2_TRANSFER_WRITE_BIT;
static const Access2 TRANSFER_READ = VK_ACCESS_2_TRANSFER_READ_BIT;
static const Access2 STORE_WRITE = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
static const Access2 HOST_READ = VK_ACCESS_2_HOST_READ_BIT;
static const Access2 HOST_WRITE = VK_ACCESS_2_HOST_WRITE_BIT;

static VkMemoryBarrier2 memory2(Stage2 from, Access2 written, Stage2 to, Access2 read)
{
    VkMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    barrier.srcStageMask = from;
    barrier.srcAccessMask = written;
    barrier.dstStageMask = to;
    barrier.dstAccessMask = read;
    return barrier;
}

static VkBufferMemoryBarrier2 buffer2(const Buffer &buffer, Stage2 from, Access2 written,
    Stage2 to, Access2 read)
{
    VkBufferMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    barrier.srcStageMask = from;
    barrier.srcAccessMask = written;
    barrier.dstStageMask = to;
    barrier.dstAccessMask = read;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer = buffer.buffer;
    barrier.size = VK_WHOLE_SIZE;
    return barrier;
}

static VkImageMemoryBarrier2 image2(VkImage image, VkImageLayout before, VkImageLayout after,
    Stage2 from, Access2 written, Stage2 to, Access2 read,
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT)
{
    VkImageMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    barrier.srcStageMask = from;
    barrier.srcAccessMask = written;
    barrier.dstStageMask = to;
    barrier.dstAccessMask = read;
    barrier.oldLayout = before;
    barrier.newLayout = after;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {aspect, 0, 1, 0, 1};
    return barrier;
}

// A VkDependencyInfo over arrays that outlive it.
struct Dependency {
    VkMemoryBarrier2 memory{};
    VkBufferMemoryBarrier2 buffer{};
    VkImageMemoryBarrier2 image{};
    VkDependencyInfo info{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    Dependency() = default;
    Dependency(const Dependency &) = delete;
    Dependency &with(const VkMemoryBarrier2 &value)
    {
        memory = value;
        info.memoryBarrierCount = 1;
        info.pMemoryBarriers = &memory;
        return *this;
    }
    Dependency &with(const VkBufferMemoryBarrier2 &value)
    {
        buffer = value;
        info.bufferMemoryBarrierCount = 1;
        info.pBufferMemoryBarriers = &buffer;
        return *this;
    }
    Dependency &with(const VkImageMemoryBarrier2 &value)
    {
        image = value;
        info.imageMemoryBarrierCount = 1;
        info.pImageMemoryBarriers = &image;
        return *this;
    }
};

template <class T> static void barrier2(VkCommandBuffer cb, const T &barrier,
    VkDependencyFlags flags = 0)
{
    Dependency dependency;
    dependency.with(barrier).info.dependencyFlags = flags;
    vkCmdPipelineBarrier2KHR(cb, &dependency.info);
}

static void to_host(VkCommandBuffer cb)
{
    barrier2(cb, memory2(ALL_TRANSFER | COMPUTE, TRANSFER_WRITE | STORE_WRITE, HOST,
        HOST_READ));
}

static void end_for_host(VkCommandBuffer cb)
{
    to_host(cb);
    OK(vkEndCommandBuffer(cb));
}

static VkSemaphore create_semaphore(Env &env)
{
    VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore semaphore = VK_NULL_HANDLE;
    OK(vkCreateSemaphore(env.device, &info, nullptr, &semaphore));
    return semaphore;
}

static VkSemaphoreSubmitInfo semaphore_info(VkSemaphore semaphore, Stage2 stages)
{
    VkSemaphoreSubmitInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    info.semaphore = semaphore;
    info.stageMask = stages;
    return info;
}

static VkCommandBufferSubmitInfo command_info(VkCommandBuffer cb, uint32_t mask = 0)
{
    VkCommandBufferSubmitInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    info.commandBuffer = cb;
    info.deviceMask = mask;
    return info;
}

static VkSubmitInfo2 batch(const VkCommandBufferSubmitInfo *commands, uint32_t count,
    const VkSemaphoreSubmitInfo *wait = nullptr,
    const VkSemaphoreSubmitInfo *signal = nullptr)
{
    VkSubmitInfo2 info{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    info.waitSemaphoreInfoCount = wait ? 1 : 0;
    info.pWaitSemaphoreInfos = wait;
    info.commandBufferInfoCount = count;
    info.pCommandBufferInfos = commands;
    info.signalSemaphoreInfoCount = signal ? 1 : 0;
    info.pSignalSemaphoreInfos = signal;
    return info;
}

static void submit2_and_wait(Env &env, VkCommandBuffer cb)
{
    OK(vkResetFences(env.device, 1, &env.fence));
    const VkCommandBufferSubmitInfo commands = command_info(cb);
    const VkSubmitInfo2 submit = batch(&commands, 1);
    OK(vkQueueSubmit2KHR(env.queue, 1, &submit, env.fence));
    OK(vkWaitForFences(env.device, 1, &env.fence, VK_TRUE, SECONDS_30));
}

static void clear_buffer(Buffer &buffer)
{
    std::memset(buffer.data, 0, static_cast<size_t>(BYTES));
}

struct Image {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
};

// An image whose format features, format limits and memory the device reports.
static Image create_image(Env &env, VkFormat format, VkImageTiling tiling, uint32_t side,
    VkImageUsageFlags usage, VkFormatFeatureFlags features)
{
    PFN_vkGetPhysicalDeviceFormatProperties format_properties = nullptr;
    PFN_vkGetPhysicalDeviceImageFormatProperties image_properties = nullptr;
    load(format_properties,
        get_instance_proc(env.instance, "vkGetPhysicalDeviceFormatProperties"));
    load(image_properties,
        get_instance_proc(env.instance, "vkGetPhysicalDeviceImageFormatProperties"));
    NEED(format_properties && image_properties);
    VkFormatProperties supported{};
    format_properties(env.physical, format, &supported);
    NEED(((tiling == VK_IMAGE_TILING_LINEAR ? supported.linearTilingFeatures :
        supported.optimalTilingFeatures) & features) == features);
    VkImageFormatProperties limits{};
    OK(image_properties(env.physical, format, VK_IMAGE_TYPE_2D, tiling, usage, 0, &limits));
    NEED(limits.maxExtent.width >= side && limits.maxExtent.height >= side &&
        limits.maxMipLevels >= 1 && limits.maxArrayLayers >= 1 &&
        (limits.sampleCounts & VK_SAMPLE_COUNT_1_BIT));
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {side, side, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = tiling;
    info.usage = usage;
    Image out;
    OK(vkCreateImage(env.device, &info, nullptr, &out.image));
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(env.device, out.image, &requirements);
    NEED(requirements.memoryTypeBits);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = requirements.size;
    while (!(requirements.memoryTypeBits & (1u << allocate.memoryTypeIndex)))
        ++allocate.memoryTypeIndex;
    OK(vkAllocateMemory(env.device, &allocate, nullptr, &out.memory));
    OK(vkBindImageMemory(env.device, out.image, out.memory, 0));
    return out;
}

static void destroy_image(Env &env, Image &image)
{
    vkDestroyImage(env.device, image.image, nullptr);
    vkFreeMemory(env.device, image.memory, nullptr);
    image = {};
}

// A 32 by 32 RGBA8 image is the 4096 bytes of a Buffer.
static Image transfer_image(Env &env)
{
    return create_image(env, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TILING_LINEAR, 32,
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 0);
}

static VkBufferImageCopy whole_image(uint32_t side)
{
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {side, side, 1};
    return region;
}

// ---- barrier2 ----------------------------------------------------------------
static void run_barrier2(Env &env)
{
    unsigned before = failures;
    // A fill, read by a copy, whose result a second fill and copy replace.
    clear_buffer(env.third);
    VkCommandBuffer cb = begin_transfer(env);
    vkCmdFillBuffer(cb, env.second.buffer, 0, BYTES, 0x11223344u);
    barrier2(cb, memory2(CLEAR, TRANSFER_WRITE, COPY, TRANSFER_READ));
    copy_all(cb, env.second, env.third);
    // Write after write, then the host.
    barrier2(cb, buffer2(env.third, COPY, TRANSFER_WRITE, CLEAR, TRANSFER_WRITE));
    vkCmdFillBuffer(cb, env.third.buffer, 0, 1024, 0x55667788u);
    barrier2(cb, buffer2(env.third, ALL_TRANSFER, TRANSFER_WRITE, HOST, HOST_READ));
    OK(vkEndCommandBuffer(cb));
    submit2_and_wait(env, cb);
    unsigned wrong = 0;
    for (VkDeviceSize i = 0; i < BYTES; i += 4)
        wrong += word(env.third, i) != (i < 1024 ? 0x55667788u : 0x11223344u);
    EXPECT(wrong == 0);
    passed("barrier2", "transfer-chain", before);
    // A shader store read by a transfer.
    before = failures;
    std::memset(env.tail.data, 0xa5, static_cast<size_t>(BYTES));
    clear_buffer(env.third);
    cb = begin(env);
    bind(env, cb, TAIL);
    vkCmdDispatch(cb, 1, 1, 1);
    barrier2(cb, buffer2(env.tail, COMPUTE, STORE_WRITE, COPY, TRANSFER_READ));
    copy_all(cb, env.tail, env.third);
    end_for_host(cb);
    submit2_and_wait(env, cb);
    EXPECT(word(env.third, STORE) == RAN && word(env.third, 0) == POISON);
    passed("barrier2", "compute-to-transfer", before);
    // Indirect arguments written by a transfer.
    before = failures;
    poison_marker(env);
    put(env.source, 0, 1, 1, 1);
    std::memset(env.args.data, 0, static_cast<size_t>(BYTES));
    cb = begin(env);
    const VkBufferCopy arguments{0, ARGS, 12};
    vkCmdCopyBuffer(cb, env.source.buffer, env.args.buffer, 1, &arguments);
    barrier2(cb, buffer2(env.args, COPY, TRANSFER_WRITE,
        VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT));
    bind(env, cb, MARKER);
    vkCmdDispatchIndirect(cb, env.args.buffer, ARGS);
    end_for_host(cb);
    submit2_and_wait(env, cb);
    report("barrier2", "transfer-to-indirect", marker_ran(env), true);
    // Layout transitions, from nothing, in a primary and in a secondary. The
    // driver accepts each copy only in the layout it names.
    before = failures;
    Image image = transfer_image(env);
    pattern(env.source, 17);
    clear_buffer(env.third);
    const VkBufferImageCopy region = whole_image(32);
    VkCommandBuffer secondary = begin_transfer(env, VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    barrier2(secondary, image2(image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, COPY, TRANSFER_WRITE, COPY, TRANSFER_READ));
    OK(vkEndCommandBuffer(secondary));
    cb = begin_transfer(env);
    barrier2(cb, image2(image.image, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, NOTHING, 0, COPY, TRANSFER_WRITE));
    vkCmdCopyBufferToImage(cb, env.source.buffer, image.image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    vkCmdExecuteCommands(cb, 1, &secondary);
    vkCmdCopyImageToBuffer(cb, image.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        env.third.buffer, 1, &region);
    end_for_host(cb);
    submit2_and_wait(env, cb);
    EXPECT(same(env.source, env.third));
    // The next submission starts in the layout this one left.
    clear_buffer(env.third);
    cb = begin_transfer(env);
    barrier2(cb, image2(image.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_IMAGE_LAYOUT_GENERAL, EVERY, 0, COPY, TRANSFER_READ),
        VK_DEPENDENCY_BY_REGION_BIT);
    vkCmdCopyImageToBuffer(cb, image.image, VK_IMAGE_LAYOUT_GENERAL, env.third.buffer, 1,
        &region);
    end_for_host(cb);
    submit2_and_wait(env, cb);
    EXPECT(same(env.source, env.third));
    passed("barrier2", "image-layouts", before);
    // A dependency without barriers is valid.
    before = failures;
    pattern(env.source, 23);
    clear_buffer(env.third);
    cb = begin_transfer(env);
    VkDependencyInfo empty{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    vkCmdPipelineBarrier2KHR(cb, &empty);
    copy_all(cb, env.source, env.third);
    end_for_host(cb);
    submit2_and_wait(env, cb);
    EXPECT(same(env.source, env.third));
    passed("barrier2", "empty-dependency", before);
    destroy_image(env, image);
}

// ---- events2 -----------------------------------------------------------------
static VkEvent create_event2(Env &env, VkEventCreateFlags flags)
{
    VkEventCreateInfo info{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
    info.flags = flags;
    VkEvent event = VK_NULL_HANDLE;
    OK(vkCreateEvent(env.device, &info, nullptr, &event));
    return event;
}

static void wait2(VkCommandBuffer cb, VkEvent event, const Dependency &dependency)
{
    vkCmdWaitEvents2KHR(cb, 1, &event, &dependency.info);
}

static void run_events2(Env &env)
{
    const VkEvent first = create_event2(env, 0), second = create_event2(env, 0);
    EXPECT(vkGetEventStatus(env.device, first) == VK_EVENT_RESET);
    unsigned before = failures;
    Dependency host;
    host.with(memory2(HOST, HOST_WRITE, COPY, TRANSFER_READ));
    // Signaled by the host before the submission.
    pattern(env.source, 11);
    clear_buffer(env.third);
    VkCommandBuffer cb = begin_transfer(env);
    wait2(cb, first, host);
    copy_all(cb, env.source, env.third);
    end_for_host(cb);
    OK(vkSetEvent(env.device, first));
    submit2_and_wait(env, cb);
    EXPECT(same(env.source, env.third));
    EXPECT(vkGetEventStatus(env.device, first) == VK_EVENT_SET);
    passed("events2", "host-signal", before);
    // Set and waited for in one command buffer, with the same dependency.
    before = failures;
    OK(vkResetEvent(env.device, first));
    pattern(env.source, 29);
    clear_buffer(env.second);
    clear_buffer(env.third);
    Dependency copied;
    copied.with(buffer2(env.second, COPY, TRANSFER_WRITE, COPY, TRANSFER_READ));
    cb = begin_transfer(env);
    copy_all(cb, env.source, env.second);
    vkCmdSetEvent2KHR(cb, first, &copied.info);
    wait2(cb, first, copied);
    copy_all(cb, env.second, env.third);
    end_for_host(cb);
    submit2_and_wait(env, cb);
    EXPECT(same(env.source, env.third));
    EXPECT(vkGetEventStatus(env.device, first) == VK_EVENT_SET);
    passed("events2", "set-then-wait", before);
    // Set by an earlier submission, waited for in a secondary.
    before = failures;
    OK(vkResetEvent(env.device, first));
    pattern(env.source, 47);
    clear_buffer(env.third);
    Dependency written;
    written.with(memory2(COPY, TRANSFER_WRITE, COPY, TRANSFER_READ));
    VkCommandBuffer signal = begin_transfer(env);
    copy_all(signal, env.source, env.second);
    vkCmdSetEvent2KHR(signal, first, &written.info);
    OK(vkEndCommandBuffer(signal));
    submit2_and_wait(env, signal);
    EXPECT(vkGetEventStatus(env.device, first) == VK_EVENT_SET);
    VkCommandBuffer secondary = begin_transfer(env, VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    wait2(secondary, first, written);
    copy_all(secondary, env.second, env.third);
    OK(vkEndCommandBuffer(secondary));
    cb = begin_transfer(env);
    vkCmdExecuteCommands(cb, 1, &secondary);
    end_for_host(cb);
    submit2_and_wait(env, cb);
    EXPECT(same(env.source, env.third));
    passed("events2", "earlier-submission-secondary", before);
    // Two events in one wait, each with its own dependency.
    before = failures;
    OK(vkResetEvent(env.device, first));
    OK(vkResetEvent(env.device, second));
    pattern(env.source, 63);
    clear_buffer(env.third);
    cb = begin_transfer(env);
    copy_all(cb, env.source, env.second);
    vkCmdSetEvent2KHR(cb, second, &written.info);
    const VkEvent both[2] = {first, second};
    const VkDependencyInfo infos[2] = {host.info, written.info};
    vkCmdWaitEvents2KHR(cb, 2, both, infos);
    copy_all(cb, env.second, env.third);
    end_for_host(cb);
    OK(vkSetEvent(env.device, first));
    submit2_and_wait(env, cb);
    EXPECT(same(env.source, env.third));
    EXPECT(vkGetEventStatus(env.device, second) == VK_EVENT_SET);
    passed("events2", "two-events", before);
    // Layout transitions: the wait makes those of a host signal, the set makes
    // those of its own dependency.
    before = failures;
    OK(vkResetEvent(env.device, first));
    OK(vkResetEvent(env.device, second));
    Image image = transfer_image(env);
    pattern(env.source, 101);
    clear_buffer(env.third);
    const VkBufferImageCopy region = whole_image(32);
    Dependency prepare, readable;
    prepare.with(image2(image.image, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, HOST, 0, COPY, TRANSFER_WRITE));
    readable.with(image2(image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, COPY, TRANSFER_WRITE, COPY, TRANSFER_READ));
    cb = begin_transfer(env);
    wait2(cb, first, prepare);
    vkCmdCopyBufferToImage(cb, env.source.buffer, image.image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    vkCmdSetEvent2KHR(cb, second, &readable.info);
    wait2(cb, second, readable);
    vkCmdCopyImageToBuffer(cb, image.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        env.third.buffer, 1, &region);
    end_for_host(cb);
    OK(vkSetEvent(env.device, first));
    submit2_and_wait(env, cb);
    EXPECT(same(env.source, env.third));
    passed("events2", "image-layouts", before);
    // The device-only event of this extension: the host never touches it.
    before = failures;
    const VkEvent device_only = create_event2(env, VK_EVENT_CREATE_DEVICE_ONLY_BIT);
    pattern(env.source, 119);
    clear_buffer(env.third);
    cb = begin_transfer(env);
    copy_all(cb, env.source, env.second);
    vkCmdSetEvent2KHR(cb, device_only, &written.info);
    wait2(cb, device_only, written);
    copy_all(cb, env.second, env.third);
    vkCmdResetEvent2KHR(cb, device_only, COPY);
    end_for_host(cb);
    submit2_and_wait(env, cb);
    EXPECT(same(env.source, env.third));
    // Reset above, so the same recording runs again.
    clear_buffer(env.third);
    submit2_and_wait(env, cb);
    EXPECT(same(env.source, env.third));
    passed("events2", "device-only", before);
    // vkCmdResetEvent2 on a set event, with a stage and with none.
    before = failures;
    for (const Stage2 stage : {ALL_TRANSFER, NOTHING}) {
        OK(vkSetEvent(env.device, first));
        cb = begin_transfer(env);
        vkCmdResetEvent2KHR(cb, first, stage);
        OK(vkEndCommandBuffer(cb));
        EXPECT(vkGetEventStatus(env.device, first) == VK_EVENT_SET);
        submit2_and_wait(env, cb);
        EXPECT(vkGetEventStatus(env.device, first) == VK_EVENT_RESET);
    }
    passed("events2", "reset", before);
    // A set behind long work: unset while the queue has not reached it. The
    // store after the wait reaches the word the long work stores to.
    before = failures;
    const uint32_t count = calibrate(env);
    OK(vkResetEvent(env.device, first));
    poison_marker(env);
    Dependency stored;
    stored.with(memory2(COMPUTE, STORE_WRITE, COMPUTE, STORE_WRITE));
    cb = begin(env);
    long_dispatches(env, cb, count);
    vkCmdSetEvent2KHR(cb, first, &stored.info);
    wait2(cb, first, stored);
    bind(env, cb, MARKER);
    vkCmdDispatch(cb, 1, 1, 1);
    end_for_host(cb);
    OK(vkResetFences(env.device, 1, &env.fence));
    const VkCommandBufferSubmitInfo commands = command_info(cb);
    const VkSubmitInfo2 submit = batch(&commands, 1);
    const double start = milliseconds();
    OK(vkQueueSubmit2KHR(env.queue, 1, &submit, env.fence));
    const VkResult at_return = vkGetEventStatus(env.device, first);
    EXPECT(at_return == VK_EVENT_RESET);
    VkResult status = at_return;
    while (status == VK_EVENT_RESET && milliseconds() - start < 30000) {
        Sleep(1);
        status = vkGetEventStatus(env.device, first);
    }
    const double set_after = milliseconds() - start;
    EXPECT(status == VK_EVENT_SET);
    EXPECT(set_after >= BLOCKED_AT_LEAST_MS);
    OK(vkWaitForFences(env.device, 1, &env.fence, VK_TRUE, SECONDS_30));
    EXPECT(marker_ran(env));
    std::printf("event at submit2 return=%d, set after %.1f ms\n", int(at_return),
        set_after);
    passed("events2", "compute-pending", before);
    vkDestroyEvent(env.device, device_only, nullptr);
    vkDestroyEvent(env.device, first, nullptr);
    vkDestroyEvent(env.device, second, nullptr);
    destroy_image(env, image);
}

// ---- submit2 -----------------------------------------------------------------
static void run_submit2(Env &env)
{
    unsigned before = failures;
    // No batches: only the fence.
    OK(vkResetFences(env.device, 1, &env.fence));
    OK(vkQueueSubmit2KHR(env.queue, 0, nullptr, env.fence));
    OK(vkWaitForFences(env.device, 1, &env.fence, VK_TRUE, SECONDS_30));
    passed("submit2", "fence-only", before);
    // Command buffers of one batch execute in order. Each one reads what the
    // one before it wrote; device masks 0 and 1 both name the one device.
    before = failures;
    pattern(env.source, 31);
    clear_buffer(env.second);
    clear_buffer(env.third);
    clear_buffer(env.tail);
    VkCommandBuffer steps[3];
    const Buffer *from[3] = {&env.source, &env.second, &env.tail};
    const Buffer *to[3] = {&env.second, &env.tail, &env.third};
    // The tail buffer has storage and source usage; give it a transfer
    // destination of its own for this chain.
    Buffer middle = create_buffer(env, VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
        VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    to[1] = &middle;
    from[2] = &middle;
    for (int i = 0; i < 3; ++i) {
        steps[i] = begin_transfer(env);
        copy_all(steps[i], *from[i], *to[i]);
        barrier2(steps[i], memory2(COPY, TRANSFER_WRITE, COPY, TRANSFER_READ));
        if (i == 2) to_host(steps[i]);
        OK(vkEndCommandBuffer(steps[i]));
    }
    const VkCommandBufferSubmitInfo ordered[3] = {command_info(steps[0], 0),
        command_info(steps[1], 1), command_info(steps[2], 0)};
    const VkSubmitInfo2 one = batch(ordered, 3);
    OK(vkResetFences(env.device, 1, &env.fence));
    OK(vkQueueSubmit2KHR(env.queue, 1, &one, env.fence));
    OK(vkWaitForFences(env.device, 1, &env.fence, VK_TRUE, SECONDS_30));
    EXPECT(same(env.source, env.third));
    passed("submit2", "command-buffer-order", before);
    // Binary semaphores between two batches of one call, then to a second call;
    // each is signaled and waited for twice.
    before = failures;
    const VkSemaphore a = create_semaphore(env), b = create_semaphore(env);
    VkCommandBuffer producer = begin_transfer(env);
    copy_all(producer, env.source, env.second);
    OK(vkEndCommandBuffer(producer));
    VkCommandBuffer relay = begin_transfer(env);
    copy_all(relay, env.second, middle);
    OK(vkEndCommandBuffer(relay));
    VkCommandBuffer consumer = begin_transfer(env);
    copy_all(consumer, middle, env.third);
    end_for_host(consumer);
    const VkSemaphoreSubmitInfo signal_a = semaphore_info(a, COPY);
    const VkSemaphoreSubmitInfo wait_a = semaphore_info(a, COPY);
    const VkSemaphoreSubmitInfo signal_b = semaphore_info(b, ALL_TRANSFER);
    const VkSemaphoreSubmitInfo wait_b = semaphore_info(b, EVERY);
    const VkCommandBufferSubmitInfo produce = command_info(producer),
        pass_on = command_info(relay), consume = command_info(consumer);
    for (int round = 0; round < 2; ++round) {
        pattern(env.source, static_cast<uint8_t>(41 + round * 12));
        clear_buffer(env.third);
        const VkSubmitInfo2 pair[2] = {batch(&produce, 1, nullptr, &signal_a),
            batch(&pass_on, 1, &wait_a, &signal_b)};
        OK(vkQueueSubmit2KHR(env.queue, 2, pair, VK_NULL_HANDLE));
        const VkSubmitInfo2 last = batch(&consume, 1, &wait_b);
        OK(vkResetFences(env.device, 1, &env.fence));
        OK(vkQueueSubmit2KHR(env.queue, 1, &last, env.fence));
        OK(vkWaitForFences(env.device, 1, &env.fence, VK_TRUE, SECONDS_30));
        EXPECT(same(env.source, env.third));
    }
    passed("submit2", "semaphores", before);
    // Batches without command buffers: a signal that a later wait, with an
    // empty second scope, consumes.
    before = failures;
    const VkSemaphoreSubmitInfo nothing = semaphore_info(a, NOTHING);
    const VkSubmitInfo2 empty[2] = {batch(nullptr, 0, nullptr, &signal_a),
        batch(nullptr, 0, &nothing)};
    OK(vkResetFences(env.device, 1, &env.fence));
    OK(vkQueueSubmit2KHR(env.queue, 2, empty, env.fence));
    OK(vkWaitForFences(env.device, 1, &env.fence, VK_TRUE, SECONDS_30));
    passed("submit2", "semaphore-only-batches", before);
    // A long submission is pending when vkQueueSubmit2KHR returns; the next one
    // waits for its semaphore; vkQueueWaitIdle blocks until both are done.
    before = failures;
    const uint32_t count = calibrate(env);
    poison_marker(env);
    std::memset(env.tail.data, 0xa5, static_cast<size_t>(BYTES));
    clear_buffer(env.third);
    VkCommandBuffer slow = begin(env);
    long_dispatches(env, slow, count);
    to_host(slow);
    OK(vkEndCommandBuffer(slow));
    VkCommandBuffer next = begin(env);
    bind(env, next, TAIL);
    vkCmdDispatch(next, 1, 1, 1);
    barrier2(next, buffer2(env.tail, COMPUTE, STORE_WRITE, COPY, TRANSFER_READ));
    copy_all(next, env.tail, env.third);
    end_for_host(next);
    const VkSemaphoreSubmitInfo slow_signal = semaphore_info(a, COMPUTE);
    const VkSemaphoreSubmitInfo slow_wait = semaphore_info(a, COMPUTE);
    const VkCommandBufferSubmitInfo slow_commands = command_info(slow),
        next_commands = command_info(next);
    const VkSubmitInfo2 pending = batch(&slow_commands, 1, nullptr, &slow_signal);
    OK(vkResetFences(env.device, 1, &env.fence));
    const double start = milliseconds();
    OK(vkQueueSubmit2KHR(env.queue, 1, &pending, env.fence));
    const double submitted = milliseconds();
    EXPECT(vkGetFenceStatus(env.device, env.fence) == VK_NOT_READY);
    const double called = milliseconds();
    OK(vkQueueWaitIdle(env.queue));
    const double returned = milliseconds();
    EXPECT(vkGetFenceStatus(env.device, env.fence) == VK_SUCCESS);
    EXPECT(word(env.marker, STORE) == RAN);
    EXPECT(returned - called >= BLOCKED_AT_LEAST_MS);
    EXPECT(submitted - start < (returned - start) / 4);
    const VkSubmitInfo2 follow = batch(&next_commands, 1, &slow_wait);
    OK(vkQueueSubmit2KHR(env.queue, 1, &follow, VK_NULL_HANDLE));
    OK(vkQueueWaitIdle(env.queue));
    EXPECT(word(env.third, STORE) == RAN);
    std::printf("submit2 returned after %.1f ms; vkQueueWaitIdle blocked %.1f ms\n",
        submitted - start, returned - called);
    passed("submit2", "pending", before);
    vkDestroySemaphore(env.device, a, nullptr);
    vkDestroySemaphore(env.device, b, nullptr);
    vkFreeCommandBuffers(env.device, env.pool, 3, steps);
    destroy_buffer(env, middle);
}

// ---- timeline ----------------------------------------------------------------
static void run_timeline(Env &env)
{
    PFN_vkGetSemaphoreCounterValueKHR counter = nullptr;
    PFN_vkWaitSemaphoresKHR wait_semaphores = nullptr;
    PFN_vkSignalSemaphoreKHR signal_semaphore = nullptr;
    load(counter, vkGetDeviceProcAddr(env.device, "vkGetSemaphoreCounterValueKHR"));
    load(wait_semaphores, vkGetDeviceProcAddr(env.device, "vkWaitSemaphoresKHR"));
    load(signal_semaphore, vkGetDeviceProcAddr(env.device, "vkSignalSemaphoreKHR"));
    NEED(counter && wait_semaphores && signal_semaphore);
    VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    info.pNext = &type;
    VkSemaphore timeline = VK_NULL_HANDLE;
    OK(vkCreateSemaphore(env.device, &info, nullptr, &timeline));
    const VkSemaphore binary = create_semaphore(env);
    const auto reaches = [&](uint64_t value, uint64_t timeout) {
        VkSemaphoreWaitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
        wait.semaphoreCount = 1;
        wait.pSemaphores = &timeline;
        wait.pValues = &value;
        return wait_semaphores(env.device, &wait, timeout);
    };
    const auto value_of = [&] {
        uint64_t value = 0;
        OK(counter(env.device, timeline, &value));
        return value;
    };
    unsigned before = failures;
    pattern(env.source, 71);
    clear_buffer(env.third);
    Buffer middle = create_buffer(env, VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
        VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    VkCommandBuffer first = begin_transfer(env);
    copy_all(first, env.source, middle);
    OK(vkEndCommandBuffer(first));
    VkCommandBuffer second = begin_transfer(env);
    copy_all(second, middle, env.third);
    end_for_host(second);
    // The signal value comes from VkSemaphoreSubmitInfo.
    VkSemaphoreSubmitInfo three = semaphore_info(timeline, COPY);
    three.value = 3;
    const VkCommandBufferSubmitInfo produce = command_info(first),
        consume = command_info(second);
    VkSubmitInfo2 submit = batch(&produce, 1, nullptr, &three);
    OK(vkQueueSubmit2KHR(env.queue, 1, &submit, VK_NULL_HANDLE));
    OK(reaches(3, SECONDS_30));
    EXPECT(value_of() == 3);
    passed("timeline", "signal-value", before);
    // A wait for a value that only a later host signal reaches.
    before = failures;
    VkSemaphoreSubmitInfo five = semaphore_info(timeline, COPY);
    five.value = 5;
    VkSemaphoreSubmitInfo six = semaphore_info(timeline, ALL_TRANSFER);
    six.value = 6;
    submit = batch(&consume, 1, &five, &six);
    OK(vkResetFences(env.device, 1, &env.fence));
    OK(vkQueueSubmit2KHR(env.queue, 1, &submit, env.fence));
    EXPECT(vkWaitForFences(env.device, 1, &env.fence, VK_TRUE, 100000000ull) == VK_TIMEOUT);
    EXPECT(reaches(6, 0) == VK_TIMEOUT);
    EXPECT(value_of() == 3);
    VkSemaphoreSignalInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
    signal.semaphore = timeline;
    signal.value = 5;
    OK(signal_semaphore(env.device, &signal));
    OK(reaches(6, SECONDS_30));
    OK(vkWaitForFences(env.device, 1, &env.fence, VK_TRUE, SECONDS_30));
    EXPECT(value_of() == 6);
    EXPECT(same(env.source, env.third));
    passed("timeline", "wait-before-signal", before);
    // A binary and a timeline semaphore in the same arrays of one batch: the
    // value of the binary one is ignored.
    before = failures;
    VkSemaphoreSubmitInfo signals[2] = {semaphore_info(binary, COPY),
        semaphore_info(timeline, COPY)};
    signals[0].value = 999;
    signals[1].value = 9;
    VkSubmitInfo2 producer = batch(&produce, 1);
    producer.signalSemaphoreInfoCount = 2;
    producer.pSignalSemaphoreInfos = signals;
    VkSemaphoreSubmitInfo waits[2] = {semaphore_info(timeline, COPY),
        semaphore_info(binary, COPY)};
    waits[0].value = 9;
    waits[1].value = 12345;
    VkSubmitInfo2 consumer = batch(&consume, 1);
    consumer.waitSemaphoreInfoCount = 2;
    consumer.pWaitSemaphoreInfos = waits;
    pattern(env.source, 89);
    clear_buffer(env.third);
    const VkSubmitInfo2 both[2] = {producer, consumer};
    OK(vkResetFences(env.device, 1, &env.fence));
    OK(vkQueueSubmit2KHR(env.queue, 2, both, env.fence));
    OK(vkWaitForFences(env.device, 1, &env.fence, VK_TRUE, SECONDS_30));
    EXPECT(value_of() == 9);
    EXPECT(same(env.source, env.third));
    passed("timeline", "mixed", before);
    OK(vkQueueWaitIdle(env.queue));
    destroy_buffer(env, middle);
    vkDestroySemaphore(env.device, binary, nullptr);
    vkDestroySemaphore(env.device, timeline, nullptr);
}

// ---- marker2 -----------------------------------------------------------------
static void run_marker2(Env &env)
{
    const unsigned before = failures;
    Buffer target = create_buffer(env, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    std::memset(target.data, 0xa5, static_cast<size_t>(BYTES));
    const Stage2 stages[] = {NOTHING, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, COPY,
        ALL_TRANSFER, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, EVERY, CLEAR, COMPUTE};
    const uint32_t count = sizeof(stages) / sizeof(stages[0]);
    VkCommandBuffer secondary = begin_transfer(env, VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    vkCmdWriteBufferMarker2AMD(secondary, EVERY, target.buffer, 256, 0xc0de0100u);
    OK(vkEndCommandBuffer(secondary));
    VkCommandBuffer cb = begin_transfer(env);
    for (uint32_t i = 0; i < count; ++i)
        vkCmdWriteBufferMarker2AMD(cb, stages[i], target.buffer, i * 8, 0xc0de0000u + i);
    vkCmdExecuteCommands(cb, 1, &secondary);
    // A second marker at the same place, ordered after the first.
    barrier2(cb, buffer2(target, ALL_TRANSFER, TRANSFER_WRITE, ALL_TRANSFER,
        TRANSFER_WRITE));
    vkCmdWriteBufferMarker2AMD(cb, ALL_TRANSFER, target.buffer, 0, 0xc0de0200u);
    barrier2(cb, buffer2(target, ALL_TRANSFER, TRANSFER_WRITE, HOST, HOST_READ));
    OK(vkEndCommandBuffer(cb));
    submit2_and_wait(env, cb);
    for (uint32_t i = 1; i < count; ++i)
        EXPECT(word(target, i * 8) == 0xc0de0000u + i);
    EXPECT(word(target, 0) == 0xc0de0200u);
    EXPECT(word(target, 256) == 0xc0de0100u);
    unsigned touched = 0;
    for (VkDeviceSize i = 0; i < BYTES; i += 4) {
        const bool written = (i < count * 8 && !(i % 8)) || i == 256;
        touched += !written && word(target, i) != POISON;
    }
    EXPECT(touched == 0);
    passed("marker2", "values", before);
    destroy_buffer(env, target);
}

// ---- legacy ------------------------------------------------------------------
// With the feature enabled, 1.0 commands take VK_PIPELINE_STAGE_NONE (0).
static void run_legacy(Env &env)
{
    unsigned before = failures;
    Image image = transfer_image(env);
    pattern(env.source, 57);
    clear_buffer(env.third);
    const VkBufferImageCopy region = whole_image(32);
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image.image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    VkCommandBuffer cb = begin_transfer(env);
    vkCmdPipelineBarrier(cb, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr,
        1, &barrier);
    vkCmdCopyBufferToImage(cb, env.source.buffer, image.image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    vkCmdCopyImageToBuffer(cb, image.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        env.third.buffer, 1, &region);
    // An empty second scope.
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, 0, nullptr, 0, nullptr,
        0, nullptr);
    finish(cb);
    submit_and_wait(env, cb);
    EXPECT(same(env.source, env.third));
    passed("legacy", "empty-barrier-stages", before);
    before = failures;
    const VkEvent event = create_event(env);
    cb = begin_transfer(env);
    vkCmdSetEvent(cb, event, 0);
    OK(vkEndCommandBuffer(cb));
    submit_and_wait(env, cb);
    EXPECT(vkGetEventStatus(env.device, event) == VK_EVENT_SET);
    cb = begin_transfer(env);
    vkCmdResetEvent(cb, event, 0);
    OK(vkEndCommandBuffer(cb));
    submit_and_wait(env, cb);
    EXPECT(vkGetEventStatus(env.device, event) == VK_EVENT_RESET);
    passed("legacy", "empty-event-stages", before);
    // A semaphore wait with an empty stage mask orders no stage of its batch.
    before = failures;
    const VkSemaphore semaphore = create_semaphore(env);
    VkSubmitInfo signal{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    signal.signalSemaphoreCount = 1;
    signal.pSignalSemaphores = &semaphore;
    OK(vkQueueSubmit(env.queue, 1, &signal, VK_NULL_HANDLE));
    const VkPipelineStageFlags none = 0;
    VkSubmitInfo wait{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    wait.waitSemaphoreCount = 1;
    wait.pWaitSemaphores = &semaphore;
    wait.pWaitDstStageMask = &none;
    OK(vkResetFences(env.device, 1, &env.fence));
    OK(vkQueueSubmit(env.queue, 1, &wait, env.fence));
    OK(vkWaitForFences(env.device, 1, &env.fence, VK_TRUE, SECONDS_30));
    passed("legacy", "empty-wait-stage", before);
    vkDestroySemaphore(env.device, semaphore, nullptr);
    vkDestroyEvent(env.device, event, nullptr);
    destroy_image(env, image);
}

// ---- layouts -----------------------------------------------------------------
static void run_layouts(Env &env)
{
#define LOAD(name) load(name, vkGetDeviceProcAddr(env.device, #name)); NEED(name);
    LAYOUT_COMMANDS(LOAD)
#undef LOAD
    const uint32_t side = 64;
    const VkDeviceSize pixels = side * side * 4;
    Image color = create_image(env, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TILING_LINEAR, side,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
    VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view_info.image = color.image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = VK_FORMAT_R8G8B8A8_UNORM;
    view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view = VK_NULL_HANDLE;
    OK(vkCreateImageView(env.device, &view_info, nullptr, &view));
    // The subpass layout is the generic one.
    VkAttachmentDescription attachment{};
    attachment.format = VK_FORMAT_R8G8B8A8_UNORM;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    const VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &reference;
    const VkSubpassDependency outgoing{0, VK_SUBPASS_EXTERNAL,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, 0};
    VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pass_info.attachmentCount = 1;
    pass_info.pAttachments = &attachment;
    pass_info.subpassCount = 1;
    pass_info.pSubpasses = &subpass;
    pass_info.dependencyCount = 1;
    pass_info.pDependencies = &outgoing;
    VkRenderPass pass = VK_NULL_HANDLE;
    OK(vkCreateRenderPass(env.device, &pass_info, nullptr, &pass));
    VkFramebufferCreateInfo framebuffer_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer_info.renderPass = pass;
    framebuffer_info.attachmentCount = 1;
    framebuffer_info.pAttachments = &view;
    framebuffer_info.width = framebuffer_info.height = side;
    framebuffer_info.layers = 1;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    OK(vkCreateFramebuffer(env.device, &framebuffer_info, nullptr, &framebuffer));
    Buffer readback;
    {
        // 64 by 64 RGBA8 needs more than a Buffer.
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = pixels;
        info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        OK(vkCreateBuffer(env.device, &info, nullptr, &readback.buffer));
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(env.device, readback.buffer, &requirements);
        VkPhysicalDeviceMemoryProperties memory{};
        vkGetPhysicalDeviceMemoryProperties(env.physical, &memory);
        const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        while (allocate.memoryTypeIndex < memory.memoryTypeCount &&
            (!(requirements.memoryTypeBits & (1u << allocate.memoryTypeIndex)) ||
             (memory.memoryTypes[allocate.memoryTypeIndex].propertyFlags & wanted) !=
                wanted))
            ++allocate.memoryTypeIndex;
        NEED(allocate.memoryTypeIndex < memory.memoryTypeCount);
        allocate.allocationSize = requirements.size;
        OK(vkAllocateMemory(env.device, &allocate, nullptr, &readback.memory));
        OK(vkBindBufferMemory(env.device, readback.buffer, readback.memory, 0));
        void *mapped = nullptr;
        OK(vkMapMemory(env.device, readback.memory, 0, VK_WHOLE_SIZE, 0, &mapped));
        readback.data = static_cast<uint8_t *>(mapped);
    }
    unsigned before = failures;
    const VkBufferImageCopy region = whole_image(side);
    VkClearValue clear{};
    clear.color.float32[0] = 0.2f;
    clear.color.float32[1] = 0.4f;
    clear.color.float32[2] = 0.6f;
    clear.color.float32[3] = 1.0f;
    const uint8_t expected[4] = {51, 102, 153, 255};
    VkRenderPassBeginInfo begin_info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    begin_info.renderPass = pass;
    begin_info.framebuffer = framebuffer;
    begin_info.renderArea.extent = {side, side};
    begin_info.clearValueCount = 1;
    begin_info.pClearValues = &clear;
    VkCommandBuffer cb = begin_transfer(env);
    vkCmdBeginRenderPass(cb, &begin_info, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdEndRenderPass(cb);
    // To the generic attachment layout and back, by barrier2.
    barrier2(cb, image2(color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL, ALL_TRANSFER, 0,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT));
    barrier2(cb, image2(color.image, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, COPY, TRANSFER_READ));
    vkCmdCopyImageToBuffer(cb, color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        readback.buffer, 1, &region);
    end_for_host(cb);
    std::memset(readback.data, 0, static_cast<size_t>(pixels));
    submit2_and_wait(env, cb);
    unsigned wrong = 0;
    for (VkDeviceSize i = 0; i < pixels; ++i) wrong += readback.data[i] != expected[i % 4];
    EXPECT(wrong == 0);
    std::printf("render pass with ATTACHMENT_OPTIMAL: wrong bytes=%u first=%u,%u,%u,%u\n",
        wrong, readback.data[0], readback.data[1], readback.data[2], readback.data[3]);
    // The same two transitions with the 1.0 barrier command.
    VkImageMemoryBarrier legacy{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    legacy.srcQueueFamilyIndex = legacy.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    legacy.image = color.image;
    legacy.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    cb = begin_transfer(env);
    legacy.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    legacy.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    legacy.newLayout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr, 1,
        &legacy);
    legacy.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    legacy.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    legacy.oldLayout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
    legacy.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &legacy);
    vkCmdCopyImageToBuffer(cb, color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        readback.buffer, 1, &region);
    finish(cb);
    std::memset(readback.data, 0, static_cast<size_t>(pixels));
    submit_and_wait(env, cb);
    wrong = 0;
    for (VkDeviceSize i = 0; i < pixels; ++i) wrong += readback.data[i] != expected[i % 4];
    EXPECT(wrong == 0);
    passed("layouts", "color-attachment-optimal", before);
    // A depth image through both generic layouts. This build has no D16 copy,
    // so the effect seen is only that the queue accepts each next layout.
    before = failures;
    Image depth = create_image(env, VK_FORMAT_D16_UNORM, VK_IMAGE_TILING_OPTIMAL, side,
        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT);
    const VkClearDepthStencilValue half{0.5f, 0};
    const VkImageSubresourceRange all{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    const Stage2 tests = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
        VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    const VkImageAspectFlags aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
    cb = begin_transfer(env);
    barrier2(cb, image2(depth.image, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, NOTHING, 0, CLEAR, TRANSFER_WRITE, aspect));
    vkCmdClearDepthStencilImage(cb, depth.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        &half, 1, &all);
    barrier2(cb, image2(depth.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, CLEAR, TRANSFER_WRITE, tests,
        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT, aspect));
    OK(vkEndCommandBuffer(cb));
    submit2_and_wait(env, cb);
    cb = begin_transfer(env);
    barrier2(cb, image2(depth.image, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
        VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL, tests, 0, tests,
        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, aspect));
    barrier2(cb, image2(depth.image, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, tests,
        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, CLEAR, TRANSFER_WRITE, aspect));
    vkCmdClearDepthStencilImage(cb, depth.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        &half, 1, &all);
    OK(vkEndCommandBuffer(cb));
    submit2_and_wait(env, cb);
    passed("layouts", "depth-generic-layouts", before);
    destroy_image(env, depth);
    vkDestroyFramebuffer(env.device, framebuffer, nullptr);
    vkDestroyRenderPass(env.device, pass, nullptr);
    vkDestroyImageView(env.device, view, nullptr);
    destroy_image(env, color);
    destroy_buffer(env, readback);
}

// ---- dispatch ----------------------------------------------------------------
static bool listed(const std::vector<VkExtensionProperties> &list, const char *name,
    uint32_t *version = nullptr)
{
    unsigned found = 0;
    for (const auto &item : list)
        if (!std::strcmp(item.extensionName, name)) {
            ++found;
            if (version) *version = item.specVersion;
        }
    EXPECT(found <= 1);
    return found != 0;
}

static std::vector<VkExtensionProperties> device_extensions(Env &env)
{
    PFN_vkEnumerateDeviceExtensionProperties enumerate = nullptr;
    load(enumerate, get_instance_proc(env.instance, "vkEnumerateDeviceExtensionProperties"));
    NEED(enumerate);
    uint32_t count = 0;
    OK(enumerate(env.physical, nullptr, &count, nullptr));
    std::vector<VkExtensionProperties> out(count);
    OK(enumerate(env.physical, nullptr, &count, out.data()));
    return out;
}

static VkBool32 reported_feature(Env &env)
{
    PFN_vkGetPhysicalDeviceFeatures2KHR features2 = nullptr;
    load(features2, get_instance_proc(env.instance, "vkGetPhysicalDeviceFeatures2KHR"));
    NEED(features2);
    VkPhysicalDeviceSynchronization2Features sync2{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES};
    sync2.synchronization2 = 0x5a5a5a5a;
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    features.pNext = &sync2;
    features2(env.physical, &features);
    return sync2.synchronization2;
}

static void run_dispatch()
{
    Env env;
    open_instance(env, {VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME});
    const auto offered = device_extensions(env);
    uint32_t version = 0;
    EXPECT(listed(offered, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME, &version));
    EXPECT(version == VK_KHR_SYNCHRONIZATION_2_SPEC_VERSION);
    EXPECT(listed(offered, VK_AMD_BUFFER_MARKER_EXTENSION_NAME));
    EXPECT(reported_feature(env) == VK_TRUE);
    uint32_t families = 1;
    VkQueueFamilyProperties family{};
    vkGetPhysicalDeviceQueueFamilyProperties(env.physical, &families, &family);
    // vkCmdWriteTimestamp2KHR has no valid use on a family without timestamps.
    std::printf("timestampValidBits=%u\n", family.timestampValidBits);
    for (int variant = 0; variant < 3; ++variant) {
        // None; synchronization2 alone; with VK_AMD_buffer_marker.
        extra_device_extensions.clear();
        if (variant)
            extra_device_extensions.push_back(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);
        if (variant == 2)
            extra_device_extensions.push_back(VK_AMD_BUFFER_MARKER_EXTENSION_NAME);
        VkPhysicalDeviceSynchronization2Features feature{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES};
        feature.synchronization2 = VK_TRUE;
        extra_device_chain = variant ? &feature : nullptr;
        create_device(env);
#define PRESENT(name) EXPECT((vkGetDeviceProcAddr(env.device, #name) != nullptr) == \
            (variant != 0));
        SYNC2_COMMANDS(PRESENT)
#undef PRESENT
        EXPECT((vkGetDeviceProcAddr(env.device, "vkCmdWriteBufferMarker2AMD") != nullptr) ==
            (variant == 2));
        for (const char *name : CORE_NAMES)
            EXPECT(!vkGetDeviceProcAddr(env.device, name));
        std::printf("device variant=%d checked\n", variant);
        vkDestroyDevice(env.device, nullptr);
    }
    // The instance resolves the device commands the adapter offers.
#define INSTANCE_LOOKUP(name) EXPECT(get_instance_proc(env.instance, #name) != nullptr);
    SYNC2_COMMANDS(INSTANCE_LOOKUP)
#undef INSTANCE_LOOKUP
    vkDestroyInstance(env.instance, nullptr);
    // Without the instance extension it depends on, it is not offered.
    Env bare;
    open_instance(bare, {});
    const auto without = device_extensions(bare);
    EXPECT(!listed(without, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME));
    std::printf("without VK_KHR_get_physical_device_properties2: %u device extensions\n",
        static_cast<unsigned>(without.size()));
    vkDestroyInstance(bare.instance, nullptr);
    extra_device_extensions.clear();
    extra_device_chain = nullptr;
}

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    vulkan_probe::Arguments args;
    if (!vulkan_probe::parse(argc, argv,
            {1, {"dispatch", "barrier2", "events2", "submit2", "timeline", "marker2", "legacy", "layouts"}, true}, args))
        return vulkan_probe::finish("arguments", 2);
    if (probe_running_under_wine())
        return vulkan_probe::finish("native Vulkan on Wine", 2);
    const char *only = args.only, *icd_path = args.icd;
    if (icd_path) {
        const HMODULE icd = LoadLibraryA(icd_path);
        if (!icd)
            return vulkan_probe::finish("vulkan setup", 2);
        const FARPROC entry = GetProcAddress(icd, "vk_icdGetInstanceProcAddr");
        if (!entry)
            return vulkan_probe::finish("vulkan setup", 2);
        std::memcpy(&direct_icd, &entry, sizeof(entry));
    }
    const HMODULE loader = LoadLibraryA(args.positional[0]);
    if (!loader)
        return vulkan_probe::finish("vulkan setup", 2);
    const FARPROC raw = GetProcAddress(loader, "vkGetInstanceProcAddr");
    if (!raw)
        return vulkan_probe::finish("vulkan setup", 2);
    std::memcpy(&get_instance_proc, &raw, sizeof(raw));
#define LOAD(name) load(name, get_instance_proc(VK_NULL_HANDLE, #name)); NEED(name);
    GLOBAL_FUNCTIONS(LOAD)
#undef LOAD
    unsigned groups = 0;
    const auto group = [&](const char *name, const std::function<void()> &body) {
        if (only && std::strcmp(only, name)) return;
        const unsigned before_checks = checks, before = failures;
        body();
        ++groups;
        if (failures != before) ++group_failures;
        std::printf("%s group %s checks=%u failures=%u\n", failures == before ? "PASS" : "FAIL",
            name, checks - before_checks, failures - before);
    };
    // A device with the extension, its feature, and VK_AMD_buffer_marker.
    const auto device = [&](const std::function<void(Env &)> &body, bool with_timeline = false) {
        Env env;
        open_instance(env, {VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME});
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(env.physical, &properties);
        std::printf("device=%s family=%u\n", properties.deviceName, env.family);
        // The limits this runner relies on.
        // Each call's own limits, including all three group counts and the live
        // allocations, are asserted by vulkan_limit_gates.hpp as well.
        NEED(properties.limits.maxComputeWorkGroupCount[0] >= 1 &&
            properties.limits.maxComputeWorkGroupCount[1] >= 1 &&
            properties.limits.maxComputeWorkGroupCount[2] >= 1 &&
            properties.limits.maxComputeWorkGroupSize[0] >= 1 &&
            properties.limits.maxComputeWorkGroupSize[1] >= 1 &&
            properties.limits.maxComputeWorkGroupSize[2] >= 1 &&
            properties.limits.maxComputeWorkGroupInvocations >= 1 &&
            properties.limits.maxBoundDescriptorSets >= 1 &&
            properties.limits.maxPerStageDescriptorStorageBuffers >= 1 &&
            properties.limits.maxStorageBufferRange >= 256 &&
            properties.limits.maxFramebufferWidth >= 64 &&
            properties.limits.maxFramebufferHeight >= 64 &&
            properties.limits.maxColorAttachments >= 1);
        const auto offered = device_extensions(env);
        NEED(listed(offered, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME) &&
            listed(offered, VK_AMD_BUFFER_MARKER_EXTENSION_NAME) &&
            listed(offered, VK_KHR_MAINTENANCE1_EXTENSION_NAME) &&
            reported_feature(env) == VK_TRUE);
        VkPhysicalDeviceSynchronization2Features feature{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES};
        feature.synchronization2 = VK_TRUE;
        extra_device_extensions = {VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME,
            VK_AMD_BUFFER_MARKER_EXTENSION_NAME};
        extra_device_chain = &feature;
        VkPhysicalDeviceTimelineSemaphoreFeatures timeline{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
        if (with_timeline) {
            NEED(listed(offered, VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME));
            timeline.timelineSemaphore = VK_TRUE;
            feature.pNext = &timeline;
            extra_device_extensions.push_back(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME);
        }
        create_compute_env(env);
#define LOAD(name) load(name, vkGetDeviceProcAddr(env.device, #name)); NEED(name);
        SYNC2_COMMANDS(LOAD)
        LOAD(vkCmdWriteBufferMarker2AMD)
#undef LOAD
        body(env);
        destroy_compute_env(env);
        vkDestroyInstance(env.instance, nullptr);
    };
    group("dispatch", run_dispatch);
    group("barrier2", [&] { device(run_barrier2); });
    group("events2", [&] { device(run_events2); });
    group("submit2", [&] { device(run_submit2); });
    group("timeline", [&] { device(run_timeline, true); });
    group("marker2", [&] { device(run_marker2); });
    group("legacy", [&] { device(run_legacy); });
    group("layouts", [&] { device(run_layouts); });
    NEED(groups);
    limit_gates::summary();
    if (failures)
        std::printf("RESULT FAIL: %u groups, %u checks, %u failures\n", groups, checks, failures);
    else
        std::printf("RESULT PASS: %u groups, %u checks\n", groups, checks);
    return vulkan_probe::finish("vulkan checks", failures ? 1 : 0);
}
