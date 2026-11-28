// SPDX-License-Identifier: MIT
// Types for vulkan/raster_state.inc that the ICD's object structures embed.
#ifndef OSVGPU_VULKAN_RASTER_STATE_HPP
#define OSVGPU_VULKAN_RASTER_STATE_HPP

#include "dynamic_state.hpp"
#include "output_state.hpp"

// Pipeline dynamic states: the osvgpu_dynamic_bit values, plus two states that
// have no bit of their own there.
constexpr uint32_t osvgpu_raster_stencil_op = OSVGPU_DYN_BIT_COUNT;
constexpr uint32_t osvgpu_raster_binding_stride = OSVGPU_DYN_BIT_COUNT + 1;
constexpr uint32_t osvgpu_raster_stencil_compare_mask = OSVGPU_DYN_BIT_COUNT + 2;
constexpr uint32_t osvgpu_raster_stencil_write_mask = OSVGPU_DYN_BIT_COUNT + 3;
constexpr uint32_t osvgpu_raster_stencil_reference = OSVGPU_DYN_BIT_COUNT + 4;
// The attachment states of VK_EXT_extended_dynamic_state3.
constexpr uint32_t osvgpu_raster_color_blend_enable = OSVGPU_DYN_BIT_COUNT + 5;
constexpr uint32_t osvgpu_raster_color_blend_equation = OSVGPU_DYN_BIT_COUNT + 6;
constexpr uint32_t osvgpu_raster_color_write_mask = OSVGPU_DYN_BIT_COUNT + 7;
static_assert(osvgpu_raster_color_write_mask < 64, "dynamic state mask");

#if defined(OSVGPU_WDDM_FIXTURE) || defined(OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY)
constexpr bool osvgpu_raster_discovery = true;
#else
constexpr bool osvgpu_raster_discovery = false;
#endif

// The viewport's depth clamp range as IEEE754 bits: the smaller and the larger
// of minDepth and maxDepth.
struct osvgpu_depth_range {
    uint32_t low, high;
};

// What a graphics pipeline fixes for its draws. A set bit in "dynamic" means
// the matching member is unused and the value comes from the command buffer.
struct osvgpu_pipeline_raster {
    uint64_t dynamic;
    VkCullModeFlags cull_mode;
    VkFrontFace front_face;
    VkPrimitiveTopology topology;
    uint32_t stride;              // The static binding stride.
    osvgpu_depth_range depth;     // Of a static viewport.
    osvgpu_pipeline_output output; // vulkan/output_state.inc
    bool depth_bias_enable;       // Static values, as the create info has them.
    float depth_bias_constant, depth_bias_clamp, depth_bias_slope;

    bool is_dynamic(uint32_t bit) const { return (dynamic >> bit) & 1u; }
};

// Vertex binding zero as the command buffer holds it. "end" is the first byte
// past the bound range, from the start of the buffer.
struct osvgpu_vertex_binding {
    VkDeviceSize offset, end;
    uint32_t stride; // Valid while stride_set; set by vkCmdBindVertexBuffers2.
    bool stride_set;
};

#endif
