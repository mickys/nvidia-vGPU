// SPDX-License-Identifier: MIT
// Command-buffer label regions that cross command buffers. Shared by the offline
// WDDM fixture and the native runner, so it uses public commands only.
//
// vkCmdEndDebugUtilsLabelEXT returns nothing, so the oracle is the command pool
// allocator: an end without a payload costs the driver exactly one record, and a
// dropped one costs nothing. A primary may end a region that an earlier command
// buffer on its queue began (VUID-vkCmdEndDebugUtilsLabelEXT-commandBuffer-01912);
// a secondary may only end its own (01913).
#pragma once
#include "vulkan_debug_alloc.hpp"

namespace wsi_checks {

// With source set, the first command buffer also copies it to destination on
// the queue and the result is compared.
inline void check_split_labels(PFN_vkGetDeviceProcAddr gdpa, VkDevice device, VkQueue queue,
    VkCommandPool pool, Allocator &blocks, VkBuffer source, VkBuffer destination,
    uint8_t *source_bytes, uint8_t *destination_bytes, VkDeviceSize bytes)
{
    WSI_DEVICE_FN(vkCmdBeginDebugUtilsLabelEXT);
    WSI_DEVICE_FN(vkCmdEndDebugUtilsLabelEXT);
    WSI_DEVICE_FN(vkAllocateCommandBuffers);
    WSI_DEVICE_FN(vkFreeCommandBuffers);
    WSI_DEVICE_FN(vkBeginCommandBuffer);
    WSI_DEVICE_FN(vkEndCommandBuffer);
    WSI_DEVICE_FN(vkResetCommandBuffer);
    WSI_DEVICE_FN(vkResetCommandPool);
    WSI_DEVICE_FN(vkCmdExecuteCommands);
    WSI_DEVICE_FN(vkCreateFence);
    WSI_DEVICE_FN(vkDestroyFence);
    WSI_DEVICE_FN(vkResetFences);
    WSI_DEVICE_FN(vkWaitForFences);
    WSI_DEVICE_FN(vkQueueSubmit);

    // Release what other buffers of this pool still hold, so that the pool
    // reset below returns to the count taken here plus this check's buffers.
    WSI_CHECK(vkResetCommandPool(device, pool, 0) == VK_SUCCESS);
    const unsigned unallocated = blocks.live();
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 2};
    VkCommandBuffer primary[2]{};
    WSI_CHECK(vkAllocateCommandBuffers(device, &allocate, primary) == VK_SUCCESS);
    allocate.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    allocate.commandBufferCount = 1;
    VkCommandBuffer secondary = VK_NULL_HANDLE;
    WSI_CHECK(vkAllocateCommandBuffers(device, &allocate, &secondary) == VK_SUCCESS);
    const VkCommandBuffer first = primary[0], second = primary[1];

    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    VkCommandBufferInheritanceInfo inheritance{};
    inheritance.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO;
    VkCommandBufferBeginInfo secondary_begin = begin;
    secondary_begin.pInheritanceInfo = &inheritance;
    const VkDebugUtilsLabelEXT label{VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT, nullptr,
        "wsi-split-label", {0.5f, 0.5f, 0.25f, 1.0f}};
    // A begin stores a record and its name; an end stores the record alone.
    const auto begins = [&](VkCommandBuffer buffer) {
        const unsigned before = blocks.live();
        vkCmdBeginDebugUtilsLabelEXT(buffer, &label);
        WSI_CHECK(blocks.live() == before + 2);
    };
    const auto ends = [&](VkCommandBuffer buffer, unsigned records) {
        const unsigned before = blocks.live();
        vkCmdEndDebugUtilsLabelEXT(buffer);
        WSI_CHECK(blocks.live() == before + records);
    };

    // The first primary leaves two regions open around a nested, closed one.
    WSI_CHECK(vkBeginCommandBuffer(first, &begin) == VK_SUCCESS);
    begins(first);
    begins(first);
    begins(first);
    if (source) {
        WSI_DEVICE_FN(vkCmdCopyBuffer);
        for (uint32_t i = 0; i < bytes; ++i) {
            source_bytes[i] = static_cast<uint8_t>(i * 53 + 5);
            destination_bytes[i] = 0x7b;
        }
        const VkBufferCopy region{0, 0, bytes};
        vkCmdCopyBuffer(first, source, destination, 1, &region);
    }
    ends(first, 1);
    WSI_CHECK(vkEndCommandBuffer(first) == VK_SUCCESS);

    // The second closes both, with a region of its own between the two ends.
    WSI_CHECK(vkBeginCommandBuffer(second, &begin) == VK_SUCCESS);
    ends(second, 1);
    begins(second);
    begins(second);
    ends(second, 1);
    ends(second, 1);
    ends(second, 1);
    WSI_CHECK(vkEndCommandBuffer(second) == VK_SUCCESS);
    std::puts("PASS split labels: a primary records ends for regions an earlier primary "
        "began, around its own nested regions");

    VkFenceCreateInfo fence_info{};
    fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence = VK_NULL_HANDLE;
    WSI_CHECK(vkCreateFence(device, &fence_info, nullptr, &fence) == VK_SUCCESS);
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 2;
    submit.pCommandBuffers = primary;
    WSI_CHECK(vkQueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS);
    WSI_CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull) == VK_SUCCESS);
    if (source) {
        WSI_CHECK(!std::memcmp(source_bytes, destination_bytes, bytes));
        std::printf("PASS split labels: both primaries submitted in one batch, "
            "%u bytes verified\n", static_cast<unsigned>(bytes));
    } else {
        std::puts("PASS split labels: both primaries submitted in one batch");
    }

    // The same regions closed from a later submission on the same queue.
    WSI_CHECK(vkResetFences(device, 1, &fence) == VK_SUCCESS);
    submit.commandBufferCount = 1;
    WSI_CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS);
    submit.pCommandBuffers = &primary[1];
    WSI_CHECK(vkQueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS);
    WSI_CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull) == VK_SUCCESS);
    std::puts("PASS split labels: begin and end in separate submissions");
    vkDestroyFence(device, fence, nullptr);

    // Reset releases every record, and the next recording starts without a
    // local region: its ends are recorded again, however many there are. These
    // buffers are not submitted.
    WSI_CHECK(vkResetCommandBuffer(first, 0) == VK_SUCCESS);
    WSI_CHECK(vkResetCommandBuffer(second, 0) == VK_SUCCESS);
    const unsigned idle = blocks.live();
    WSI_CHECK(vkBeginCommandBuffer(first, &begin) == VK_SUCCESS);
    begins(first);
    WSI_CHECK(vkResetCommandBuffer(first, 0) == VK_SUCCESS);
    WSI_CHECK(blocks.live() == idle);
    WSI_CHECK(vkBeginCommandBuffer(first, &begin) == VK_SUCCESS);
    for (int i = 0; i < 3; ++i) ends(first, 1);
    begins(first);
    ends(first, 1);
    ends(first, 1);
    WSI_CHECK(vkEndCommandBuffer(first) == VK_SUCCESS);
    WSI_CHECK(vkResetCommandPool(device, pool, 0) == VK_SUCCESS);
    WSI_CHECK(blocks.live() == idle);
    std::puts("PASS split labels: surplus primary ends recorded; buffer and pool reset "
        "release them and leave no local region behind");

    WSI_CHECK(vkBeginCommandBuffer(first, &begin) == VK_SUCCESS);
    blocks.fail = true;
    ends(first, 0);
    blocks.fail = false;
    WSI_CHECK(vkEndCommandBuffer(first) == VK_ERROR_OUT_OF_HOST_MEMORY);
    WSI_CHECK(vkResetCommandBuffer(first, 0) == VK_SUCCESS);
    WSI_CHECK(blocks.live() == idle);
    WSI_CHECK(vkBeginCommandBuffer(first, &begin) == VK_SUCCESS);
    ends(first, 1);
    WSI_CHECK(vkEndCommandBuffer(first) == VK_SUCCESS);
    WSI_CHECK(vkResetCommandBuffer(first, 0) == VK_SUCCESS);
    std::puts("PASS split labels: an unmatched end that cannot be stored fails "
        "vkEndCommandBuffer, and the buffer records again after reset");

    // A secondary's end with nothing of its own open is invalid usage: it is
    // dropped without an allocation, so it cannot fail the recording either.
    WSI_CHECK(vkBeginCommandBuffer(secondary, &secondary_begin) == VK_SUCCESS);
    ends(secondary, 0);
    blocks.fail = true;
    ends(secondary, 0);
    blocks.fail = false;
    begins(secondary);
    ends(secondary, 1);
    ends(secondary, 0);
    begins(secondary); // left open for the primary to close
    WSI_CHECK(vkEndCommandBuffer(secondary) == VK_SUCCESS);
    std::puts("PASS split labels: a secondary ends only its own regions");

    // The region a secondary leaves open is not part of the primary's local
    // stack, so the primary's own regions still nest around the execution.
    WSI_CHECK(vkBeginCommandBuffer(first, &begin) == VK_SUCCESS);
    begins(first);
    vkCmdExecuteCommands(first, 1, &secondary);
    ends(first, 1); // its own
    ends(first, 1); // the secondary's
    WSI_CHECK(vkEndCommandBuffer(first) == VK_SUCCESS);
    submit.pCommandBuffers = &primary[0];
    WSI_CHECK(vkCreateFence(device, &fence_info, nullptr, &fence) == VK_SUCCESS);
    WSI_CHECK(vkQueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS);
    WSI_CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull) == VK_SUCCESS);
    vkDestroyFence(device, fence, nullptr);
    std::puts("PASS split labels: a primary closes its own region and then the one an "
        "executed secondary left open; submitted");

    vkFreeCommandBuffers(device, pool, 2, primary);
    vkFreeCommandBuffers(device, pool, 1, &secondary);
    WSI_CHECK(blocks.live() == unallocated);
    std::puts("PASS vkCmdEndDebugUtilsLabelEXT: split, nested and unbalanced label regions");
}

} // namespace wsi_checks
