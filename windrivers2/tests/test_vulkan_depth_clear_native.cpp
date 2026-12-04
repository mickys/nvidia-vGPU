// SPDX-License-Identifier: MIT
// vkCmdClearDepthStencilImage on the installed driver, through the loader's own
// discovery. The GPU clears D16_UNORM images and copies them back into a
// buffer; every texel of the copied rectangle and every other byte of the
// buffer is compared.
//
//   test_vulkan_depth_clear_native.exe <vulkan-1.dll> [--only=<group>]
//
// Groups: values, extents, ranges-and-order, attachment-rects.
//
// A uniform clear reads back the same in any texel order, so the last group
// gives the image known non-uniform contents through the 3D engine (rectangle
// clears inside a render pass, over a standalone clear) and compares each
// texel. That checks where the copy reads from, and that the render pass sees
// what vkCmdClearDepthStencilImage wrote.
//
// The adapter needs the SPIR-V depth draw path and the private D16 readback
// (miniport built with OSVGPU_INTERNAL_SPIRV_SUBMIT=1 and
// OSVGPU_INTERNAL_D16_READBACK=1). Exit code 2 means the device does not offer
// the readback; nothing is claimed then.
//
// The offline fixture of the same command is test_vulkan_clear_depth_stencil.cpp,
// which cannot show what the GPU writes.
#define VK_NO_PROTOTYPES
#include "vulkan_native_probe.hpp"
#include <windows.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <vector>

namespace {

unsigned checks, failures, submissions;
unsigned long long texels_compared;
const char *group = "setup";

#define CHECK(expression) do { ++checks; if (!(expression)) { ++failures; \
    if (failures <= 40) std::printf("FAIL [%s] line %d: %s\n", group, __LINE__, \
        #expression); } } while (0)
void report_fatal()
{
    TerminateProcess(GetCurrentProcess(),
        static_cast<UINT>(vulkan_probe::finish("vulkan checks", 1)));
}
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
uint32_t host_type = UINT32_MAX;

#define DEVICE_COMMANDS(X) \
    X(DestroyDevice) X(GetDeviceQueue) X(QueueSubmit) X(CreateFence) X(DestroyFence) \
    X(WaitForFences) X(ResetFences) X(CreateCommandPool) X(DestroyCommandPool) \
    X(AllocateCommandBuffers) X(FreeCommandBuffers) X(BeginCommandBuffer) \
    X(EndCommandBuffer) X(CmdExecuteCommands) X(CmdPipelineBarrier) X(CreateImage) \
    X(DestroyImage) X(GetImageMemoryRequirements) X(BindImageMemory) X(CreateBuffer) \
    X(DestroyBuffer) X(GetBufferMemoryRequirements) X(BindBufferMemory) \
    X(AllocateMemory) X(FreeMemory) X(MapMemory) X(UnmapMemory) \
    X(CmdClearDepthStencilImage) X(CmdCopyImageToBuffer) X(CreateImageView) \
    X(DestroyImageView) X(CreateRenderPass) X(DestroyRenderPass) X(CreateFramebuffer) \
    X(DestroyFramebuffer) X(CmdBeginRenderPass) X(CmdEndRenderPass) X(CmdClearAttachments)
#define DECLARE(name) PFN_vk##name vk##name;
DEVICE_COMMANDS(DECLARE)
#undef DECLARE

template <class T> T instance_command(const char *name)
{
    return reinterpret_cast<T>(reinterpret_cast<void *>(gipa(instance, name)));
}

// UNORM16 of a clear depth. The specification allows either neighbor of a value
// that is not representable, so only a representable value has one answer.
bool matches_depth(uint16_t got, float depth)
{
    const double scaled = static_cast<double>(depth) * 65535.0;
    // A float that stands for k/65535 is within 0.01 of k.
    const double nearest = std::floor(scaled + 0.5);
    if (std::fabs(scaled - nearest) < 0.01) return got == static_cast<int>(nearest);
    return std::fabs(static_cast<double>(got) - scaled) < 1.0;
}

struct Allocation {
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint8_t *bytes = nullptr;
    VkDeviceSize size = 0;
};

Allocation allocate(const VkMemoryRequirements &needs, bool map)
{
    Allocation out;
    out.size = needs.size;
    REQUIRE(needs.memoryTypeBits & (1u << host_type));
    VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    info.allocationSize = needs.size;
    info.memoryTypeIndex = host_type;
    REQUIRE(vkAllocateMemory(device, &info, nullptr, &out.memory) == VK_SUCCESS);
    if (map) {
        void *pointer = nullptr;
        REQUIRE(vkMapMemory(device, out.memory, 0, VK_WHOLE_SIZE, 0, &pointer) == VK_SUCCESS);
        out.bytes = static_cast<uint8_t *>(pointer);
    }
    return out;
}

struct Depth {
    VkImage image = VK_NULL_HANDLE;
    Allocation memory;
    uint32_t width = 0, height = 0;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
};

Depth make_depth(uint32_t width, uint32_t height, VkImageUsageFlags extra = 0)
{
    Depth out;
    out.width = width;
    out.height = height;
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_D16_UNORM;
    info.extent = {width, height, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | extra;
    REQUIRE(vkCreateImage(device, &info, nullptr, &out.image) == VK_SUCCESS);
    VkMemoryRequirements needs{};
    vkGetImageMemoryRequirements(device, out.image, &needs);
    out.memory = allocate(needs, false);
    REQUIRE(vkBindImageMemory(device, out.image, out.memory.memory, 0) == VK_SUCCESS);
    return out;
}

void destroy(Depth &depth)
{
    vkDestroyImage(device, depth.image, nullptr);
    vkFreeMemory(device, depth.memory.memory, nullptr);
    depth = {};
}

struct Readback {
    VkBuffer buffer = VK_NULL_HANDLE;
    Allocation memory;
    VkDeviceSize size = 0;
};

Readback make_readback(VkDeviceSize size)
{
    Readback out;
    out.size = size;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size;
    info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    REQUIRE(vkCreateBuffer(device, &info, nullptr, &out.buffer) == VK_SUCCESS);
    VkMemoryRequirements needs{};
    vkGetBufferMemoryRequirements(device, out.buffer, &needs);
    out.memory = allocate(needs, true);
    REQUIRE(vkBindBufferMemory(device, out.buffer, out.memory.memory, 0) == VK_SUCCESS);
    return out;
}

void destroy(Readback &readback)
{
    vkUnmapMemory(device, readback.memory.memory);
    vkDestroyBuffer(device, readback.buffer, nullptr);
    vkFreeMemory(device, readback.memory.memory, nullptr);
    readback = {};
}

VkCommandBuffer new_commands(VkCommandBufferLevel level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
    VkCommandBufferUsageFlags usage = 0)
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
    begin.flags = usage;
    REQUIRE(vkBeginCommandBuffer(out, &begin) == VK_SUCCESS);
    return out;
}

void submit(VkCommandBuffer commands)
{
    VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    memory.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    memory.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &memory, 0, nullptr, 0, nullptr);
    REQUIRE(vkEndCommandBuffer(commands) == VK_SUCCESS);
    VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    info.commandBufferCount = 1;
    info.pCommandBuffers = &commands;
    REQUIRE(vkQueueSubmit(queue, 1, &info, fence) == VK_SUCCESS);
    REQUIRE(vkWaitForFences(device, 1, &fence, VK_TRUE, 10000000000ull) == VK_SUCCESS);
    REQUIRE(vkResetFences(device, 1, &fence) == VK_SUCCESS);
    vkFreeCommandBuffers(device, pool, 1, &commands);
    ++submissions;
}

const VkImageSubresourceRange whole_range{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};

void depth_barrier(VkCommandBuffer commands, Depth &depth, VkImageLayout layout,
    VkPipelineStageFlags source_stages, VkAccessFlags source_access,
    VkPipelineStageFlags destination_stages, VkAccessFlags destination_access)
{
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcAccessMask = source_access;
    barrier.dstAccessMask = destination_access;
    barrier.oldLayout = depth.layout;
    barrier.newLayout = layout;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = depth.image;
    barrier.subresourceRange = whole_range;
    vkCmdPipelineBarrier(commands, source_stages, destination_stages, 0, 0, nullptr, 0,
        nullptr, 1, &barrier);
    depth.layout = layout;
}

// A dependency between two transfer accesses of the image, with or without a
// layout change: earlier writes become visible to later transfer reads and
// writes, and later writes wait for earlier reads. Needed between any two
// accesses of the same image of which one writes.
void transition(VkCommandBuffer commands, Depth &depth, VkImageLayout layout)
{
    depth_barrier(commands, depth, layout, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
}

constexpr VkPipelineStageFlags depth_stages =
    VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
    VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;

void clear(VkCommandBuffer commands, Depth &depth, float value,
    const VkImageSubresourceRange *ranges = &whole_range, uint32_t count = 1)
{
    const VkClearDepthStencilValue clear_value{value, 0};
    vkCmdClearDepthStencilImage(commands, depth.image, depth.layout, &clear_value,
        count, ranges);
}

// One rectangle of the image into a padded part of a buffer.
struct Rectangle { uint32_t x, y, width, height, row_length, offset; };

void copy_out(VkCommandBuffer commands, const Depth &depth, const Readback &readback,
    const Rectangle &r)
{
    VkBufferImageCopy region{};
    region.bufferOffset = r.offset;
    region.bufferRowLength = r.row_length;
    region.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
    region.imageOffset = {static_cast<int32_t>(r.x), static_cast<int32_t>(r.y), 0};
    region.imageExtent = {r.width, r.height, 1};
    vkCmdCopyImageToBuffer(commands, depth.image, depth.layout, readback.buffer, 1, &region);
}

constexpr uint8_t poison = 0xa5;

// Every texel of the rectangle holds the depth; every other byte is untouched.
bool verify(const Readback &readback, const Rectangle &r, float depth, const char *label)
{
    const uint32_t row_length = r.row_length ? r.row_length : r.width;
    std::vector<uint8_t> inside(static_cast<size_t>(readback.size), 0);
    unsigned long long wrong = 0, outside = 0;
    uint16_t first_wrong = 0, sample = 0;
    for (uint32_t row = 0; row < r.height; ++row)
        for (uint32_t column = 0; column < r.width; ++column) {
            const size_t at = r.offset + (static_cast<size_t>(row) * row_length + column) * 2;
            uint16_t got = 0;
            std::memcpy(&got, readback.memory.bytes + at, 2);
            inside[at] = inside[at + 1] = 1;
            ++texels_compared;
            if (!row && !column) sample = got;
            // One clear value for the whole image: all texels are equal.
            if (!matches_depth(got, depth) || got != sample) {
                if (!wrong) first_wrong = got;
                ++wrong;
            }
        }
    for (size_t at = 0; at < readback.size; ++at)
        if (!inside[at] && readback.memory.bytes[at] != poison) ++outside;
    CHECK(wrong == 0);
    CHECK(outside == 0);
    std::printf("  %s: depth=%.9g texel=%u rect=%u,%u %ux%u wrong=%llu first_wrong=%u "
        "bytes_outside_changed=%llu\n", label, depth, sample, r.x, r.y, r.width, r.height,
        wrong, first_wrong, outside);
    return !wrong && !outside;
}

VkDeviceSize padded_bytes(const Rectangle &r)
{
    return r.offset + static_cast<VkDeviceSize>(r.row_length ? r.row_length : r.width) *
        r.height * 2 + 256;
}

// Clears one image in its own submission and reads the rectangle back.
void clear_and_check(Depth &depth, VkImageLayout layout, float value, const Rectangle &r,
    const char *label, const VkImageSubresourceRange *ranges = &whole_range,
    uint32_t count = 1)
{
    Readback readback = make_readback(padded_bytes(r));
    std::memset(readback.memory.bytes, poison, static_cast<size_t>(readback.size));
    VkCommandBuffer commands = new_commands();
    transition(commands, depth, layout);
    clear(commands, depth, value, ranges, count);
    transition(commands, depth, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    copy_out(commands, depth, readback, r);
    submit(commands);
    verify(readback, r, value, label);
    destroy(readback);
}

void test_values()
{
    group = "values";
    std::printf("group %s\n", group);
    Depth depth = make_depth(64, 64);
    const Rectangle whole{0, 0, 64, 64, 0, 0};
    // Each differs from the one before, so a clear that does nothing fails.
    const float values[] = {0.0f, 1.0f, 0.5f, 0.25f, 1.0f / 65535.0f,
        65534.0f / 65535.0f, 12345.0f / 65535.0f, 0.75f, 0.1f, 43690.0f / 65535.0f};
    for (const auto layout : {VK_IMAGE_LAYOUT_GENERAL,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL})
        for (const float value : values)
            clear_and_check(depth, layout, value, whole,
                layout == VK_IMAGE_LAYOUT_GENERAL ? "general" : "transfer-dst");
    destroy(depth);
}

void test_extents()
{
    group = "extents";
    std::printf("group %s\n", group);
    const uint32_t sizes[][2] = {{1, 1}, {7, 5}, {31, 33}, {64, 1}, {1, 64},
        {65, 17}, {128, 128}, {257, 129}, {640, 480}, {1024, 768}};
    float value = 0.125f;
    for (const auto &size : sizes) {
        VkImageFormatProperties limits{};
        auto query = instance_command<PFN_vkGetPhysicalDeviceImageFormatProperties>(
            "vkGetPhysicalDeviceImageFormatProperties");
        REQUIRE(query(physical, VK_FORMAT_D16_UNORM, VK_IMAGE_TYPE_2D,
            VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0, &limits) == VK_SUCCESS);
        if (size[0] > limits.maxExtent.width || size[1] > limits.maxExtent.height) {
            std::printf("  %ux%u above maxExtent %ux%u: not run\n", size[0], size[1],
                limits.maxExtent.width, limits.maxExtent.height);
            continue;
        }
        Depth depth = make_depth(size[0], size[1]);
        const Rectangle whole{0, 0, size[0], size[1], 0, 0};
        clear_and_check(depth, VK_IMAGE_LAYOUT_GENERAL, value, whole, "whole");
        // A second value, read through a padded sub-rectangle at the far corner.
        value += 0.0625f;
        const uint32_t x = size[0] / 2, y = size[1] / 2;
        const Rectangle part{x, y, size[0] - x, size[1] - y, size[0] - x + 3, 12};
        clear_and_check(depth, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, value, part,
            "padded-corner");
        value += 0.0078125f;
        destroy(depth);
    }
}

void test_ranges_and_order()
{
    group = "ranges-and-order";
    std::printf("group %s\n", group);
    Depth depth = make_depth(96, 80);
    const Rectangle whole{0, 0, 96, 80, 0, 0};
    const VkImageSubresourceRange ranges[] = {
        {VK_IMAGE_ASPECT_DEPTH_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, 1},
        {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, VK_REMAINING_ARRAY_LAYERS},
        {VK_IMAGE_ASPECT_DEPTH_BIT, 0, VK_REMAINING_MIP_LEVELS, 0,
            VK_REMAINING_ARRAY_LAYERS},
    };
    float value = 0.3f;
    for (const auto &range : ranges) {
        clear_and_check(depth, VK_IMAGE_LAYOUT_GENERAL, value, whole, "remaining-range",
            &range, 1);
        value += 0.05f;
    }
    clear_and_check(depth, VK_IMAGE_LAYOUT_GENERAL, 0.9f, whole, "three-ranges", ranges, 3);

    // Two clears and two copies in one command buffer: each copy sees the clear
    // recorded just before it.
    const Readback first = make_readback(padded_bytes(whole));
    const Readback second = make_readback(padded_bytes(whole));
    std::memset(first.memory.bytes, poison, static_cast<size_t>(first.size));
    std::memset(second.memory.bytes, poison, static_cast<size_t>(second.size));
    VkCommandBuffer commands = new_commands();
    transition(commands, depth, VK_IMAGE_LAYOUT_GENERAL);
    clear(commands, depth, 0.2f);
    transition(commands, depth, VK_IMAGE_LAYOUT_GENERAL); // write, then read
    copy_out(commands, depth, first, whole);
    transition(commands, depth, VK_IMAGE_LAYOUT_GENERAL); // read, then write
    clear(commands, depth, 0.7f);
    transition(commands, depth, VK_IMAGE_LAYOUT_GENERAL); // write, then write
    clear(commands, depth, 0.6f);
    transition(commands, depth, VK_IMAGE_LAYOUT_GENERAL);
    copy_out(commands, depth, second, whole);
    submit(commands);
    verify(first, whole, 0.2f, "ordered-first");
    verify(second, whole, 0.6f, "ordered-last-clear-wins");

    // Two images keep their own contents.
    Depth other = make_depth(96, 80);
    std::memset(first.memory.bytes, poison, static_cast<size_t>(first.size));
    std::memset(second.memory.bytes, poison, static_cast<size_t>(second.size));
    commands = new_commands();
    transition(commands, depth, VK_IMAGE_LAYOUT_GENERAL);
    transition(commands, other, VK_IMAGE_LAYOUT_GENERAL);
    clear(commands, depth, 0.35f);
    clear(commands, other, 0.85f);
    transition(commands, depth, VK_IMAGE_LAYOUT_GENERAL);
    transition(commands, other, VK_IMAGE_LAYOUT_GENERAL);
    copy_out(commands, depth, first, whole);
    copy_out(commands, other, second, whole);
    submit(commands);
    verify(first, whole, 0.35f, "two-images-a");
    verify(second, whole, 0.85f, "two-images-b");

    // A secondary command buffer, replayed twice around a primary clear.
    commands = new_commands(VK_COMMAND_BUFFER_LEVEL_SECONDARY,
        VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT);
    clear(commands, depth, 0.45f);
    REQUIRE(vkEndCommandBuffer(commands) == VK_SUCCESS);
    const VkCommandBuffer secondary = commands;
    std::memset(first.memory.bytes, poison, static_cast<size_t>(first.size));
    std::memset(second.memory.bytes, poison, static_cast<size_t>(second.size));
    commands = new_commands();
    transition(commands, depth, VK_IMAGE_LAYOUT_GENERAL);
    vkCmdExecuteCommands(commands, 1, &secondary);
    transition(commands, depth, VK_IMAGE_LAYOUT_GENERAL);
    copy_out(commands, depth, first, whole);
    transition(commands, depth, VK_IMAGE_LAYOUT_GENERAL);
    clear(commands, depth, 0.15f);
    transition(commands, depth, VK_IMAGE_LAYOUT_GENERAL);
    vkCmdExecuteCommands(commands, 1, &secondary);
    transition(commands, depth, VK_IMAGE_LAYOUT_GENERAL);
    copy_out(commands, depth, second, whole);
    submit(commands);
    verify(first, whole, 0.45f, "secondary-first");
    verify(second, whole, 0.45f, "secondary-replayed");
    vkFreeCommandBuffers(device, pool, 1, &secondary);
    Readback a = first, b = second;
    destroy(a);
    destroy(b);
    destroy(other);
    destroy(depth);
}

bool inside(const VkRect2D &area, uint32_t x, uint32_t y)
{
    return x >= static_cast<uint32_t>(area.offset.x) &&
        x < static_cast<uint32_t>(area.offset.x) + area.extent.width &&
        y >= static_cast<uint32_t>(area.offset.y) &&
        y < static_cast<uint32_t>(area.offset.y) + area.extent.height;
}

// Every texel of the rectangle holds exactly model(x, y); every other byte of
// the buffer is untouched. The model values are representable in UNORM16.
void verify_model(const Readback &readback, const Rectangle &r,
    const std::function<uint16_t(uint32_t, uint32_t)> &model, const char *label)
{
    const uint32_t row_length = r.row_length ? r.row_length : r.width;
    std::vector<uint8_t> covered(static_cast<size_t>(readback.size), 0);
    unsigned long long wrong = 0, outside = 0;
    for (uint32_t row = 0; row < r.height; ++row)
        for (uint32_t column = 0; column < r.width; ++column) {
            const size_t at = r.offset + (static_cast<size_t>(row) * row_length + column) * 2;
            uint16_t got = 0;
            std::memcpy(&got, readback.memory.bytes + at, 2);
            covered[at] = covered[at + 1] = 1;
            ++texels_compared;
            const uint16_t want = model(r.x + column, r.y + row);
            if (got != want) {
                if (!wrong)
                    std::printf("  %s: first mismatch at %u,%u got=%u want=%u\n", label,
                        r.x + column, r.y + row, got, want);
                ++wrong;
            }
        }
    for (size_t at = 0; at < readback.size; ++at)
        if (!covered[at] && readback.memory.bytes[at] != poison) ++outside;
    CHECK(wrong == 0);
    CHECK(outside == 0);
    std::printf("  %s: rect=%u,%u %ux%u wrong=%llu bytes_outside_changed=%llu\n", label,
        r.x, r.y, r.width, r.height, wrong, outside);
}

void attachment_rects(uint32_t width, uint32_t height)
{
    Depth depth = make_depth(width, height, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
    VkImageCreateInfo color_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    color_info.imageType = VK_IMAGE_TYPE_2D;
    color_info.format = VK_FORMAT_R8G8B8A8_UNORM;
    color_info.extent = {width, height, 1};
    color_info.mipLevels = color_info.arrayLayers = 1;
    color_info.samples = VK_SAMPLE_COUNT_1_BIT;
    color_info.tiling = VK_IMAGE_TILING_LINEAR;
    color_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImage color = VK_NULL_HANDLE;
    REQUIRE(vkCreateImage(device, &color_info, nullptr, &color) == VK_SUCCESS);
    VkMemoryRequirements needs{};
    vkGetImageMemoryRequirements(device, color, &needs);
    const Allocation color_memory = allocate(needs, false);
    REQUIRE(vkBindImageMemory(device, color, color_memory.memory, 0) == VK_SUCCESS);
    VkImageView views[2]{};
    for (int i = 0; i < 2; ++i) {
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = i ? depth.image : color;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = i ? VK_FORMAT_D16_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
        view.subresourceRange = whole_range;
        if (!i) view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        REQUIRE(vkCreateImageView(device, &view, nullptr, &views[i]) == VK_SUCCESS);
    }
    const VkImageLayout attached = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkAttachmentDescription attachments[2]{};
    attachments[0] = {0, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT,
        VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
        VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    attachments[1] = {0, VK_FORMAT_D16_UNORM, VK_SAMPLE_COUNT_1_BIT,
        VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE,
        VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
        attached, attached};
    const VkAttachmentReference color_reference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference depth_reference{1, attached};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color_reference;
    subpass.pDepthStencilAttachment = &depth_reference;
    VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pass_info.attachmentCount = 2;
    pass_info.pAttachments = attachments;
    pass_info.subpassCount = 1;
    pass_info.pSubpasses = &subpass;
    VkRenderPass pass = VK_NULL_HANDLE;
    REQUIRE(vkCreateRenderPass(device, &pass_info, nullptr, &pass) == VK_SUCCESS);
    VkFramebufferCreateInfo framebuffer_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer_info.renderPass = pass;
    framebuffer_info.attachmentCount = 2;
    framebuffer_info.pAttachments = views;
    framebuffer_info.width = width;
    framebuffer_info.height = height;
    framebuffer_info.layers = 1;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    REQUIRE(vkCreateFramebuffer(device, &framebuffer_info, nullptr, &framebuffer) ==
        VK_SUCCESS);

    // Rectangles at positions and sizes that no tile size divides, in each
    // quadrant, one of them a single texel and one ending at the last texel.
    const auto at = [](uint32_t extent, uint32_t numerator) {
        return static_cast<int32_t>(extent * numerator / 16 | 1u);
    };
    const VkRect2D rects[] = {
        {{1, 3}, {width / 4 | 1u, height / 5 | 1u}},
        {{at(width, 9), at(height, 2)}, {width / 5 | 1u, height / 3 | 1u}},
        {{at(width, 3), at(height, 10)}, {width / 3 | 1u, 1}},
        {{at(width, 12), at(height, 12)},
            {width - static_cast<uint32_t>(at(width, 12)),
             height - static_cast<uint32_t>(at(height, 12))}},
        {{at(width, 7), at(height, 7)}, {1, 1}},
    };
    const uint16_t base_value = 0x1357;
    const uint16_t rect_values[] = {0x2468, 0x8001, 0x7ffe, 0xfedc, 0x00ff};
    const auto unorm = [](uint16_t value) {
        return static_cast<float>(value) / 65535.0f;
    };
    const auto model = [&](uint32_t x, uint32_t y) {
        for (int i = 4; i >= 0; --i)
            if (inside(rects[i], x, y)) return rect_values[i];
        return base_value;
    };

    const Rectangle whole{0, 0, width, height, 0, 0};
    const Rectangle part{width / 3, height / 3, width / 2, height / 2, width / 2 + 5, 20};
    Readback first = make_readback(padded_bytes(whole));
    Readback second = make_readback(padded_bytes(part));
    Readback third = make_readback(padded_bytes(whole));
    for (const Readback *r : {&first, &second, &third})
        std::memset(r->memory.bytes, poison, static_cast<size_t>(r->size));
    VkCommandBuffer commands = new_commands();
    transition(commands, depth, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    clear(commands, depth, unorm(base_value));
    // The load operation and the attachment clears read and write depth.
    depth_barrier(commands, depth, attached, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_TRANSFER_WRITE_BIT, depth_stages,
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    begin.renderPass = pass;
    begin.framebuffer = framebuffer;
    begin.renderArea = {{0, 0}, {width, height}};
    VkClearValue values[2]{};
    begin.clearValueCount = 2;
    begin.pClearValues = values;
    vkCmdBeginRenderPass(commands, &begin, VK_SUBPASS_CONTENTS_INLINE);
    for (int i = 0; i < 5; ++i) {
        VkClearAttachment attachment{};
        attachment.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        attachment.clearValue.depthStencil.depth = unorm(rect_values[i]);
        const VkClearRect clear_rect{rects[i], 0, 1};
        vkCmdClearAttachments(commands, 1, &attachment, 1, &clear_rect);
    }
    vkCmdEndRenderPass(commands);
    depth_barrier(commands, depth, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, depth_stages,
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_TRANSFER_READ_BIT);
    copy_out(commands, depth, first, whole);
    copy_out(commands, depth, second, part);
    // A standalone clear over the pattern leaves nothing of it.
    transition(commands, depth, VK_IMAGE_LAYOUT_GENERAL);
    clear(commands, depth, unorm(0x4321));
    transition(commands, depth, VK_IMAGE_LAYOUT_GENERAL);
    copy_out(commands, depth, third, whole);
    submit(commands);
    char label[64];
    std::snprintf(label, sizeof(label), "%ux%u pattern", width, height);
    verify_model(first, whole, model, label);
    std::snprintf(label, sizeof(label), "%ux%u pattern-part", width, height);
    verify_model(second, part, model, label);
    std::snprintf(label, sizeof(label), "%ux%u cleared-over", width, height);
    verify_model(third, whole,
        [](uint32_t, uint32_t) { return uint16_t{0x4321}; }, label);

    destroy(first);
    destroy(second);
    destroy(third);
    vkDestroyFramebuffer(device, framebuffer, nullptr);
    vkDestroyRenderPass(device, pass, nullptr);
    for (VkImageView view : views) vkDestroyImageView(device, view, nullptr);
    vkDestroyImage(device, color, nullptr);
    vkFreeMemory(device, color_memory.memory, nullptr);
    destroy(depth);
}

void test_attachment_rects()
{
    group = "attachment-rects";
    std::printf("group %s\n", group);
    attachment_rects(64, 48);
    attachment_rects(65, 17);
    attachment_rects(257, 129);
    attachment_rects(640, 480);
}

} // namespace

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const char *only = nullptr;
    vulkan_probe::Arguments args;
    if (!vulkan_probe::parse(argc, argv,
            {1, {"values", "extents", "ranges-and-order", "attachment-rects"}}, args))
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
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo instance_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instance_info.pApplicationInfo = &application;
    auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(
        reinterpret_cast<void *>(gipa(VK_NULL_HANDLE, "vkCreateInstance")));
    REQUIRE(create_instance(&instance_info, nullptr, &instance) == VK_SUCCESS);
    uint32_t count = 1;
    REQUIRE(instance_command<PFN_vkEnumeratePhysicalDevices>("vkEnumeratePhysicalDevices")(
        instance, &count, &physical) == VK_SUCCESS && count == 1);
    VkPhysicalDeviceProperties properties{};
    instance_command<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties")(
        physical, &properties);
    std::printf("device=%s vendor=%04x device_id=%04x api=%u.%u\n", properties.deviceName,
        properties.vendorID, properties.deviceID, VK_VERSION_MAJOR(properties.apiVersion),
        VK_VERSION_MINOR(properties.apiVersion));
    REQUIRE(properties.vendorID == 0x10de && properties.deviceID == 0x26b1);
    VkFormatProperties format{};
    instance_command<PFN_vkGetPhysicalDeviceFormatProperties>(
        "vkGetPhysicalDeviceFormatProperties")(physical, VK_FORMAT_D16_UNORM, &format);
    VkImageFormatProperties image_limits{};
    const VkResult readback_support =
        instance_command<PFN_vkGetPhysicalDeviceImageFormatProperties>(
            "vkGetPhysicalDeviceImageFormatProperties")(physical, VK_FORMAT_D16_UNORM,
            VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0, &image_limits);
    std::printf("D16 optimal features=0x%x transfer src+dst -> %d\n",
        format.optimalTilingFeatures, readback_support);
    if (readback_support != VK_SUCCESS) {
        std::puts("RESULT not-run: this adapter offers no D16 readback");
        return vulkan_probe::finish("vulkan setup", 2);
    }
    VkPhysicalDeviceMemoryProperties memory{};
    instance_command<PFN_vkGetPhysicalDeviceMemoryProperties>(
        "vkGetPhysicalDeviceMemoryProperties")(physical, &memory);
    const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < memory.memoryTypeCount && host_type == UINT32_MAX; ++i)
        if ((memory.memoryTypes[i].propertyFlags & wanted) == wanted) host_type = i;
    REQUIRE(host_type != UINT32_MAX);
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
    vkGetDeviceQueue(device, 0, 0, &queue);
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    REQUIRE(vkCreateCommandPool(device, &pool_info, nullptr, &pool) == VK_SUCCESS);
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    REQUIRE(vkCreateFence(device, &fence_info, nullptr, &fence) == VK_SUCCESS);

    struct Group { const char *name; void (*run)(); };
    const Group groups[] = {{"values", test_values}, {"extents", test_extents},
        {"ranges-and-order", test_ranges_and_order},
        {"attachment-rects", test_attachment_rects}};
    unsigned ran = 0;
    for (const Group &item : groups) {
        if (only && std::strcmp(only, item.name)) continue;
        const unsigned before = failures;
        item.run();
        std::printf("%s %s vkCmdClearDepthStencilImage\n",
            failures == before ? "PASS" : "FAIL", item.name);
        ++ran;
    }
    if (!ran)
        return vulkan_probe::finish("arguments", 2);

    vkDestroyFence(device, fence, nullptr);
    vkDestroyCommandPool(device, pool, nullptr);
    vkDestroyDevice(device, nullptr);
    instance_command<PFN_vkDestroyInstance>("vkDestroyInstance")(instance, nullptr);
    std::printf("RESULT %s: checks=%u failures=%u submissions=%u texels=%llu\n",
        failures ? "fail" : "pass", checks, failures, submissions, texels_compared);
    return vulkan_probe::finish("vulkan checks", failures ? 1 : 0);
}
