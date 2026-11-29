// SPDX-License-Identifier: MIT
// Recording state of a render pass with several subpasses on the WDDM graphics
// path (vulkan/subpasses.inc). Included by osvgpu_vulkan_icd.cpp before
// VkCommandBuffer_T.

static constexpr uint32_t osvgpu_max_graphics_subpasses = 8; // And attachments.

static constexpr uint32_t osvgpu_graphics_color_slots =
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    4;
#else
    1;
#endif

struct osvgpu_graphics_pass {
    uint32_t subpass_count; // Zero outside a pass with several subpasses.
    uint32_t subpass;
    uint32_t framebuffer_layers;
    uint32_t view_mask[osvgpu_max_graphics_subpasses];
    uint32_t color_count[osvgpu_max_graphics_subpasses];
    uint32_t colors[osvgpu_max_graphics_subpasses][osvgpu_graphics_color_slots];
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    uint32_t input[osvgpu_max_graphics_subpasses][OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS]; // Attachment plus one.
    VkImageLayout input_layout[osvgpu_max_graphics_subpasses][OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS];
#endif
    struct attachment {
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
        VkImageLayout read_layout;
        uint32_t read_views, layer_count;
#endif
        uint32_t base_layer, started_views;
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
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    bool dynamic_rendering;
    VkRenderingFlags rendering_flags;
    VkSampleCountFlagBits rendering_samples;
#endif
    bool depth;
    VkFormat depth_format; // VK_FORMAT_UNDEFINED without depth.
    bool msaa4; // the 4x colour profile
    uint32_t subpass_count, subpass;
    uint32_t view_mask;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    uint32_t input[OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS];
    VkImageLayout input_layout[OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS];
#endif
    uint32_t color_count[osvgpu_max_graphics_subpasses];
    uint32_t colors[osvgpu_max_graphics_subpasses][osvgpu_graphics_color_slots];
    VkFramebuffer framebuffer; // Null: any compatible framebuffer.
};

// Stands for the target in the draws of such a secondary until a primary's
// vkCmdExecuteCommands supplies it.
static constexpr uint64_t osvgpu_inherited_target = UINT64_MAX;
