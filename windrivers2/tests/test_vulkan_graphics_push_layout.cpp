#include "osvgpu_vulkan_icd.cpp"
#include <cassert>

bool fixture_wddm_candidate(LUID) { return false; }
bool fixture_wddm_pin_module() { return false; }
const osvgpu_wddm_calls fixture_wddm_calls{};

static void check_layout_bounds()
{
    VkDevice_T device{};
    VkPushConstantRange ranges[] = {
        {VK_SHADER_STAGE_VERTEX_BIT, 0, 4},
        {VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, 4, 4},
        {VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, 8, 4},
        {VK_SHADER_STAGE_GEOMETRY_BIT, 12, 4},
        {VK_SHADER_STAGE_FRAGMENT_BIT, 16, 4},
        {VK_SHADER_STAGE_COMPUTE_BIT, 20, 4},
        {0, 24, 4},
    };
    VkPipelineLayoutCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    info.pPushConstantRanges = ranges;
    info.pushConstantRangeCount = 6;
    VkPipelineLayout handle = VK_NULL_HANDLE;
    assert(create_pipeline_layout(&device, &info, nullptr, &handle) == VK_SUCCESS);
    osvgpu_graphics_push_layout snapshot{};
    assert(copy_graphics_push_layout(snapshot, *handle) && snapshot.count == 6);
    assert(snapshot.ranges[5].stageFlags == VK_SHADER_STAGE_COMPUTE_BIT);
    destroy_pipeline_layout(&device, handle, nullptr);

    // Bound the copier even if the layout's creation validation was bypassed.
    VkPipelineLayout_T oversized{};
    oversized.push_constant_range_count = 7;
    oversized.push_constant_ranges = ranges;
    assert(!copy_graphics_push_layout(snapshot, oversized) && snapshot.count == 6);
    info.pushConstantRangeCount = 7;
    assert(create_pipeline_layout(&device, &info, nullptr, &handle) == VK_ERROR_VALIDATION_FAILED);
    assert(!handle);
    info.pushConstantRangeCount = 1;
    info.pPushConstantRanges = &ranges[6];
    assert(create_pipeline_layout(&device, &info, nullptr, &handle) == VK_ERROR_VALIDATION_FAILED);
    assert(!handle);
    puts("graphics push layout: six ranges accepted, seven and a zero-stage range rejected");
}

int main()
{
    check_layout_bounds();
    VkPushConstantRange fragment_first[] = {
        {VK_SHADER_STAGE_FRAGMENT_BIT, 16, 16},
        {VK_SHADER_STAGE_VERTEX_BIT, 0, 16},
    };
    VkPushConstantRange vertex_first[] = {fragment_first[1], fragment_first[0]};
    VkPipelineLayout_T layout{};
    layout.push_constant_range_count = 2;
    layout.push_constant_ranges = fragment_first;
    VkPipeline_T pipeline{};
    assert(copy_graphics_push_layout(pipeline.graphics_push_layout, layout));
    layout.push_constant_ranges = vertex_first;
    VkRecordedCommand vertex{}, fragment{}, incompatible{}, draw{};
    assert(copy_graphics_push_layout(vertex.graphics_push_layout, layout));
    fragment.graphics_push_layout = incompatible.graphics_push_layout =
        vertex.graphics_push_layout;
    incompatible.graphics_push_layout.ranges[1].size = 20;

    pipeline.uniforms[0] = {0, 0, 0, 16, 1};
    pipeline.uniforms[1] = {0, 0, 16, 16, 1};
    pipeline.uniform_slots[0] = 2;
    pipeline.uniform_slots[1] = 5;
    draw.pipeline = &pipeline;

    uint8_t vertex_bytes[16], fragment_bytes[16];
    std::memset(vertex_bytes, 0x42, sizeof(vertex_bytes));
    std::memset(fragment_bytes, 0x73, sizeof(fragment_bytes));
    vertex.push_offset = 0;
    vertex.push_size = sizeof(vertex_bytes);
    vertex.push_stages = VK_SHADER_STAGE_VERTEX_BIT;
    vertex.push_data = vertex_bytes;
    fragment.push_offset = 16;
    fragment.push_size = sizeof(fragment_bytes);
    fragment.push_stages = VK_SHADER_STAGE_FRAGMENT_BIT;
    fragment.push_data = fragment_bytes;
    incompatible.push_offset = vertex.push_offset;
    incompatible.push_size = vertex.push_size;
    incompatible.push_stages = vertex.push_stages;
    incompatible.push_data = vertex.push_data;

    osvgpu_graphics_push_state state{};
    osvgpu_submission_uniform_draw snapshot{};
    apply_graphics_push(state, vertex);
    assert(snapshot_graphics_push(snapshot, draw, state) == VK_ERROR_INITIALIZATION_FAILED);
    apply_graphics_push(state, fragment);
    apply_graphics_push(state, incompatible);
    assert(snapshot_graphics_push(snapshot, draw, state) == VK_ERROR_INITIALIZATION_FAILED);
    apply_graphics_push(state, vertex);
    assert(snapshot_graphics_push(snapshot, draw, state) == VK_SUCCESS);
    assert(snapshot.bindings[0].slot == 2 && snapshot.bindings[0].range == 16 &&
        snapshot.bindings[0].offset == 0);
    assert(snapshot.bindings[1].slot == 5 && snapshot.bindings[1].range == 32 &&
        snapshot.bindings[1].offset == 256);
    assert(!std::memcmp(snapshot.push_values[0], vertex_bytes, 16));
    assert(!std::memcmp(snapshot.push_values[1] + 16, fragment_bytes, 16));

    // The descriptor for the fragment stage stays intact when the vertex push is resolved.
    pipeline.uniforms[1].push_constant = 0;
    snapshot.bindings[1] = {0, 6, 512, 32};
    snapshot.allocations[1] = 17;
    assert(snapshot_graphics_push(snapshot, draw, state) == VK_SUCCESS);
    assert(snapshot.bindings[1].slot == 6 && snapshot.bindings[1].offset == 512 &&
        snapshot.bindings[1].range == 32 && snapshot.allocations[1] == 17);
    puts("graphics push ranges, layout compatibility, and per-stage resource selection passed");
}
