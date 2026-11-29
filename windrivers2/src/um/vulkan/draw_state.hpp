// SPDX-License-Identifier: MIT
// State a draw consumes: vertex and index buffer bindings and the render scope.
//
// VkCommandBuffer_T::draw_state is null until a command stores something. The
// recording commands change this state in place and add no recorded command, so
// a draw has to copy what it needs at the point where it is recorded. Reset,
// re-begin, free and pool destruction release it.
//
// No graphics backend reads it yet. A command buffer that began a render scope
// here is refused by vkQueueSubmit (render_work). The WDDM graphics path
// (spirv_graphics.inc) resolves its own render pass and vertex binding commands
// on a capable device and does not use this state.
#pragma once

// The input-attachment packet carries neither instance fetch state nor draw IDs.
static constexpr bool input_attachment_draw_supported(bool input_attachment,
    bool per_instance, uint32_t draw_ids, uint32_t first_instance)
{
    return !input_attachment || !(per_instance || draw_ids || first_instance);
}

// The D24S8 stencil packet (command 48) is one non-instanced triangle: it
// carries no instance fetch state, draw IDs, first instance or instance count
// above one.
static constexpr bool d24s8_draw_supported(bool d24s8, bool per_instance,
    uint32_t draw_ids, uint32_t first_instance, uint32_t instances)
{
    return !d24s8 || !(per_instance || draw_ids || first_instance || instances > 1);
}

static constexpr uint32_t OSVGPU_MAX_VERTEX_BINDINGS = 16;
static constexpr uint32_t OSVGPU_MAX_VERTEX_STRIDE = 2048;
static constexpr uint32_t OSVGPU_MAX_SCOPE_COLORS = 8;

struct osvgpu_recorded_vertex_binding {
    VkBuffer buffer;
    VkDeviceSize offset;
    VkDeviceSize size;   // bytes visible from offset; never VK_WHOLE_SIZE
    VkDeviceSize stride; // valid only if the binding's vertex_stride_valid bit is set
};

struct osvgpu_index_binding {
    VkBuffer buffer;
    VkDeviceSize offset;
    VkDeviceSize size; // bytes visible from offset; never VK_WHOLE_SIZE
    VkIndexType type;
};

// How a recording command relates to a render pass instance (admit_command in
// draw_recording.inc). In an instance whose contents come from secondary command
// buffers, every class is refused: only next-subpass and the end commands, which
// check the scope themselves, may be recorded there. No secondary can continue a
// render pass in this driver, so vkCmdExecuteCommands is refused in any
// instance.
enum class osvgpu_command_class : uint8_t {
    state,           // binds, push data, dynamic state, debug labels
    outside_pass,    // transfers, dispatch, event set and reset
    synchronization, // pipeline barriers and event waits
    execute,         // vkCmdExecuteCommands
};

enum class osvgpu_scope_kind : uint8_t { none, render_pass, dynamic };

// One colour attachment of the current subpass or dynamic rendering instance.
// view is null for an unused slot. In a render pass, load_op is the attachment's
// own operation only in the first subpass that uses it, and LOAD afterwards;
// store_op is its own operation only in the last such subpass, and STORE before.
struct osvgpu_scope_attachment {
    VkImageView view;
    VkImageView resolve_view;
    VkFormat format;
    VkImageLayout layout;
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    VkImageLayout resolve_layout;
    VkResolveModeFlagBits resolve_mode;
#endif
    VkAttachmentLoadOp load_op;
    VkAttachmentStoreOp store_op;
    VkClearValue clear; // meaningful when load_op is CLEAR
};

struct osvgpu_render_scope {
    osvgpu_scope_kind kind;
    VkRect2D area;
    uint32_t layers;
    VkRenderPass render_pass;  // render pass instances only
    VkFramebuffer framebuffer; // render pass instances only
    uint32_t subpass, subpass_count;
    VkSubpassContents contents;
    VkRenderingFlags flags; // dynamic rendering only
    uint32_t color_count;
    osvgpu_scope_attachment colors[OSVGPU_MAX_SCOPE_COLORS];
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    uint32_t view_mask;
    osvgpu_scope_attachment depth, stencil;
#endif
};

struct osvgpu_draw_state {
    uint32_t vertex_valid;        // bit per binding
    uint32_t vertex_stride_valid; // stride came from vkCmdBindVertexBuffers2
    osvgpu_recorded_vertex_binding vertex[OSVGPU_MAX_VERTEX_BINDINGS];
    bool index_valid;
    osvgpu_index_binding index; // buffer may be null with maintenance6
    osvgpu_render_scope scope;
    VkClearValue *clear_values; // render pass instance copy, one per attachment
    uint32_t clear_value_count;
    bool suspended;   // a SUSPENDING instance ended and has not been resumed
    osvgpu_render_scope suspended_scope; // that instance, while suspended
    bool render_work; // a render scope was begun
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    bool live_render_work;
#endif
    // Of the first instance this buffer began, for vkCmdExecuteCommands: whether
    // it resumes one and only binds and push data were recorded before it.
    bool first_instance_resumes;
    osvgpu_render_scope first_instance;
};

// VkRenderingFlagBits: a suspended instance and the instance that resumes it
// must have the same pRenderingInfo contents, apart from the suspending,
// resuming and secondary-contents flags (the only flags accepted here). Members
// the specification ignores are not compared: those of an attachment without a
// view, and a clear value that no CLEAR load uses.
static inline bool same_rendering_contents(const osvgpu_render_scope &suspended,
    const osvgpu_render_scope &resumed)
{
    if (std::memcmp(&suspended.area, &resumed.area, sizeof(suspended.area)) ||
        suspended.layers != resumed.layers ||
        suspended.color_count != resumed.color_count)
        return false;
    const auto matches = [](const osvgpu_scope_attachment &a, const osvgpu_scope_attachment &b) {
        if (a.view != b.view) return false;
        if (!a.view) return true;
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
        if (a.resolve_mode != b.resolve_mode ||
            (a.resolve_mode != VK_RESOLVE_MODE_NONE &&
                (a.resolve_view != b.resolve_view || a.resolve_layout != b.resolve_layout)))
            return false;
#endif
        return a.layout == b.layout && a.load_op == b.load_op && a.store_op == b.store_op &&
            (a.load_op != VK_ATTACHMENT_LOAD_OP_CLEAR ||
                !std::memcmp(&a.clear, &b.clear, sizeof(a.clear)));
    };
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    if (suspended.view_mask != resumed.view_mask || !matches(suspended.depth, resumed.depth) ||
        !matches(suspended.stencil, resumed.stencil))
        return false;
#endif
    for (uint32_t i = 0; i < suspended.color_count; ++i)
        if (!matches(suspended.colors[i], resumed.colors[i])) return false;
    return true;
}
