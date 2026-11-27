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
    CHECK(args->AllocationCount == count && args->NewAllocationListSize == count);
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

int main()
{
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

    std::puts("Vulkan WDDM draw fixture passed: packet, allocation roles, replacement views and completion");
}
