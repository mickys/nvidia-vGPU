// SPDX-License-Identifier: MIT
// Types for vulkan/output_state.inc that the ICD's object structures embed.
#ifndef OSVGPU_VULKAN_OUTPUT_STATE_HPP
#define OSVGPU_VULKAN_OUTPUT_STATE_HPP

#include <vulkan/vulkan.h>

// What a device enabled, in VkDevice_T::output_features. All of it needs a
// miniport with the output state capability.
constexpr uint32_t osvgpu_output_fill_mode_non_solid = 1u << 0; // core feature
constexpr uint32_t osvgpu_output_dynamic_state2 = 1u << 1;      // extendedDynamicState2
constexpr uint32_t osvgpu_output_ds3_blend_enable = 1u << 2;
constexpr uint32_t osvgpu_output_ds3_blend_equation = 1u << 3;
constexpr uint32_t osvgpu_output_ds3_write_mask = 1u << 4;
constexpr uint32_t osvgpu_output_ds3_polygon_mode = 1u << 5;

constexpr uint32_t osvgpu_output_list_restart = 1u << 6;
constexpr uint32_t osvgpu_output_depth_clip_enable = 1u << 7;
constexpr uint32_t osvgpu_output_depth_clip_control = 1u << 8;

// The output state a graphics pipeline fixes. A member whose state the pipeline
// leaves dynamic is unused.
struct osvgpu_pipeline_output {
    bool discard, restart, no_depth_clip, negative_one_to_one;
    VkPolygonMode polygon_mode;
    VkPipelineColorBlendAttachmentState blend; // The single colour attachment.
    float constants[4];
};

#endif
