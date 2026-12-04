// SPDX-License-Identifier: MIT
// vkCmdWriteTimestamp, timestamp query pools and the timestamp limits.
//
// Native:  test_vulkan_timestamp.exe <vulkan-1.dll> [--only=<group>]
//   The loader's own discovery of the installed driver. The adapter's miniport
//   must be built with OSVGPU_INTERNAL_VULKAN_TIMESTAMP=1.
// Offline: test_vulkan_timestamp_fixture.exe
//   The ICD with tests/vulkan_image_fake_kmt.hpp, whose "GPU clock" advances by
//   a fixed step for every report. It shows the driver's recording, ordering,
//   result and failure paths. It says nothing about a GPU's timer: the groups
//   "period" and "work" run only natively.
//
// What a device must report is stated here, not copied from the device:
// timestampValidBits 64, timestampPeriod 1, timestampComputeAndGraphics.
//
// Every command buffer whose results the host reads ends with a transfer-write
// to host-read dependency. Accesses to the same buffer by two transfer
// commands are ordered by a transfer barrier.
#ifndef OSVGPU_TEST_FAKE_KMT
#include "vulkan_native_probe.hpp"
#endif

#define VK_NO_PROTOTYPES
#ifdef OSVGPU_TEST_FAKE_KMT
#include "vulkan_image_fake_kmt.hpp"
#else
#include <windows.h>
#endif
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#ifdef OSVGPU_TEST_FAKE_KMT
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetInstanceProcAddr(VkInstance, const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(
    VkInstance, const osvgpu_vulkan_discovery_backend *);
#endif

namespace {

unsigned checks, failures, submissions;
const char *group = "setup";

#define CHECK(expression) do { ++checks; if (!(expression)) { ++failures; \
    if (failures <= 40) std::printf("FAIL [%s] line %d: %s\n", group, __LINE__, \
        #expression); } } while (0)
#ifndef OSVGPU_TEST_FAKE_KMT
void report_fatal()
{
    TerminateProcess(GetCurrentProcess(),
        static_cast<UINT>(vulkan_probe::finish("vulkan checks", 1)));
}
#else
void report_fatal()
{
    std::fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 1);
}
#endif
#define REQUIRE(expression) do { ++checks; if (!(expression)) { \
    std::printf("FATAL [%s] line %d: %s\nRESULT fail\n", group, __LINE__, #expression); \
    report_fatal(); } } while (0)

PFN_vkGetInstanceProcAddr gipa;
VkInstance instance;
VkPhysicalDevice physical;
VkDevice device;
VkQueue queue;
VkCommandPool pool;
VkFence fence;
VkQueueFlags queue_flags;
VkPhysicalDeviceMemoryProperties memory_properties;
uint32_t max_allocations;
// What the runner holds now.
uint32_t live_allocations;
VkDeviceSize live_bytes;

#define DEVICE_COMMANDS(X) \
    X(DestroyDevice) X(GetDeviceQueue) X(QueueSubmit) X(CreateFence) X(DestroyFence) \
    X(WaitForFences) X(ResetFences) X(CreateCommandPool) X(DestroyCommandPool) \
    X(AllocateCommandBuffers) X(FreeCommandBuffers) X(BeginCommandBuffer) \
    X(EndCommandBuffer) X(CmdExecuteCommands) X(CmdPipelineBarrier) X(CreateBuffer) \
    X(DestroyBuffer) X(GetBufferMemoryRequirements) X(BindBufferMemory) \
    X(AllocateMemory) X(FreeMemory) X(MapMemory) X(CmdCopyBuffer) X(CmdFillBuffer) \
    X(CreateQueryPool) X(DestroyQueryPool) X(GetQueryPoolResults) X(CmdResetQueryPool) \
    X(CmdWriteTimestamp) X(CmdCopyQueryPoolResults) X(CreateImage) X(DestroyImage) \
    X(GetImageMemoryRequirements) X(BindImageMemory) X(CreateImageView) \
    X(DestroyImageView) X(CreateRenderPass) X(DestroyRenderPass) X(CreateFramebuffer) \
    X(DestroyFramebuffer) X(CmdBeginRenderPass) X(CmdEndRenderPass) \
    X(CmdClearAttachments)
#define DECLARE(name) PFN_vk##name vk##name;
DEVICE_COMMANDS(DECLARE)
#undef DECLARE
PFN_vkCmdCopyImageToBuffer copy_image_to_buffer;

template <class T> T instance_command(const char *name)
{
    return reinterpret_cast<T>(reinterpret_cast<void *>(gipa(instance, name)));
}

struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint8_t *bytes = nullptr;
    VkDeviceSize size = 0, allocated = 0;
};

// The first host-visible, host-coherent memory type the requirements allow: the
// runner maps its buffers and reads them without invalidation.
uint32_t select_type(const VkMemoryRequirements &needs)
{
    const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t type = 0;
    while (type < memory_properties.memoryTypeCount &&
        (!(needs.memoryTypeBits & (1u << type)) ||
         (memory_properties.memoryTypes[type].propertyFlags & wanted) != wanted))
        ++type;
    REQUIRE(type < memory_properties.memoryTypeCount);
    return type;
}

VkDeviceSize heap_size(uint32_t type)
{
    return memory_properties.memoryHeaps[memory_properties.memoryTypes[type].heapIndex].size;
}

// One allocation for what "needs" describes, within the reported allocation
// count and the heap's capacity for everything held at once.
VkDeviceMemory allocate_memory(const VkMemoryRequirements &needs)
{
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = needs.size;
    allocate.memoryTypeIndex = select_type(needs);
    REQUIRE(live_allocations < max_allocations);
    REQUIRE(live_bytes <= heap_size(allocate.memoryTypeIndex) &&
        needs.size <= heap_size(allocate.memoryTypeIndex) - live_bytes);
    VkDeviceMemory out = VK_NULL_HANDLE;
    REQUIRE(vkAllocateMemory(device, &allocate, nullptr, &out) == VK_SUCCESS);
    ++live_allocations;
    live_bytes += needs.size;
    return out;
}

void free_memory(VkDeviceMemory memory, VkDeviceSize bytes)
{
    vkFreeMemory(device, memory, nullptr);
    --live_allocations;
    live_bytes -= bytes;
}

Buffer make_buffer(VkDeviceSize size)
{
    Buffer out;
    out.size = size;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    REQUIRE(vkCreateBuffer(device, &info, nullptr, &out.buffer) == VK_SUCCESS);
    VkMemoryRequirements needs{};
    vkGetBufferMemoryRequirements(device, out.buffer, &needs);
    out.allocated = needs.size;
    out.memory = allocate_memory(needs);
    REQUIRE(vkBindBufferMemory(device, out.buffer, out.memory, 0) == VK_SUCCESS);
    void *pointer = nullptr;
    REQUIRE(vkMapMemory(device, out.memory, 0, VK_WHOLE_SIZE, 0, &pointer) == VK_SUCCESS);
    out.bytes = static_cast<uint8_t *>(pointer);
    return out;
}

void destroy(Buffer &buffer)
{
    vkDestroyBuffer(device, buffer.buffer, nullptr);
    free_memory(buffer.memory, buffer.allocated);
    buffer = {};
}

VkQueryPool make_timestamps(uint32_t count)
{
    VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    info.queryType = VK_QUERY_TYPE_TIMESTAMP;
    info.queryCount = count;
    VkQueryPool out = VK_NULL_HANDLE;
    REQUIRE(vkCreateQueryPool(device, &info, nullptr, &out) == VK_SUCCESS);
    return out;
}

VkCommandBuffer new_commands(VkCommandBufferLevel level = VK_COMMAND_BUFFER_LEVEL_PRIMARY)
{
    VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    info.commandPool = pool;
    info.level = level;
    info.commandBufferCount = 1;
    VkCommandBuffer out = VK_NULL_HANDLE;
    REQUIRE(vkAllocateCommandBuffers(device, &info, &out) == VK_SUCCESS);
    VkCommandBufferInheritanceInfo inheritance{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.pInheritanceInfo = &inheritance;
    REQUIRE(vkBeginCommandBuffer(out, &begin) == VK_SUCCESS);
    return out;
}

void memory_barrier(VkCommandBuffer commands, VkAccessFlags from,
    VkPipelineStageFlags to_stage, VkAccessFlags to)
{
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = from;
    barrier.dstAccessMask = to;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, to_stage, 0, 1,
        &barrier, 0, nullptr, 0, nullptr);
}

void transfer_order(VkCommandBuffer commands)
{
    memory_barrier(commands, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
}

void to_host(VkCommandBuffer commands)
{
    memory_barrier(commands, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        VK_ACCESS_HOST_READ_BIT);
}

int64_t host_ticks()
{
    LARGE_INTEGER value{};
    QueryPerformanceCounter(&value);
    return value.QuadPart;
}

[[maybe_unused]] double ticks_to_ns(int64_t ticks)
{
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    return static_cast<double>(ticks) * 1e9 / static_cast<double>(frequency.QuadPart);
}

// Host counter values just before the submission and just after its fence.
struct Bracket { int64_t before, after; };

VkResult try_submit(VkCommandBuffer commands, Bracket *bracket = nullptr)
{
    VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    info.commandBufferCount = 1;
    info.pCommandBuffers = &commands;
    const int64_t before = host_ticks();
    VkResult result = vkQueueSubmit(queue, 1, &info, fence);
    if (result == VK_SUCCESS)
        result = vkWaitForFences(device, 1, &fence, VK_TRUE, 20000000000ull);
    if (bracket) *bracket = {before, host_ticks()};
    ++submissions;
    return result;
}

void submit(VkCommandBuffer commands, Bracket *bracket = nullptr)
{
    REQUIRE(vkEndCommandBuffer(commands) == VK_SUCCESS);
    REQUIRE(try_submit(commands, bracket) == VK_SUCCESS);
    REQUIRE(vkResetFences(device, 1, &fence) == VK_SUCCESS);
    vkFreeCommandBuffers(device, pool, 1, &commands);
}

std::vector<uint64_t> results(VkQueryPool queries, uint32_t first, uint32_t count)
{
    std::vector<uint64_t> values(count, 0);
    REQUIRE(vkGetQueryPoolResults(device, queries, first, count,
        count * sizeof(uint64_t), values.data(), sizeof(uint64_t),
        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS);
    return values;
}

void reset_pool(VkQueryPool queries, uint32_t count)
{
    VkCommandBuffer commands = new_commands();
    vkCmdResetQueryPool(commands, queries, 0, count);
    submit(commands);
}

// ---------------------------------------------------------------------------
constexpr VkDeviceSize work_bytes = 4u << 20;

// Before the groups: the most they hold at once is the three buffers of "work"
// ("result-forms" and the render pass group hold two allocations).
void check_memory_limits()
{
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = work_bytes;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer probe = VK_NULL_HANDLE;
    REQUIRE(vkCreateBuffer(device, &info, nullptr, &probe) == VK_SUCCESS);
    VkMemoryRequirements needs{};
    vkGetBufferMemoryRequirements(device, probe, &needs);
    vkDestroyBuffer(device, probe, nullptr);
    const uint32_t type = select_type(needs);
    std::printf("  maxMemoryAllocationCount=%u memory type %u heap=%llu bytes, three "
        "buffers of %llu required bytes\n", max_allocations, type,
        static_cast<unsigned long long>(heap_size(type)),
        static_cast<unsigned long long>(needs.size));
    REQUIRE(max_allocations >= 3);
    REQUIRE(needs.size <= heap_size(type) / 3);
}

void test_availability()
{
    VkQueryPool queries = make_timestamps(4);
    reset_pool(queries, 4);
    // Reset queries are unavailable: nothing but the availability word changes.
    uint64_t data[8];
    std::memset(data, 0xa5, sizeof(data));
    CHECK(vkGetQueryPoolResults(device, queries, 0, 4, sizeof(data), data, 16,
        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) == VK_NOT_READY);
    for (int i = 0; i < 4; ++i)
        CHECK(data[2 * i] == 0xa5a5a5a5a5a5a5a5ull && data[2 * i + 1] == 0);
    VkCommandBuffer commands = new_commands();
    vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, queries, 1);
    vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, 2);
    submit(commands);
    std::memset(data, 0xa5, sizeof(data));
    CHECK(vkGetQueryPoolResults(device, queries, 0, 4, sizeof(data), data, 16,
        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) == VK_NOT_READY);
    for (int i = 0; i < 4; ++i) {
        const bool written = i == 1 || i == 2;
        CHECK(data[2 * i + 1] == (written ? 1u : 0u));
        CHECK(written ? data[2 * i] != 0xa5a5a5a5a5a5a5a5ull && data[2 * i] != 0 :
            data[2 * i] == 0xa5a5a5a5a5a5a5a5ull);
    }
    CHECK(data[4] > data[2]);
    // Written queries stay readable until they are reset.
    const auto again = results(queries, 1, 2);
    CHECK(again[0] == data[2] && again[1] == data[4]);
    reset_pool(queries, 4);
    std::memset(data, 0xa5, sizeof(data));
    CHECK(vkGetQueryPoolResults(device, queries, 0, 4, sizeof(data), data, 16,
        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) == VK_NOT_READY);
    for (int i = 0; i < 4; ++i) CHECK(data[2 * i + 1] == 0);
    vkDestroyQueryPool(device, queries, nullptr);
}

void test_order()
{
    std::vector<VkPipelineStageFlagBits> stages{VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
        VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
        VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT};
    if (queue_flags & VK_QUEUE_COMPUTE_BIT)
        stages.push_back(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    const uint32_t count = 64;
    VkQueryPool queries = make_timestamps(count);
    uint64_t last = 0;
    for (int round = 0; round < 3; ++round) {
        VkCommandBuffer commands = new_commands();
        vkCmdResetQueryPool(commands, queries, 0, count);
        for (uint32_t i = 0; i < count; ++i)
            vkCmdWriteTimestamp(commands, stages[i % stages.size()], queries, i);
        submit(commands);
        const auto values = results(queries, 0, count);
        unsigned not_increasing = 0;
        for (uint32_t i = 0; i < count; ++i) {
            if (values[i] <= last) ++not_increasing;
            last = values[i];
        }
        CHECK(not_increasing == 0);
        std::printf("  round %d: %u stages, first=%llu last=%llu span_ns=%llu "
            "not_increasing=%u\n", round, static_cast<unsigned>(stages.size()),
            static_cast<unsigned long long>(values[0]),
            static_cast<unsigned long long>(values[count - 1]),
            static_cast<unsigned long long>(values[count - 1] - values[0]),
            not_increasing);
    }
    vkDestroyQueryPool(device, queries, nullptr);
}

void test_result_forms()
{
    VkQueryPool queries = make_timestamps(8);
    Buffer target = make_buffer(4096), readback = make_buffer(4096);
    std::memset(target.bytes, 0xa5, 4096);
    std::memset(readback.bytes, 0x11, 4096);
    VkCommandBuffer commands = new_commands();
    vkCmdResetQueryPool(commands, queries, 0, 8);
    for (uint32_t i = 0; i < 6; ++i)
        vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, queries, i);
    // Queries 6 and 7 stay unavailable. A copy may only name queries that an
    // earlier command makes available
    // (VUID-vkCmdCopyQueryPoolResults-None-08752), so each of the four result
    // forms copies written queries only, and waits for them. Unavailable
    // queries are read with vkGetQueryPoolResults below, where that is valid.
    const VkQueryResultFlags wait = VK_QUERY_RESULT_WAIT_BIT;
    vkCmdCopyQueryPoolResults(commands, queries, 0, 6, target.buffer, 64, 24,
        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT | wait);
    vkCmdCopyQueryPoolResults(commands, queries, 3, 3, target.buffer, 1024, 8,
        VK_QUERY_RESULT_WITH_AVAILABILITY_BIT | wait);
    vkCmdCopyQueryPoolResults(commands, queries, 0, 6, target.buffer, 2048, 4, wait);
    vkCmdCopyQueryPoolResults(commands, queries, 0, 6, target.buffer, 3072, 8,
        VK_QUERY_RESULT_64_BIT | wait);
    transfer_order(commands);
    const VkBufferCopy whole{0, 0, 4096};
    vkCmdCopyBuffer(commands, target.buffer, readback.buffer, 1, &whole);
    to_host(commands);
    submit(commands);
    const auto wide = results(queries, 0, 6);
    // The GPU copy of the CPU-written results, against vkGetQueryPoolResults.
    std::vector<uint8_t> expected(4096, 0xa5);
    for (uint32_t i = 0; i < 6; ++i) {
        const uint64_t pair[2] = {wide[i], 1};
        std::memcpy(expected.data() + 64 + i * 24, pair, sizeof(pair));
    }
    for (uint32_t i = 0; i < 3; ++i) {
        const uint32_t pair[2] = {static_cast<uint32_t>(wide[3 + i]), 1};
        std::memcpy(expected.data() + 1024 + i * 8, pair, sizeof(pair));
    }
    for (uint32_t i = 0; i < 6; ++i) {
        const uint32_t low = static_cast<uint32_t>(wide[i]);
        std::memcpy(expected.data() + 2048 + i * 4, &low, sizeof(low));
        std::memcpy(expected.data() + 3072 + i * 8, &wide[i], sizeof(wide[i]));
    }
    CHECK(std::memcmp(readback.bytes, expected.data(), 4096) == 0);
    CHECK(std::memcmp(target.bytes, expected.data(), 4096) == 0);
    // 32-bit results are the low 32 bits.
    uint32_t narrow[6]{};
    CHECK(vkGetQueryPoolResults(device, queries, 0, 6, sizeof(narrow), narrow, 4, 0) ==
        VK_SUCCESS);
    for (uint32_t i = 0; i < 6; ++i)
        CHECK(narrow[i] == static_cast<uint32_t>(wide[i]));
    for (uint32_t i = 1; i < 6; ++i) CHECK(wide[i] > wide[i - 1]);
    // From the host, 32-bit with availability, a written query next to the two
    // that were reset and never written: their value words stay untouched.
    uint32_t partial[6];
    std::memset(partial, 0xa5, sizeof(partial));
    CHECK(vkGetQueryPoolResults(device, queries, 5, 3, sizeof(partial), partial, 8,
        VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) == VK_NOT_READY);
    CHECK(partial[0] == static_cast<uint32_t>(wide[5]) && partial[1] == 1);
    CHECK(partial[2] == 0xa5a5a5a5u && partial[3] == 0);
    CHECK(partial[4] == 0xa5a5a5a5u && partial[5] == 0);
    destroy(target);
    destroy(readback);
    vkDestroyQueryPool(device, queries, nullptr);
}

void test_secondary_and_render_pass()
{
    VkQueryPool queries = make_timestamps(12);
    // A secondary command buffer's timestamps run where it is executed.
    VkCommandBuffer secondary = new_commands(VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    vkCmdWriteTimestamp(secondary, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, 1);
    REQUIRE(vkEndCommandBuffer(secondary) == VK_SUCCESS);
    VkCommandBuffer commands = new_commands();
    vkCmdResetQueryPool(commands, queries, 0, 12);
    vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, 0);
    vkCmdExecuteCommands(commands, 1, &secondary);
    vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, 2);
    submit(commands);
    auto values = results(queries, 0, 3);
    CHECK(values[1] > values[0] && values[2] > values[1]);
    vkFreeCommandBuffers(device, pool, 1, &secondary);

    // Inside a render pass, between commands that do GPU work. First, what the
    // pass uses must be within what the driver reports: a linear RGBA8 color
    // attachment that can be copied from, 64 x 64, one sample.
    VkFormatProperties format_support{};
    instance_command<PFN_vkGetPhysicalDeviceFormatProperties>(
        "vkGetPhysicalDeviceFormatProperties")(physical, VK_FORMAT_R8G8B8A8_UNORM,
        &format_support);
    REQUIRE(format_support.linearTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
    VkImageFormatProperties image_support{};
    REQUIRE(instance_command<PFN_vkGetPhysicalDeviceImageFormatProperties>(
        "vkGetPhysicalDeviceImageFormatProperties")(physical, VK_FORMAT_R8G8B8A8_UNORM,
        VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0,
        &image_support) == VK_SUCCESS);
    REQUIRE(image_support.maxExtent.width >= 64 && image_support.maxExtent.height >= 64 &&
        image_support.maxMipLevels >= 1 && image_support.maxArrayLayers >= 1 &&
        (image_support.sampleCounts & VK_SAMPLE_COUNT_1_BIT));
    VkPhysicalDeviceProperties reported{};
    instance_command<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties")(
        physical, &reported);
    REQUIRE(reported.limits.maxImageDimension2D >= 64 &&
        reported.limits.maxFramebufferWidth >= 64 &&
        reported.limits.maxFramebufferHeight >= 64 &&
        reported.limits.maxFramebufferLayers >= 1 &&
        reported.limits.maxColorAttachments >= 1);
    std::printf("  reported for the pass: linear features=0x%x image maxExtent=%ux%u "
        "maxFramebuffer=%ux%u maxColorAttachments=%u\n",
        format_support.linearTilingFeatures, image_support.maxExtent.width,
        image_support.maxExtent.height, reported.limits.maxFramebufferWidth,
        reported.limits.maxFramebufferHeight, reported.limits.maxColorAttachments);
    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = VK_FORMAT_R8G8B8A8_UNORM;
    image_info.extent = {64, 64, 1};
    image_info.mipLevels = image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_LINEAR;
    image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImage image = VK_NULL_HANDLE;
    REQUIRE(vkCreateImage(device, &image_info, nullptr, &image) == VK_SUCCESS);
    VkMemoryRequirements needs{};
    vkGetImageMemoryRequirements(device, image, &needs);
    const VkDeviceMemory memory = allocate_memory(needs);
    REQUIRE(vkBindImageMemory(device, image, memory, 0) == VK_SUCCESS);
    VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view_info.image = image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = VK_FORMAT_R8G8B8A8_UNORM;
    view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view = VK_NULL_HANDLE;
    REQUIRE(vkCreateImageView(device, &view_info, nullptr, &view) == VK_SUCCESS);
    VkAttachmentDescription attachment{0, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT,
        VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
        VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
    const VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &reference;
    // The pass's color writes become visible to the copy after it.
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
    REQUIRE(vkCreateRenderPass(device, &pass_info, nullptr, &pass) == VK_SUCCESS);
    VkFramebufferCreateInfo framebuffer_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer_info.renderPass = pass;
    framebuffer_info.attachmentCount = 1;
    framebuffer_info.pAttachments = &view;
    framebuffer_info.width = framebuffer_info.height = 64;
    framebuffer_info.layers = 1;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    REQUIRE(vkCreateFramebuffer(device, &framebuffer_info, nullptr, &framebuffer) ==
        VK_SUCCESS);
    commands = new_commands();
    vkCmdResetQueryPool(commands, queries, 0, 12);
    vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, queries, 3);
    VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    begin.renderPass = pass;
    begin.framebuffer = framebuffer;
    begin.renderArea = {{0, 0}, {64, 64}};
    VkClearValue value{};
    begin.clearValueCount = 1;
    begin.pClearValues = &value;
    vkCmdBeginRenderPass(commands, &begin, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, queries, 4);
    VkClearAttachment clear{};
    clear.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    clear.clearValue.color.float32[0] = 1.0f;
    clear.clearValue.color.float32[3] = 1.0f;
    const VkClearRect rect{{{0, 0}, {64, 64}}, 0, 1};
    vkCmdClearAttachments(commands, 1, &clear, 1, &rect);
    vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        queries, 5);
    vkCmdEndRenderPass(commands);
    vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, 6);
    Buffer pixels = make_buffer(64 * 64 * 4);
    std::memset(pixels.bytes, 0x5a, 64 * 64 * 4);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {64, 64, 1};
    copy_image_to_buffer(commands, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        pixels.buffer, 1, &region);
    to_host(commands);
    submit(commands);
    values = results(queries, 3, 4);
    CHECK(values[1] > values[0] && values[2] > values[1] && values[3] > values[2]);
    std::printf("  render pass: begin..draw=%llu ns, draw=%llu ns, end=%llu ns\n",
        static_cast<unsigned long long>(values[1] - values[0]),
        static_cast<unsigned long long>(values[2] - values[1]),
        static_cast<unsigned long long>(values[3] - values[2]));
#ifndef OSVGPU_TEST_FAKE_KMT
    // The work between the timestamps happened: every pixel is the cleared red.
    unsigned wrong = 0;
    for (unsigned i = 0; i < 64 * 64; ++i)
        if (std::memcmp(pixels.bytes + 4 * i, "\xff\x00\x00\xff", 4)) ++wrong;
    CHECK(wrong == 0);
#endif
    destroy(pixels);
    vkDestroyFramebuffer(device, framebuffer, nullptr);
    vkDestroyRenderPass(device, pass, nullptr);
    vkDestroyImageView(device, view, nullptr);
    vkDestroyImage(device, image, nullptr);
    free_memory(memory, needs.size);
    vkDestroyQueryPool(device, queries, nullptr);
}

#ifndef OSVGPU_TEST_FAKE_KMT
// The period against the host clock. The first timestamp is taken somewhere
// inside submission A's bracket and the second inside B's, so the GPU time
// between them lies between (B's start - A's end) and (B's end - A's start).
// That containment must hold every time. How much it proves depends on the
// width of the window, which a slow host round trip widens, so one of the
// windows has to be narrow.
void test_period()
{
    VkQueryPool queries = make_timestamps(2);
    double narrowest = 1e9;
    for (const DWORD sleep_ms : {1000u, 250u, 2000u, 2000u, 2000u}) {
        reset_pool(queries, 2);
        Bracket a{}, b{};
        VkCommandBuffer commands = new_commands();
        vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, 0);
        submit(commands, &a);
        Sleep(sleep_ms);
        commands = new_commands();
        vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, 1);
        submit(commands, &b);
        const auto values = results(queries, 0, 2);
        const double gpu = static_cast<double>(values[1] - values[0]) * 1.0; // period 1 ns
        const double low = ticks_to_ns(b.before - a.after);
        const double high = ticks_to_ns(b.after - a.before);
        // 0.2 percent for the difference between the two oscillators.
        CHECK(values[1] > values[0]);
        CHECK(gpu >= low * 0.998 && gpu <= high * 1.002);
        if ((high - low) / low < narrowest) narrowest = (high - low) / low;
        std::printf("  slept %lu ms: gpu=%.0f ns host-bracket=[%.0f, %.0f] ns "
            "width=%.2f%% gpu/mid=%.5f\n", sleep_ms, gpu, low, high,
            100.0 * (high - low) / low, gpu / (0.5 * (low + high)));
    }
    CHECK(narrowest < 0.01);
    std::printf("  narrowest window %.3f%%\n", 100.0 * narrowest);
    vkDestroyQueryPool(device, queries, nullptr);
}

// Timestamps around known work: the intervals grow with the work, the work
// happened, and all of it lies inside the submission's host bracket.
void test_work()
{
    constexpr VkDeviceSize size = work_bytes;
    Buffer source = make_buffer(size), a = make_buffer(size), b = make_buffer(size);
    for (VkDeviceSize i = 0; i < size; ++i)
        source.bytes[i] = static_cast<uint8_t>(i * 131u + (i >> 11));
    VkQueryPool queries = make_timestamps(5);
    // An untimed copy into each destination first: the first use of a buffer
    // costs far more than later ones and would distort the smaller interval.
    {
        VkCommandBuffer commands = new_commands();
        const VkBufferCopy whole{0, 0, size};
        vkCmdCopyBuffer(commands, source.buffer, a.buffer, 1, &whole);
        vkCmdCopyBuffer(commands, source.buffer, b.buffer, 1, &whole);
        to_host(commands);
        submit(commands);
    }
    // Every packet of these copies is waited for by the CPU, so a single
    // interval can be stretched by the host. How the work scales is therefore
    // judged on the shortest of five attempts of each interval; ordering, the
    // empty interval and the host bound hold in every attempt.
    uint64_t shortest_two = UINT64_MAX, shortest_eight = UINT64_MAX;
    for (int attempt = 0; attempt < 5; ++attempt) {
        std::memset(a.bytes, 0, size);
        std::memset(b.bytes, 0, size);
        VkCommandBuffer commands = new_commands();
        vkCmdResetQueryPool(commands, queries, 0, 5);
        const VkBufferCopy whole{0, 0, size};
        vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, queries, 0);
        vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, queries, 1);
        for (int i = 0; i < 2; ++i) {
            vkCmdCopyBuffer(commands, source.buffer, a.buffer, 1, &whole);
            transfer_order(commands);
        }
        vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, queries, 2);
        for (int i = 0; i < 8; ++i) {
            vkCmdCopyBuffer(commands, source.buffer, b.buffer, 1, &whole);
            transfer_order(commands);
        }
        vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, queries, 3);
        vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, 4);
        to_host(commands);
        Bracket bracket{};
        submit(commands, &bracket);
        const auto v = results(queries, 0, 5);
        const uint64_t empty = v[1] - v[0], two = v[2] - v[1], eight = v[3] - v[2];
        const double host = ticks_to_ns(bracket.after - bracket.before);
        for (int i = 1; i < 5; ++i) CHECK(v[i] > v[i - 1]);
        CHECK(two > 10 * empty);          // copies take far longer than nothing
        CHECK(eight > 10 * empty);
        if (two < shortest_two) shortest_two = two;
        if (eight < shortest_eight) shortest_eight = eight;
        CHECK(static_cast<double>(v[4] - v[0]) <= host * 1.002);
        CHECK(std::memcmp(a.bytes, source.bytes, size) == 0);
        CHECK(std::memcmp(b.bytes, source.bytes, size) == 0);
        std::printf("  attempt %d: empty=%llu ns, 2x4MiB=%llu ns, 8x4MiB=%llu ns, "
            "ratio=%.2f, all=%llu ns, submission=%.0f ns\n", attempt,
            static_cast<unsigned long long>(empty),
            static_cast<unsigned long long>(two),
            static_cast<unsigned long long>(eight),
            static_cast<double>(eight) / static_cast<double>(two),
            static_cast<unsigned long long>(v[4] - v[0]), host);
    }
    // Four times the work takes at least twice the time.
    CHECK(shortest_eight > 2 * shortest_two);
    std::printf("  shortest: 2x4MiB=%llu ns, 8x4MiB=%llu ns, ratio=%.2f\n",
        static_cast<unsigned long long>(shortest_two),
        static_cast<unsigned long long>(shortest_eight),
        static_cast<double>(shortest_eight) / static_cast<double>(shortest_two));
    destroy(source);
    destroy(a);
    destroy(b);
    vkDestroyQueryPool(device, queries, nullptr);
}
#endif

} // namespace

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const char *only = nullptr;
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo instance_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instance_info.pApplicationInfo = &application;
#ifdef OSVGPU_TEST_FAKE_KMT
    if (argc == 2 && !std::strncmp(argv[1], "--only=", 7)) only = argv[1] + 7;
    gipa = vk_icdGetInstanceProcAddr;
    osvgpu_fake_kmt::graphics_capable = true;
    osvgpu_fake_kmt::accept_other_packets = true;
    osvgpu_fake_kmt::readable_locks = true;
    osvgpu_fake_kmt::extra_adapter_bits3 = OSVGPU_UMD_FEATURE3_VULKAN_TIMESTAMP;
    osvgpu_fake_kmt::extra_adapter_bits = OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK | OSVGPU_UMD_FEATURE2_SPIRV_INDEXED |
        OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED;
    std::puts("mode=offline-fixture (controlled GPU clock)");
#else
    vulkan_probe::Arguments args;
    if (!vulkan_probe::parse(argc, argv,
            {1, {"availability", "order", "result-forms", "secondary-and-render-pass", "period", "work"}}, args))
        return vulkan_probe::finish("arguments", 2);
    if (probe_running_under_wine())
        return vulkan_probe::finish("native Vulkan on Wine", 2);
    only = args.only;
    HMODULE loader = LoadLibraryA(args.positional[0]);
    if (!loader)
        return vulkan_probe::finish("vulkan setup", 2);
    gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void *>(GetProcAddress(loader, "vkGetInstanceProcAddr")));
    if (!gipa)
        return vulkan_probe::finish("vulkan setup", 2);
    std::puts("mode=native (installed driver)");
#endif
    auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(
        reinterpret_cast<void *>(gipa(VK_NULL_HANDLE, "vkCreateInstance")));
    REQUIRE(create_instance(&instance_info, nullptr, &instance) == VK_SUCCESS);
#ifdef OSVGPU_TEST_FAKE_KMT
    static const osvgpu_vulkan_discovery_backend backend{nullptr, osvgpu_fake_kmt::adapter_at,
        osvgpu_fake_kmt::probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(instance, &backend);
#endif
    uint32_t count = 1;
    REQUIRE(instance_command<PFN_vkEnumeratePhysicalDevices>("vkEnumeratePhysicalDevices")(
        instance, &count, &physical) == VK_SUCCESS && count == 1);

    group = "limits";
    VkPhysicalDeviceProperties properties{};
    instance_command<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties")(
        physical, &properties);
    uint32_t families = 1;
    VkQueueFamilyProperties family{};
    instance_command<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        "vkGetPhysicalDeviceQueueFamilyProperties")(physical, &families, &family);
    queue_flags = family.queueFlags;
    std::printf("device=%s vendor=%04x device_id=%04x queue-flags=0x%x "
        "timestampValidBits=%u timestampPeriod=%g timestampComputeAndGraphics=%u\n",
        properties.deviceName, properties.vendorID, properties.deviceID, queue_flags,
        family.timestampValidBits, properties.limits.timestampPeriod,
        properties.limits.timestampComputeAndGraphics);
    REQUIRE(families == 1 && (queue_flags & VK_QUEUE_GRAPHICS_BIT));
    CHECK(family.timestampValidBits == 64);
    CHECK(properties.limits.timestampPeriod == 1.0f);
    CHECK(properties.limits.timestampComputeAndGraphics == VK_TRUE);
    std::printf("%s limits timestampValidBits timestampPeriod timestampComputeAndGraphics\n",
        failures ? "FAIL" : "PASS");

    instance_command<PFN_vkGetPhysicalDeviceMemoryProperties>(
        "vkGetPhysicalDeviceMemoryProperties")(physical, &memory_properties);
    max_allocations = properties.limits.maxMemoryAllocationCount;
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    REQUIRE(instance_command<PFN_vkCreateDevice>("vkCreateDevice")(physical, &device_info,
        nullptr, &device) == VK_SUCCESS);
    auto get_device_proc =
        instance_command<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr");
#define LOAD(name) vk##name = reinterpret_cast<PFN_vk##name>( \
        reinterpret_cast<void *>(get_device_proc(device, "vk" #name))); REQUIRE(vk##name);
    DEVICE_COMMANDS(LOAD)
#undef LOAD
    auto vkCmdCopyImageToBuffer = reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(
        reinterpret_cast<void *>(get_device_proc(device, "vkCmdCopyImageToBuffer")));
    REQUIRE(vkCmdCopyImageToBuffer);
    copy_image_to_buffer = vkCmdCopyImageToBuffer;
    vkGetDeviceQueue(device, 0, 0, &queue);
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    REQUIRE(vkCreateCommandPool(device, &pool_info, nullptr, &pool) == VK_SUCCESS);
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    REQUIRE(vkCreateFence(device, &fence_info, nullptr, &fence) == VK_SUCCESS);

    group = "memory-limits";
    {
        const unsigned before = failures;
        check_memory_limits();
        std::printf("%s memory-limits maxMemoryAllocationCount and heap capacity\n",
            failures == before ? "PASS" : "FAIL");
    }

    struct Group { const char *name; void (*run)(); };
    const Group groups[] = {{"availability", test_availability}, {"order", test_order},
        {"result-forms", test_result_forms},
        {"secondary-and-render-pass", test_secondary_and_render_pass},
#ifndef OSVGPU_TEST_FAKE_KMT
        {"period", test_period}, {"work", test_work},
#endif
    };
    unsigned ran = 0;
    for (const Group &item : groups) {
        if (only && std::strcmp(only, item.name)) continue;
        group = item.name;
        std::printf("group %s\n", group);
        const unsigned before = failures;
        item.run();
        std::printf("%s %s vkCmdWriteTimestamp\n",
            failures == before ? "PASS" : "FAIL", item.name);
        ++ran;
    }
#ifdef OSVGPU_TEST_FAKE_KMT
    if (!ran) { std::puts("RESULT fail: unknown group"); return 2; }
#else
    if (!ran)
        return vulkan_probe::finish("arguments", 2);
#endif

#ifdef OSVGPU_TEST_FAKE_KMT
    // Offline only: a report the GPU did not write must not become a result.
    group = "lost-report";
    {
        VkQueryPool queries = make_timestamps(1);
        reset_pool(queries, 1);
        osvgpu_fake_kmt::lose_timestamp_report = true;
        VkCommandBuffer commands = new_commands();
        vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, 0);
        REQUIRE(vkEndCommandBuffer(commands) == VK_SUCCESS);
        const unsigned before = failures;
        CHECK(try_submit(commands) == VK_ERROR_DEVICE_LOST);
        uint64_t result[2] = {7, 7};
        CHECK(vkGetQueryPoolResults(device, queries, 0, 1, sizeof(result), result, 16,
            VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) ==
            VK_ERROR_DEVICE_LOST);
        CHECK(result[0] == 7 && result[1] == 7);
        std::printf("%s lost-report (offline control)\n",
            failures == before ? "PASS" : "FAIL");
        vkDestroyQueryPool(device, queries, nullptr);
    }
    CHECK(osvgpu_fake_kmt::rejected_renders == 0);
    std::printf("fake KMT: timestamps=%lu rejected=%lu\n", osvgpu_fake_kmt::timestamps,
        osvgpu_fake_kmt::rejected_renders);
#endif
    vkDestroyFence(device, fence, nullptr);
    vkDestroyCommandPool(device, pool, nullptr);
    vkDestroyDevice(device, nullptr);
    instance_command<PFN_vkDestroyInstance>("vkDestroyInstance")(instance, nullptr);
    std::printf("RESULT %s: checks=%u failures=%u submissions=%u\n",
        failures ? "fail" : "pass", checks, failures, submissions);
#ifndef OSVGPU_TEST_FAKE_KMT
    return vulkan_probe::finish("vulkan checks", failures ? 1 : 0);
#else
    return failures ? 1 : 0;
#endif
}
