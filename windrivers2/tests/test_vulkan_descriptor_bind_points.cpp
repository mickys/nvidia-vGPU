// Compile the production recorder with synthetic device capabilities and
// descriptor objects so no adapter or WDDM callbacks are required.
#include "../src/um/osvgpu_vulkan_icd.cpp"

int main()
{
    const struct {
        const char *name;
        bool graphics;
        bool uniform;
        bool compute;
        bool expect_graphics;
        bool expect_compute;
    } profiles[] = {
        {"graphics-only", true, true, false, true, false},
        {"compute-only", false, false, true, false, true},
        {"graphics+compute", true, true, true, true, true},
        {"graphics without uniforms", true, false, false, false, false},
        {"neither", false, false, false, false, false},
    };

    // The fixture is built separately with each production gate setting.
    constexpr bool compute_gate = OSVGPU_VULKAN_TEST_COMPUTE != 0;
    std::printf("descriptor compute gate: %d\n", int(compute_gate));
    bool passed = true;
    for (const auto &profile : profiles) {
        osvgpu_transfer_owner transfer{};
        transfer.backend.spirv_render_pass = profile.graphics;
        transfer.backend.spirv_graphics_uniform = profile.uniform;
        transfer.backend.spirv_compute_store = profile.compute;

        VkDevice_T device{};
        device.transfer = &transfer;
        VkDescriptorSet_T set{};
        set.owner = &device;
        VkDescriptorPool_T descriptors{};
        descriptors.owner = &device;
        descriptors.sets = &set;
        set.pool = &descriptors;
        device.descriptor_pools = &descriptors;

        osvgpu_pipeline_set_layout set_layout{};
        VkPipelineLayout_T layout{};
        layout.owner = &device;
        layout.set_layout_count = 1;
        layout.set_layouts = &set_layout;
        device.pipeline_layouts = &layout;

        VkCommandPool_T pool{};
        pool.owner = &device;
        pool.live = true;
        const VkDescriptorSet handle = &set;
        for (VkPipelineBindPoint point : {VK_PIPELINE_BIND_POINT_GRAPHICS,
                                         VK_PIPELINE_BIND_POINT_COMPUTE}) {
            VkCommandBuffer_T buffer{};
            buffer.owner = &device;
            buffer.pool = &pool;
            buffer.live = true;
            buffer.state = osvgpu_command_state::recording;
            cmd_bind_descriptor_sets(&buffer, point, &layout, 0, 1, &handle, 0, nullptr);
            const bool graphics = point == VK_PIPELINE_BIND_POINT_GRAPHICS;
            const bool expected = graphics ? profile.expect_graphics :
                compute_gate && profile.expect_compute;
            const bool match = expected ?
                !buffer.bad_command && buffer.commands && buffer.commands->bind_point == point :
                buffer.bad_command && !buffer.commands;
            std::printf("%s / %s: %s\n", profile.name, graphics ? "graphics" : "compute",
                match ? "PASS" : "FAIL");
            passed = passed && match;
            reset_recording(buffer);
        }
    }
    return passed ? 0 : 1;
}
