// SPDX-License-Identifier: MIT
#include <vulkan/vulkan.h>
#include <cassert>
#include <initializer_list>

#include "../src/um/vulkan/compute_sync_scopes.inc"

int main()
{
    assert(!wait_scope_valid(0, true, true));
    for (bool compute : {false, true}) {
        for (bool graphics : {false, true}) {
            const bool combined = compute && graphics;
            assert(wait_scope_valid(transfer_wait_stages, compute, graphics));
            assert(wait_scope_valid(VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, compute, graphics) == compute);
            assert(wait_scope_valid(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, compute, graphics) == compute);
            assert(wait_scope_valid(graphics_stages, compute, graphics) == combined);
            assert(wait_scope_valid(VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT, compute, graphics) == combined);
            assert(!wait_scope_valid(VK_PIPELINE_STAGE_HOST_BIT, compute, graphics));
            assert(!wait_scope_valid(VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT, compute, graphics));
            assert(!wait_scope_valid(VK_PIPELINE_STAGE_TESSELLATION_CONTROL_SHADER_BIT, compute, graphics));
            assert(!wait_scope_valid(VK_PIPELINE_STAGE_TESSELLATION_EVALUATION_SHADER_BIT, compute, graphics));
        }
    }
    for (bool graphics : {false, true}) {
        assert(compute_barrier_access_valid(VK_ACCESS_INDIRECT_COMMAND_READ_BIT,
            VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, graphics));
        assert(compute_barrier_access_valid(VK_ACCESS_INDIRECT_COMMAND_READ_BIT |
            VK_ACCESS_UNIFORM_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, graphics));
        assert(compute_barrier_access_valid(VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, graphics));
        assert(compute_barrier_access_valid(VK_ACCESS_INDEX_READ_BIT,
            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, graphics) == graphics);
        assert(compute_barrier_access_valid(VK_ACCESS_HOST_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, graphics));
        assert(!compute_barrier_access_valid(VK_ACCESS_HOST_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, graphics));
        assert(!compute_barrier_access_valid(VK_ACCESS_INDIRECT_COMMAND_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, graphics));
        assert(!compute_barrier_access_valid(VK_ACCESS_UNIFORM_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, graphics));
    }
    assert(compute_barrier_access_valid(VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INPUT_ATTACHMENT_READ_BIT,
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, true));
    assert(compute_barrier_access_valid(VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, true));
    assert(compute_barrier_access_valid(VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
        VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, true));
    assert(!compute_barrier_access_valid(VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, true));
    assert(compute_barrier_access_valid(VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
        VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT, true));
    assert(!compute_barrier_access_valid(VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT, true));
}
