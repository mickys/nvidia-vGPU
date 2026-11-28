// SPDX-License-Identifier: MIT
// Dynamic state recorded by vkCmdSet*. This is the interface for the code that
// records a draw: it copies what it needs from the command buffer's state at
// the time of the draw. Later setters change the state in place.
//
// `valid` says which single-valued states have been set since the command
// buffer began, or since the last vkCmdExecuteCommands. Arrayed and per-face
// states carry a mask of the elements that have been set.
#ifndef OSVGPU_VULKAN_DYNAMIC_STATE_HPP
#define OSVGPU_VULKAN_DYNAMIC_STATE_HPP

#include <cstdint>
#include <vulkan/vulkan.h>
#include "fragment_restriction.hpp"

constexpr uint32_t osvgpu_dynamic_max_viewports = 16;
constexpr uint32_t osvgpu_dynamic_max_attachments = 8;
constexpr uint32_t osvgpu_dynamic_max_streams = 4;

enum osvgpu_dynamic_bit : uint32_t {
    OSVGPU_DYN_VIEWPORT_COUNT,
    OSVGPU_DYN_SCISSOR_COUNT,
    OSVGPU_DYN_LINE_WIDTH,
    OSVGPU_DYN_DEPTH_BIAS,
    OSVGPU_DYN_BLEND_CONSTANTS,
    OSVGPU_DYN_DEPTH_BOUNDS,
    OSVGPU_DYN_CULL_MODE,
    OSVGPU_DYN_FRONT_FACE,
    OSVGPU_DYN_PRIMITIVE_TOPOLOGY,
    OSVGPU_DYN_DEPTH_TEST_ENABLE,
    OSVGPU_DYN_DEPTH_WRITE_ENABLE,
    OSVGPU_DYN_DEPTH_COMPARE_OP,
    OSVGPU_DYN_DEPTH_BOUNDS_TEST_ENABLE,
    OSVGPU_DYN_STENCIL_TEST_ENABLE,
    OSVGPU_DYN_RASTERIZER_DISCARD_ENABLE,
    OSVGPU_DYN_DEPTH_BIAS_ENABLE,
    OSVGPU_DYN_PRIMITIVE_RESTART_ENABLE,
    OSVGPU_DYN_LOGIC_OP,
    OSVGPU_DYN_DEPTH_CLAMP_ENABLE,
    OSVGPU_DYN_POLYGON_MODE,
    OSVGPU_DYN_RASTERIZATION_SAMPLES,
    OSVGPU_DYN_SAMPLE_MASK,
    OSVGPU_DYN_ALPHA_TO_COVERAGE_ENABLE,
    OSVGPU_DYN_ALPHA_TO_ONE_ENABLE,
    OSVGPU_DYN_LOGIC_OP_ENABLE,
    OSVGPU_DYN_TESSELLATION_DOMAIN_ORIGIN,
    OSVGPU_DYN_RASTERIZATION_STREAM,
    OSVGPU_DYN_CONSERVATIVE_RASTERIZATION_MODE,
    OSVGPU_DYN_EXTRA_PRIMITIVE_OVERESTIMATION_SIZE,
    OSVGPU_DYN_DEPTH_CLIP_ENABLE,
    OSVGPU_DYN_SAMPLE_LOCATIONS_ENABLE,
    OSVGPU_DYN_PROVOKING_VERTEX_MODE,
    OSVGPU_DYN_LINE_RASTERIZATION_MODE,
    OSVGPU_DYN_LINE_STIPPLE_ENABLE,
    OSVGPU_DYN_DEPTH_CLIP_NEGATIVE_ONE_TO_ONE,
    OSVGPU_DYN_DISCARD_RECTANGLE_ENABLE,
    OSVGPU_DYN_DISCARD_RECTANGLE_MODE,
    OSVGPU_DYN_COLOR_WRITE_ENABLE,
    OSVGPU_DYN_BIT_COUNT,
};
static_assert(OSVGPU_DYN_BIT_COUNT <= 64, "dynamic state bits must fit one mask");

// Index 0 is the front face, index 1 the back face.
struct osvgpu_dynamic_stencil_face {
    uint32_t compare_mask, write_mask, reference;
    VkStencilOp fail_op, pass_op, depth_fail_op;
    VkCompareOp compare_op;
};

struct osvgpu_dynamic_state {
    uint64_t valid;

    // Bit i of a mask means element i has been set.
    uint32_t viewport_mask, scissor_mask;
    VkViewport viewports[osvgpu_dynamic_max_viewports];
    VkRect2D scissors[osvgpu_dynamic_max_viewports];
    uint32_t viewport_count, scissor_count; // set only by the *WithCount commands

    float line_width;
    float depth_bias_constant, depth_bias_clamp, depth_bias_slope;
    float blend_constants[4];
    float min_depth_bounds, max_depth_bounds;

    // VkStencilFaceFlags of the faces that have been set.
    VkStencilFaceFlags stencil_compare_mask_faces, stencil_write_mask_faces,
        stencil_reference_faces, stencil_op_faces;
    osvgpu_dynamic_stencil_face stencil[2];

    VkCullModeFlags cull_mode;
    VkFrontFace front_face;
    VkPrimitiveTopology primitive_topology;
    VkBool32 depth_test_enable, depth_write_enable;
    VkCompareOp depth_compare_op;
    VkBool32 depth_bounds_test_enable, stencil_test_enable;
    VkBool32 rasterizer_discard_enable, depth_bias_enable, primitive_restart_enable;
    VkLogicOp logic_op;

    VkBool32 depth_clamp_enable;
    VkPolygonMode polygon_mode;
    VkSampleCountFlagBits rasterization_samples;
    VkSampleCountFlagBits sample_mask_samples;
    VkSampleMask sample_mask[2];
    VkBool32 alpha_to_coverage_enable, alpha_to_one_enable, logic_op_enable;

    // Per color attachment. For one attachment, the equation and the advanced
    // equation replace each other, so at most one of the two masks has its bit.
    uint32_t color_blend_enable_mask, color_blend_equation_mask,
        color_blend_advanced_mask, color_write_mask_mask;
    VkBool32 color_blend_enables[osvgpu_dynamic_max_attachments];
    VkColorBlendEquationEXT color_blend_equations[osvgpu_dynamic_max_attachments];
    VkColorBlendAdvancedEXT color_blend_advanced[osvgpu_dynamic_max_attachments];
    VkColorComponentFlags color_write_masks[osvgpu_dynamic_max_attachments];

    VkTessellationDomainOrigin tessellation_domain_origin;
    uint32_t rasterization_stream;
    VkConservativeRasterizationModeEXT conservative_rasterization_mode;
    float extra_primitive_overestimation_size;
    VkBool32 depth_clip_enable, sample_locations_enable;
    VkProvokingVertexModeEXT provoking_vertex_mode;
    VkLineRasterizationModeEXT line_rasterization_mode;
    VkBool32 line_stipple_enable;
    VkBool32 depth_clip_negative_one_to_one;

    // vulkan/fragment_restriction.inc. Bit i of the mask: rectangle i is set.
    uint32_t discard_rectangle_mask;
    VkRect2D discard_rectangles[osvgpu_max_discard_rectangles];
    VkBool32 discard_rectangle_enable;
    VkDiscardRectangleModeEXT discard_rectangle_mode;
    VkBool32 color_write_enable; // of the only color attachment

    bool is_set(osvgpu_dynamic_bit bit) const { return (valid >> bit) & 1u; }
};

#endif
