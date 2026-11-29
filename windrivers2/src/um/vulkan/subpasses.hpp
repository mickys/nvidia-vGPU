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
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    uint32_t input[osvgpu_max_graphics_subpasses]; // Attachment plus one.
    VkImageLayout input_layout[osvgpu_max_graphics_subpasses];
#endif
    struct attachment {
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
        VkImageLayout read_layout;
#endif
        uint64_t image; // graphics_id
        VkImageLayout initial_layout, final_layout;
        bool clear;
        VkClearColorValue clear_value;
    } attachments[osvgpu_max_graphics_subpasses];
};

// The pass a secondary command buffer continues, from the
// VkCommandBufferInheritanceInfo of vkBeginCommandBuffer.
struct osvgpu_graphics_inheritance {
    bool active; // Recorded with VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT.
    bool depth;
    VkFormat depth_format; // VK_FORMAT_UNDEFINED without depth.
    uint32_t subpass_count, subpass;
    uint32_t color[osvgpu_max_graphics_subpasses]; // Attachment of each subpass.
    VkFramebuffer framebuffer; // Null: any compatible framebuffer.
};

// Stands for the target in the draws of such a secondary until a primary's
// vkCmdExecuteCommands supplies it.
static constexpr uint64_t osvgpu_inherited_target = UINT64_MAX;
