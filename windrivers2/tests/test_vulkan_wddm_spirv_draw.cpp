// SPDX-License-Identifier: MIT
#define WIN32_NO_STATUS
#include <dxgi1_2.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
#include <cstdio>
#include <cstdlib>

#include "../src/um/osvgpu_vulkan_wddm.hpp"

#define CHECK(condition) do { \
    if (!(condition)) { \
        std::fprintf(stderr, "line %d: %s\n", __LINE__, #condition); \
        std::exit(1); \
    } \
} while (0)

static osvgpu_wddm_spirv_draw commands[2];
static D3DDDI_ALLOCATIONLIST refs[2][4];
static UINT renders, signals;
static bool fail_render, fail_signal, with_vertices;
static HANDLE event;

static NTSTATUS APIENTRY render(D3DKMT_RENDER *args)
{
    const UINT previous = renders++ % 2;
    const UINT next = 1 - previous;
    const auto &packet = commands[previous];
    const UINT count = with_vertices ? 4 : 3;
    CHECK(args->hContext == 42);
    CHECK(args->CommandLength == sizeof(packet) && args->NewCommandBufferSize == sizeof(packet));
    CHECK(args->AllocationCount == count && args->NewAllocationListSize == 4);
    CHECK(packet.magic == OSVGPU_WDDM_COMMAND_MAGIC);
    CHECK(packet.version == OSVGPU_WDDM_COMMAND_VERSION);
    CHECK(packet.size == sizeof(packet) && packet.operation == OSVGPU_WDDM_COMMAND_SPIRV_DRAW);
    CHECK(packet.vertex_inputs == with_vertices && packet.state.vertex_count == 3);
    CHECK(packet.vertex_bytes == 64 && packet.fragment_bytes == 288);
    for (UINT i = 0; i < count; ++i) {
        CHECK(refs[previous][i].hAllocation == 10 + i);
        CHECK(refs[previous][i].WriteOperation == (i == 0));
    }
    args->pNewCommandBuffer = &commands[next];
    args->pNewAllocationList = refs[next];
    return fail_render ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS;
}

static NTSTATUS APIENTRY signal(const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args)
{
    ++signals;
    CHECK(args->BroadcastContextCount == 1 && args->BroadcastContextArray[0] == 42);
    CHECK(args->Flags.EnqueueCpuEvent && !args->Flags.SignalAtSubmission);
    event = args->CpuEventHandle;
    CHECK(event);
    if (fail_signal)
        return STATUS_INVALID_PARAMETER;
    CHECK(SetEvent(event));
    return STATUS_SUCCESS;
}

static osvgpu_umd_resource_desc allocation_desc;
static UINT allocations;
static bool fail_create;

static NTSTATUS APIENTRY create_allocation(D3DKMT_CREATEALLOCATION *args)
{
    ++allocations;
    CHECK(args->hDevice == 7 && args->NumAllocations == 1);
    const auto &info = args->pAllocationInfo[0];
    CHECK(info.PrivateDriverDataSize == sizeof(allocation_desc));
    allocation_desc = *static_cast<const osvgpu_umd_resource_desc *>(info.pPrivateDriverData);
    CHECK(allocation_desc.user_address == reinterpret_cast<ULONG_PTR>(info.pSystemMem));
    CHECK(allocation_desc.magic == OSVGPU_UMD_RESOURCE_MAGIC);
    CHECK(allocation_desc.version == OSVGPU_UMD_RESOURCE_VERSION);
    CHECK(allocation_desc.size == sizeof(allocation_desc));
    args->pAllocationInfo[0].hAllocation = 10 + allocations - 1;
    return fail_create ? STATUS_NO_MEMORY : STATUS_SUCCESS;
}

static void test_draw_allocations()
{
    const auto layout = osvgpu_wddm_rgba8_attachment_layout(32, 24);
    CHECK(layout.pitch == 256 && layout.bytes == 8192);
    CHECK(!osvgpu_wddm_rgba8_attachment_layout(0, 24).bytes);
    CHECK(!osvgpu_wddm_rgba8_attachment_layout(UINT32_MAX, UINT32_MAX).bytes);
    void *backing = VirtualAlloc(nullptr, layout.bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    CHECK(backing);
    osvgpu_wddm_calls calls{};
    calls.create_allocation = create_allocation;
    D3DKMT_HANDLE handle = 123;
    bool owned = true;
    CHECK(osvgpu_create_wddm_rgba8_attachment(7, backing, 4096, 32, 24,
        handle, owned, calls) == STATUS_INVALID_PARAMETER);
    CHECK(!handle && !owned && !allocations);
    CHECK(osvgpu_create_wddm_rgba8_attachment(7, backing, layout.bytes, 32, 24,
        handle, owned, calls) == STATUS_SUCCESS);
    CHECK(handle == 10 && owned && allocations == 1);
    CHECK(allocation_desc.width == 32 && allocation_desc.height == 24);
    CHECK(allocation_desc.pitch == layout.pitch && allocation_desc.allocation_bytes == layout.bytes);
    CHECK(!allocation_desc.flags && allocation_desc.format == OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM);

    CHECK(osvgpu_create_wddm_shader_image(7, backing, 4096, 65, handle, owned, calls)
        == STATUS_INVALID_PARAMETER);
    CHECK(osvgpu_create_wddm_shader_image(7, backing, 4096, 4096, handle, owned, calls)
        == STATUS_INVALID_PARAMETER);
    CHECK(!handle && !owned && allocations == 1);
    CHECK(osvgpu_create_wddm_shader_image(7, backing, 4096, 64, handle, owned, calls)
        == STATUS_SUCCESS);
    CHECK(handle == 11 && owned && allocations == 2);
    CHECK(allocation_desc.width == 192 && allocation_desc.pitch == 192);
    CHECK(allocation_desc.height == 1 && allocation_desc.allocation_bytes == 4096);
    CHECK(allocation_desc.flags == OSVGPU_UMD_RESOURCE_BUFFER && !allocation_desc.format);

    fail_create = true;
    CHECK(osvgpu_create_wddm_shader_image(7, backing, 8192, 4096, handle, owned, calls)
        == STATUS_NO_MEMORY);
    CHECK(handle == 12 && owned && allocations == 3);
    CHECK(allocation_desc.width == 4224 && allocation_desc.allocation_bytes == 8192);
    CHECK(VirtualFree(backing, 0, MEM_RELEASE)); // Mock handles do not pin pages.
}

// Model the merged miniport's exact opcode, length and draw-count checks.
static osvgpu_wddm_spirv_indexed_pass pass_command;
static D3DDDI_ALLOCATIONLIST pass_refs[4];
static UINT legacy_passes;

static NTSTATUS APIENTRY legacy_render(D3DKMT_RENDER *args)
{
    constexpr UINT old_packet_bytes = 176;
    const auto &packet = pass_command.pass;
    const UINT vertices = packet.draw.state.vertex_count;
    if (args->CommandLength != old_packet_bytes || packet.draw.size != old_packet_bytes ||
        packet.draw.magic != OSVGPU_WDDM_COMMAND_MAGIC ||
        packet.draw.version != OSVGPU_WDDM_COMMAND_VERSION || packet.draw.operation != 21 ||
        packet.draw.state.first_vertex || (vertices && vertices != 3) ||
        args->AllocationCount != (vertices ? 4u : 1u))
        return STATUS_INVALID_PARAMETER;
    CHECK(packet.rgba[1] == 0x3f800000u);
    for (UINT i = 0; i < args->AllocationCount; ++i) {
        CHECK(pass_refs[i].hAllocation == 10 + i);
        CHECK(pass_refs[i].WriteOperation == (i == 0));
    }
    ++legacy_passes;
    args->pNewCommandBuffer = &pass_command;
    args->pNewAllocationList = pass_refs;
    args->NewCommandBufferSize = sizeof(pass_command);
    args->NewAllocationListSize = 4;
    return STATUS_SUCCESS;
}

static void test_legacy_miniport()
{
    osvgpu_wddm_probe_state state{};
    state.context = 42;
    state.command_buffer = &pass_command;
    state.command_buffer_bytes = sizeof(pass_command);
    state.allocation_list = pass_refs;
    state.allocation_list_size = 4;
    state.spirv_render_pass = true;
    osvgpu_wddm_calls calls{};
    calls.render = legacy_render;
    calls.signal = signal;
    osvgpu_wddm_spirv_render_pass packet{};
    packet.rgba[1] = 0x3f800000u;
    CHECK(osvgpu_submit_wddm_spirv_render_pass(state, calls, packet, 10, 0, 0, 0) == STATUS_SUCCESS);
    packet.draw.state.vertex_count = 3;
    packet.instances = 1;
    CHECK(osvgpu_submit_wddm_spirv_render_pass(state, calls, packet, 10, 11, 12, 13) == STATUS_SUCCESS);
    packet.instances = 2;
    CHECK(osvgpu_submit_wddm_spirv_render_pass(state, calls, packet, 10, 11, 12, 13) == STATUS_NOT_SUPPORTED);
    CHECK(legacy_passes == 2);
    std::puts("New ICD to legacy miniport: exact legacy clear and triangle, extended draw rejected");
}

// The KMT fixture gives back exactly the sizes requested. Use two
// distinct views so the second submit cannot accidentally use the old view.
static osvgpu_wddm_spirv_render_pass mixed_commands[2];
static D3DDDI_ALLOCATIONLIST mixed_refs[2][4];
static unsigned mixed_round;
static bool mixed_compute_first;

static NTSTATUS APIENTRY render_mixed(D3DKMT_RENDER *args)
{
    const unsigned current = mixed_round++, next = 1 - current;
    CHECK(current < 2 && args->hContext == 42);
    const bool compute = (current == 0) == mixed_compute_first;
    uint32_t header[4];
    std::memcpy(header, &mixed_commands[current], sizeof(header));
    CHECK(header[3] == (compute ? OSVGPU_WDDM_COMMAND_COMPUTE_PREPARE :
        OSVGPU_WDDM_COMMAND_SPIRV_EXTENDED_PASS));
    CHECK(args->CommandLength == (compute ? sizeof(osvgpu_wddm_compute_prepare) :
        sizeof(osvgpu_wddm_spirv_render_pass)));
    CHECK(args->AllocationCount == (compute ? 2u : 4u));
    for (unsigned i = 0; i < args->AllocationCount; ++i) {
        CHECK(mixed_refs[current][i].hAllocation == (compute ? 20 : 10) + i);
        CHECK(mixed_refs[current][i].WriteOperation == (i == (compute ? 1u : 0u)));
    }
    CHECK(args->NewCommandBufferSize == sizeof(osvgpu_wddm_spirv_render_pass) &&
        args->NewAllocationListSize == 4);
    args->pNewCommandBuffer = &mixed_commands[next];
    args->pNewAllocationList = mixed_refs[next];
    return STATUS_SUCCESS;
}

static void check_mixed_replacement_views(bool compute_first)
{
    mixed_round = 0;
    mixed_compute_first = compute_first;
    fail_signal = false;
    osvgpu_wddm_calls calls{};
    calls.render = render_mixed;
    calls.signal = signal;
    osvgpu_wddm_probe_state state{};
    state.context = 42;
    state.spirv_compute_store = state.spirv_render_pass = state.spirv_extended = true;
    state.command_buffer = &mixed_commands[0];
    state.command_buffer_bytes = sizeof(mixed_commands[0]);
    state.allocation_list = mixed_refs[0];
    state.allocation_list_size = 4;
    const UINT prev_signals = signals;
    for (unsigned i = 0; i < 2; ++i) {
        if ((i == 0) == compute_first) {
            osvgpu_wddm_compute_prepare compute{};
            compute.operation = OSVGPU_WDDM_COMMAND_COMPUTE_PREPARE;
            const D3DKMT_HANDLE allocations[] = {20, 21};
            CHECK(osvgpu_submit_wddm_packet(state, calls, &compute, sizeof(compute),
                allocations, 2, 1) == STATUS_SUCCESS);
        } else {
            osvgpu_wddm_spirv_render_pass draw{};
            draw.draw.state.vertex_count = 3;
            draw.instances = 1;
            CHECK(osvgpu_submit_wddm_spirv_render_pass(state, calls, draw, 10, 11, 12, 13)
                == STATUS_SUCCESS);
        }
    }
    CHECK(mixed_round == 2 && signals == prev_signals + 2);
}

static unsigned general_mixed_renders;
static bool general_mixed_compute_first, general_mixed_dispatch_base;
#ifdef OSVGPU_SPIRV_SAMPLED_MAX_REFS
static constexpr UINT general_mixed_bytes =
    sizeof(osvgpu_wddm_spirv_sampled_draw) + OSVGPU_OCCLUSION_HEADER_BYTES;
static constexpr UINT general_mixed_refs = OSVGPU_SPIRV_SAMPLED_MAX_REFS + 1;
#else
static constexpr UINT general_mixed_bytes =
    sizeof(osvgpu_wddm_spirv_output_draw) + OSVGPU_OCCLUSION_HEADER_BYTES;
static constexpr UINT general_mixed_refs = OSVGPU_SPIRV_COMPUTE_STORAGE_SLOTS + 1;
#endif
static uint32_t general_mixed_commands[2][(general_mixed_bytes + 3) / 4];
static D3DDDI_ALLOCATIONLIST general_mixed_allocations[2][general_mixed_refs];

static NTSTATUS APIENTRY render_general_mixed(D3DKMT_RENDER *args)
{
    const unsigned current = general_mixed_renders++;
    CHECK(current < 2 && args->hContext == 42);
    const bool compute = (current == 0) == general_mixed_compute_first;
    CHECK(general_mixed_commands[current][3] == (compute ?
        OSVGPU_WDDM_COMMAND_COMPUTE_GENERAL : OSVGPU_WDDM_COMMAND_SPIRV_OUTPUT_DRAW));
    CHECK(args->CommandLength == (compute ? (general_mixed_dispatch_base ? sizeof(osvgpu_wddm_compute_general) :
        OSVGPU_WDDM_COMPUTE_GENERAL_BASE_BYTES) :
        sizeof(osvgpu_wddm_spirv_output_draw)));
    CHECK(args->AllocationCount == (compute ? 2u : 4u));
    CHECK(args->NewCommandBufferSize == general_mixed_bytes);
    CHECK(args->NewAllocationListSize == general_mixed_refs);
    args->pNewCommandBuffer = general_mixed_commands[1 - current];
    args->pNewAllocationList = general_mixed_allocations[1 - current];
    return STATUS_SUCCESS;
}

static void check_general_mixed_replacement_views(bool compute_first, bool dispatch_base)
{
    general_mixed_renders = 0;
    general_mixed_compute_first = compute_first;
    general_mixed_dispatch_base = dispatch_base;
    fail_signal = false;
    osvgpu_wddm_calls calls{};
    calls.render = render_general_mixed;
    calls.signal = signal;
    osvgpu_wddm_probe_state state{};
    state.context = 42;
    state.spirv_compute_store = state.isolated_general_compute = true;
    state.general_dispatch_base = dispatch_base;
    state.spirv_render_pass = state.spirv_extended = state.spirv_indexed = true;
    state.spirv_attachment_work = state.spirv_graphics_uniform = true;
    state.spirv_raster_state = state.spirv_output_state = state.occlusion = true;
#ifdef OSVGPU_SPIRV_SAMPLED_MAX_REFS
    state.spirv_sampled = true;
#endif
    state.command_buffer = general_mixed_commands[0];
    state.command_buffer_bytes = general_mixed_bytes;
    state.allocation_list = general_mixed_allocations[0];
    state.allocation_list_size = general_mixed_refs;
    const UINT prev_signals = signals;
    for (unsigned i = 0; i < 2; ++i) {
        if ((i == 0) == compute_first) {
            osvgpu_wddm_compute_general packet{};
            packet.operation = OSVGPU_WDDM_COMMAND_COMPUTE_GENERAL;
            packet.size = dispatch_base ? sizeof(packet) : OSVGPU_WDDM_COMPUTE_GENERAL_BASE_BYTES;
            const D3DKMT_HANDLE allocations[] = {20, 21};
            CHECK(osvgpu_submit_wddm_packet(state, calls, &packet, packet.size,
                allocations, 2, 1) == STATUS_SUCCESS);
        } else {
            osvgpu_wddm_spirv_render_pass packet{};
            packet.draw.state.vertex_count = 3;
            packet.instances = 1;
            const osvgpu_spirv_raster_state raster{};
            const osvgpu_spirv_output_state output{};
            CHECK(osvgpu_submit_wddm_spirv_render_pass(state, calls, packet, 10, 11, 12, 13,
                0, {}, true, nullptr, nullptr, &raster, &output) == STATUS_SUCCESS);
        }
    }
    CHECK(general_mixed_renders == 2 && signals == prev_signals + 2);
    std::printf("PASS mixed general compute and graphics order=%s bytes=%u refs=%u extended=%u\n",
        compute_first ? "compute-first" : "graphics-first", general_mixed_bytes, general_mixed_refs,
        static_cast<unsigned>(dispatch_base));
}

alignas(osvgpu_wddm_spirv_uniform_draw) static unsigned char depth_commands[2]
    [sizeof(osvgpu_wddm_spirv_uniform_draw)];
static D3DDDI_ALLOCATIONLIST depth_refs[2][OSVGPU_SPIRV_DEPTH_UNIFORM_MAX_REFS];
static unsigned depth_round;

static NTSTATUS APIENTRY render_depth(D3DKMT_RENDER *args)
{
    const unsigned round = depth_round++;
    const unsigned current = round % 2, next = 1 - current;
    CHECK(round < 4 && args->hContext == 42);
    CHECK(args->NewCommandBufferSize == (round < 3 ? sizeof(osvgpu_wddm_spirv_indexed_pass) :
            sizeof(osvgpu_wddm_spirv_uniform_draw)) &&
        args->NewAllocationListSize == (round < 3 ? 6 : OSVGPU_SPIRV_DEPTH_UNIFORM_MAX_REFS));
    if (!round) {
        osvgpu_wddm_spirv_depth_clear packet{};
        std::memcpy(&packet, depth_commands[current], sizeof(packet));
        CHECK(args->AllocationCount == 1 && args->CommandLength == sizeof(packet));
        CHECK(packet.magic == OSVGPU_WDDM_COMMAND_MAGIC && packet.version == OSVGPU_WDDM_COMMAND_VERSION);
        CHECK(packet.size == sizeof(packet) && packet.operation == OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_CLEAR);
        CHECK(packet.value == 0x3f800000 && depth_refs[current][0].hAllocation == 14 &&
            depth_refs[current][0].WriteOperation);
    } else if (round == 3) {
        osvgpu_wddm_spirv_depth_uniform_draw packet{};
        std::memcpy(&packet, depth_commands[current], sizeof(packet));
        CHECK(args->AllocationCount == 8 && args->CommandLength == sizeof(packet));
        CHECK(packet.depth.draw.operation == OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_UNIFORM_DRAW &&
            packet.depth.draw.size == sizeof(packet) && packet.depth.depth_write == 1);
        CHECK(packet.uniform[0].allocation == 5 && packet.uniform[0].slot == 1 &&
            packet.uniform[0].offset == 0 && packet.uniform[0].range == 16);
        CHECK(packet.uniform[1].allocation == 6 && packet.uniform[1].slot == 2 &&
            packet.uniform[1].offset == 256 && packet.uniform[1].range == 16);
        const D3DKMT_HANDLE handles[] = {10, 11, 12, 13, 14, 16, 17, 15};
        for (unsigned i = 0; i < ARRAYSIZE(handles); ++i) {
            CHECK(depth_refs[current][i].hAllocation == handles[i]);
            CHECK(depth_refs[current][i].WriteOperation == (i == 0 || i == 4 || i == 7));
        }
    } else {
        osvgpu_wddm_spirv_depth_draw packet{};
        std::memcpy(&packet, depth_commands[current], sizeof(packet));
        CHECK(args->AllocationCount == 6 && args->CommandLength == sizeof(packet));
        CHECK(packet.draw.magic == OSVGPU_WDDM_COMMAND_MAGIC &&
            packet.draw.version == OSVGPU_WDDM_COMMAND_VERSION);
        CHECK(packet.draw.size == sizeof(packet) &&
            packet.draw.operation == OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_DRAW);
        CHECK(packet.compare == 2 && packet.depth_write == round - 1 && packet.instances == 1);
        CHECK(packet.draw.vertex_inputs == 1 && packet.draw.state.vertex_count == 3 &&
            packet.draw.state.first_vertex == 4);
        for (unsigned i = 0; i < 6; ++i) {
            CHECK(depth_refs[current][i].hAllocation == 10 + i);
            CHECK(depth_refs[current][i].WriteOperation == (i == 0 || i == 5 || (i == 4 && round == 2)));
        }
    }
    args->pNewCommandBuffer = depth_commands[next];
    args->pNewAllocationList = depth_refs[next];
    args->NewCommandBufferSize = sizeof(depth_commands[next]);
    args->NewAllocationListSize = ARRAYSIZE(depth_refs[next]);
    return STATUS_SUCCESS;
}

static void check_depth_packets()
{
    osvgpu_wddm_calls calls{};
    calls.render = render_depth;
    calls.signal = signal;
    osvgpu_wddm_probe_state state{};
    state.context = 42;
    state.spirv_render_pass = state.spirv_extended = state.spirv_indexed = state.spirv_attachment_work = true;
    state.command_buffer = depth_commands[0];
    state.command_buffer_bytes = sizeof(depth_commands[0]);
    state.allocation_list = depth_refs[0];
    state.allocation_list_size = 6;
    CHECK(osvgpu_submit_wddm_depth_clear(state, calls, 14, 0x3f800000) == STATUS_NOT_SUPPORTED);
    state.spirv_depth_draw = true;
    const UINT previous_signals = signals;
    CHECK(osvgpu_submit_wddm_depth_clear(state, calls, 14, 0x3f800000) == STATUS_SUCCESS);
    osvgpu_wddm_spirv_depth_draw draw{};
    draw.draw.vertex_inputs = 1;
    draw.draw.state.vertex_count = 3;
    draw.draw.state.first_vertex = 4;
    draw.compare = 2;
    draw.instances = 1;
    CHECK(osvgpu_submit_wddm_depth_draw(state, calls, draw, 10, 11, 12, 13, 14, 15) == STATUS_SUCCESS);
    draw.depth_write = 1;
    CHECK(osvgpu_submit_wddm_depth_draw(state, calls, draw, 10, 11, 12, 13, 14, 15) == STATUS_SUCCESS);
    const osvgpu_spirv_uniform_binding uniform[] = {{0, 1, 0, 16}, {0, 2, 256, 16}};
    const D3DKMT_HANDLE uniform_allocations[] = {16, 17};
    CHECK(osvgpu_submit_wddm_depth_draw(state, calls, draw, 10, 11, 12, 13, 14, 15,
        uniform, uniform_allocations) == STATUS_NOT_SUPPORTED);
    CHECK(depth_round == 3 && signals == previous_signals + 3);
    state.spirv_graphics_uniform = state.spirv_depth_uniform_draw = true;
    state.allocation_list_size = OSVGPU_SPIRV_DEPTH_UNIFORM_MAX_REFS;
    CHECK(osvgpu_submit_wddm_depth_draw(state, calls, draw, 10, 11, 12, 13, 14, 15,
        uniform, uniform_allocations) == STATUS_SUCCESS);
    CHECK(depth_round == 4 && signals == previous_signals + 4);
}

static osvgpu_wddm_spirv_indexed_pass clear_packet;
static D3DDDI_ALLOCATIONLIST clear_refs[4];
static UINT clear_renders;

static NTSTATUS APIENTRY render_rgba8_4x_clear(D3DKMT_RENDER *args)
{
    ++clear_renders;
    const auto &draw = clear_packet.pass.draw;
    CHECK(args->hContext == 42 && args->CommandLength == sizeof(clear_packet));
    CHECK(args->AllocationCount == 1 && clear_refs[0].hAllocation == 21 &&
        clear_refs[0].WriteOperation);
    CHECK(draw.magic == OSVGPU_WDDM_COMMAND_MAGIC && draw.version == OSVGPU_WDDM_COMMAND_VERSION);
    CHECK(draw.size == sizeof(clear_packet) && draw.operation == OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK);
    CHECK(!draw.state.vertex_count && !clear_packet.index.element_bytes);
    CHECK(!draw.state.scissor[0] && !draw.state.scissor[1] &&
        draw.state.scissor[2] == 9 && draw.state.scissor[3] == 5);
    CHECK(!clear_packet.pass.rgba[0] && !clear_packet.pass.rgba[1] &&
        clear_packet.pass.rgba[2] == 0x3f800000u && clear_packet.pass.rgba[3] == 0x3f800000u);
    args->pNewCommandBuffer = &clear_packet;
    args->pNewAllocationList = clear_refs;
    return STATUS_SUCCESS;
}

static void check_rgba8_4x_clear()
{
    osvgpu_wddm_calls calls{};
    calls.render = render_rgba8_4x_clear;
    calls.signal = signal;
    osvgpu_wddm_probe_state state{};
    state.context = 42;
    state.command_buffer = &clear_packet;
    state.command_buffer_bytes = sizeof(clear_packet);
    state.allocation_list = clear_refs;
    state.allocation_list_size = ARRAYSIZE(clear_refs);
    state.spirv_render_pass = true;
    const uint32_t rgba[] = {0, 0, 0x3f800000u, 0x3f800000u};
    CHECK(osvgpu_submit_wddm_rgba8_4x_clear(state, calls, 21, 9, 5, rgba) == STATUS_NOT_SUPPORTED);
    state.spirv_attachment_work = true;
    CHECK(osvgpu_submit_wddm_rgba8_4x_clear(state, calls, 0, 9, 5, rgba) == STATUS_INVALID_PARAMETER);
    CHECK(osvgpu_submit_wddm_rgba8_4x_clear(state, calls, 21, 0, 5, rgba) == STATUS_INVALID_PARAMETER);
    CHECK(osvgpu_submit_wddm_rgba8_4x_clear(state, calls, 21, 9, 1025, rgba) == STATUS_INVALID_PARAMETER);
    CHECK(osvgpu_submit_wddm_rgba8_4x_clear(state, calls, 21, 9, 5, nullptr) == STATUS_INVALID_PARAMETER);
    CHECK(!clear_renders);

    const UINT previous_signals = signals;
    CHECK(osvgpu_submit_wddm_rgba8_4x_clear(state, calls, 21, 9, 5, rgba) == STATUS_SUCCESS);
    CHECK(clear_renders == 1 && signals == previous_signals + 1);
    fail_signal = true;
    CHECK(osvgpu_submit_wddm_rgba8_4x_clear(state, calls, 21, 9, 5, rgba) == STATUS_INVALID_PARAMETER);
    CHECK(clear_renders == 2 && signals == previous_signals + 2);
    fail_signal = false;
    std::puts("Vulkan WDDM RGBA8 4x clear: packet, write reference and completion checks passed");
}

int main()
{
    check_general_mixed_replacement_views(true, false);
    check_general_mixed_replacement_views(false, false);
    check_general_mixed_replacement_views(true, true);
    check_general_mixed_replacement_views(false, true);
    signals = 0;
    test_draw_allocations();
    osvgpu_wddm_probe_state state{};
    state.context = 42;
    state.command_buffer = &commands[0];
    state.command_buffer_bytes = sizeof(commands[0]);
    state.allocation_list = refs[0];
    state.allocation_list_size = 4;

    osvgpu_wddm_calls calls{};
    calls.render = render;
    calls.signal = signal;
    osvgpu_wddm_spirv_draw packet{};
    packet.vertex_bytes = 64;
    packet.fragment_bytes = 288;
    packet.state.vertex_count = 3;

    CHECK(osvgpu_submit_wddm_spirv_draw(state, calls, packet, 10, 11, 12, 0)
        == STATUS_NOT_SUPPORTED);
    state.spirv_submit = true;
    CHECK(osvgpu_submit_wddm_spirv_draw(state, calls, packet, 10, 11, 12, 13)
        == STATUS_INVALID_PARAMETER);
    packet.vertex_inputs = 1;
    state.allocation_list_size = 3;
    CHECK(osvgpu_submit_wddm_spirv_draw(state, calls, packet, 10, 11, 12, 13)
        == STATUS_NOT_SUPPORTED);
    CHECK(renders == 0 && signals == 0);
    state.allocation_list_size = 4;

    with_vertices = true;
    CHECK(osvgpu_submit_wddm_spirv_draw(state, calls, packet, 10, 11, 12, 13)
        == STATUS_SUCCESS);
    CHECK(state.command_buffer == &commands[1] && state.allocation_list == refs[1]);
    CHECK(renders == 1 && signals == 1);

    with_vertices = false;
    packet.vertex_inputs = 0;
    fail_signal = true;
    CHECK(osvgpu_submit_wddm_spirv_draw(state, calls, packet, 10, 11, 12, 0)
        == STATUS_INVALID_PARAMETER);
    CHECK(state.command_buffer == &commands[0] && state.allocation_list == refs[0]);
    CHECK(renders == 2 && signals == 2);

    fail_render = true;
    CHECK(osvgpu_submit_wddm_spirv_draw(state, calls, packet, 10, 11, 12, 0)
        == STATUS_UNSUCCESSFUL);
    CHECK(state.command_buffer == &commands[0] && state.allocation_list == refs[0]);
    CHECK(renders == 3 && signals == 2);

    fail_signal = false;
    test_legacy_miniport();
    check_mixed_replacement_views(true);
    check_mixed_replacement_views(false);
    std::puts("Vulkan WDDM minimal replacement views: compute-draw and draw-compute passed");
    check_depth_packets();
    check_rgba8_4x_clear();
    std::puts("Vulkan WDDM draw fixture passed: draw allocation descriptors, packet, allocation roles, replacement views and completion");
}
