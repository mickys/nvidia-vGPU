// SPDX-License-Identifier: MIT
// Recording state of a render pass with several subpasses on the WDDM graphics
// path (vulkan/subpasses.inc). Included by osvgpu_vulkan_icd.cpp before
// VkCommandBuffer_T.

static constexpr uint32_t osvgpu_max_graphics_subpasses = 8; // And attachments.

struct osvgpu_graphics_pass {
    uint32_t subpass_count; // Zero outside a pass with several subpasses.
    uint32_t subpass;
    uint32_t started; // Attachments whose load operation has been recorded.
    uint32_t color[osvgpu_max_graphics_subpasses]; // Attachment of each subpass.
    struct attachment {
        uint64_t image; // graphics_id
        VkImageLayout initial_layout, final_layout;
        bool clear;
        VkClearColorValue clear_value;
    } attachments[osvgpu_max_graphics_subpasses];
};
