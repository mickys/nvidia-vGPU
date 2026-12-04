// SPDX-License-Identifier: MIT
// Recording tests for the vkCmdSet* dynamic state commands. No draw is made.
//
// Four builds share the checks:
//   test_vulkan_dynamic_state.exe <vulkan-1.dll> [<icd.dll>]
//     goes through a Khronos loader to the shipped ICD. With an ICD path the
//     loader uses VK_LUNARG_direct_driver_loading in exclusive mode, and the
//     ICD's own vkGetInstanceProcAddr is checked too. A setter returns nothing,
//     so receipt by the driver is observed through the command pool's allocator
//     and the result of vkEndCommandBuffer: first use allocates, a failed
//     allocation and a rejected argument make vkEndCommandBuffer fail. Stored
//     values are not visible here.
//   test_vulkan_dynamic_state_stock_fixture.exe   (-DOSVGPU_WDDM_FIXTURE)
//     links the ICD with controlled WDDM callbacks. Command lookup is that of
//     the shipped ICD (API 1.0, no extended dynamic state extension). Stored
//     state is read back.
//   test_vulkan_dynamic_state_fixture.exe   (... -DOSVGPU_DYNAMIC_STATE_FIXTURE)
//     also advertises the three extended dynamic state extensions on the 1.0
//     device.
//   test_vulkan_dynamic_state_core13_fixture.exe
//     (... -DOSVGPU_FIXTURE_DEVICE_API_VERSION=VK_API_VERSION_1_3)
//     the same, with the device reporting API 1.3 through the same code that
//     reports 1.0 in the shipped ICD.
// Without a flag the production builds expect release driver 357 (transfer only):
// none of the three extensions. --attachment-work (an extra last argument, for
// every build) is the profile of an adapter with attachment work. The fixtures
// then report it; the production builds expect VK_EXT_extended_dynamic_state3
// alone, which resolves the ten of its commands that need no further extension.
// Note: recording graphics state on a transfer queue family is not valid
// application usage, so on 357 the recording cases show driver behaviour only.
#ifndef OSVGPU_WDDM_FIXTURE
#include "vulkan_native_probe.hpp"
#endif

#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#if defined(OSVGPU_DYNAMIC_STATE_FIXTURE) && !defined(OSVGPU_WDDM_FIXTURE)
#error "the dynamic state fixture needs OSVGPU_WDDM_FIXTURE"
#endif
#ifdef OSVGPU_WDDM_FIXTURE
#define WIN32_NO_STATUS
#include <windows.h>
#include <dxgi1_2.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
#include "../src/um/osvgpu_vulkan_wddm.hpp"
#else
#include <windows.h>
#endif
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>
#include "../src/um/vulkan/dynamic_state.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <vector>

#ifdef OSVGPU_FIXTURE_DEVICE_API_VERSION
static constexpr uint32_t expected_api_version = OSVGPU_FIXTURE_DEVICE_API_VERSION;
#else
static constexpr uint32_t expected_api_version = VK_API_VERSION_1_0;
#endif
static constexpr bool expected_core13 = expected_api_version >= VK_API_VERSION_1_3;

static const char *current_command = "";

// The profile under test.
static bool attachment_work;

[[noreturn]] static void probe_fatal()
{
#ifdef OSVGPU_WDDM_FIXTURE
    std::exit(1);
#else
    vulkan_probe::stop("vulkan checks", 1);
#endif
}

#define CHECK(expression) do { \
    if (!(expression)) { \
        std::printf("FAIL line %d (%s): %s\n", __LINE__, current_command, #expression); \
        std::fflush(stdout); \
        probe_fatal(); \
    } \
} while (0)

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance, const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(VkInstance,
    const osvgpu_vulkan_discovery_backend *);
extern "C" const osvgpu_dynamic_state *osvgpu_vulkan_fixture_dynamic_state(VkCommandBuffer);

namespace fixture {
static const LUID luid{0x1234, 0};
static unsigned char command_buffer[4096];
static D3DDDI_ALLOCATIONLIST allocation_list[16];

static NTSTATUS APIENTRY open_adapter(const D3DKMT_OPENADAPTERFROMLUID *args)
{
    const_cast<D3DKMT_OPENADAPTERFROMLUID *>(args)->hAdapter = 11;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY query_adapter(const D3DKMT_QUERYADAPTERINFO *args)
{
    auto *info = static_cast<osvgpu_umd_adapter_info *>(args->pPrivateDriverData);
    *info = {};
    info->magic = OSVGPU_UMD_ADAPTER_INFO_MAGIC;
    info->version = OSVGPU_UMD_ADAPTER_INFO_VERSION;
    info->size = sizeof(*info);
    info->device_id = 0x26b1;
    info->features = OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY;
    if (attachment_work) {
        info->features |= OSVGPU_UMD_FEATURE_SPIRV_SUBMIT |
            OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS;
        info->reserved = OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128 |
            OSVGPU_UMD_FEATURE2_SPIRV_INDEXED | OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED |
            OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK;
    }
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY create_device(D3DKMT_CREATEDEVICE *args)
{
    args->hDevice = 22;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY create_context(D3DKMT_CREATECONTEXT *args)
{
    args->hContext = 33;
    args->pCommandBuffer = command_buffer;
    args->CommandBufferSize = sizeof(command_buffer);
    args->pAllocationList = allocation_list;
    args->AllocationListSize = 16;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY create_allocation(D3DKMT_CREATEALLOCATION *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY destroy_allocation(const D3DKMT_DESTROYALLOCATION2 *)
{
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY destroy_context(const D3DKMT_DESTROYCONTEXT *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY destroy_device(const D3DKMT_DESTROYDEVICE *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY close_adapter(const D3DKMT_CLOSEADAPTER *) { return STATUS_SUCCESS; }

static bool adapter_at(void *, uint32_t index, LUID *out, bool *candidate, bool *)
{
    if (index) return false;
    *out = luid;
    *candidate = true;
    return true;
}
static NTSTATUS probe(void *, LUID) { return STATUS_SUCCESS; }
} // namespace fixture

extern const osvgpu_wddm_calls fixture_wddm_calls{fixture::open_adapter,
    fixture::query_adapter, fixture::create_device, fixture::create_context,
    fixture::create_allocation, fixture::destroy_allocation, fixture::destroy_context,
    fixture::destroy_device, fixture::close_adapter, nullptr, nullptr, nullptr, nullptr};
bool fixture_wddm_candidate(LUID candidate)
{
    return candidate.LowPart == fixture::luid.LowPart &&
        candidate.HighPart == fixture::luid.HighPart;
}
bool fixture_wddm_pin_module() { return true; }
#endif

// Application allocator for the command pool: counts, records the size and
// scope the driver asked for, and can fail the next call.
struct Allocation {
    size_t size, alignment;
    VkSystemAllocationScope scope;
};

struct Tracker {
    long live = 0;
    long total = 0;
    bool fail = false;
    std::map<void *, Allocation> allocations;
    void *last = nullptr;
    VkAllocationCallbacks callbacks{};

    static void *VKAPI_CALL allocate(void *context, size_t size, size_t alignment,
        VkSystemAllocationScope scope)
    {
        auto *tracker = static_cast<Tracker *>(context);
        if (tracker->fail) return nullptr;
        void *memory = _aligned_malloc(size ? size : 1, alignment < 16 ? 16 : alignment);
        if (memory) {
            ++tracker->live;
            ++tracker->total;
            tracker->allocations[memory] = {size, alignment, scope};
            tracker->last = memory;
        }
        return memory;
    }
    static void *VKAPI_CALL reallocate(void *, void *, size_t, size_t,
        VkSystemAllocationScope)
    {
        return nullptr;
    }
    static void VKAPI_CALL release(void *context, void *memory)
    {
        if (!memory) return;
        auto *tracker = static_cast<Tracker *>(context);
        CHECK(tracker->allocations.erase(memory) == 1); // only live, own pointers
        --tracker->live;
        _aligned_free(memory);
    }
    bool is_live(void *memory) const { return allocations.count(memory) != 0; }
    Tracker()
    {
        callbacks.pUserData = this;
        callbacks.pfnAllocation = allocate;
        callbacks.pfnReallocation = reallocate;
        callbacks.pfnFree = release;
    }
};

// The state outlives the command that allocates it, so the driver must ask for
// object scope: command scope ends when the command returns.
static void *expect_state_allocation(const Tracker &tracker)
{
    CHECK(tracker.last && tracker.is_live(tracker.last));
    const Allocation &allocation = tracker.allocations.at(tracker.last);
    CHECK(allocation.size == sizeof(osvgpu_dynamic_state));
    CHECK(allocation.alignment >= alignof(osvgpu_dynamic_state));
    CHECK(allocation.scope == VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    return tracker.last;
}

struct Api {
    PFN_vkGetInstanceProcAddr gipa = nullptr;
    PFN_vkGetDeviceProcAddr gdpa = nullptr;
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
};

#define DEVICE_FUNCTIONS(X) \
    X(vkDestroyDevice) X(vkGetDeviceQueue) \
    X(vkCreateCommandPool) X(vkDestroyCommandPool) \
    X(vkAllocateCommandBuffers) X(vkFreeCommandBuffers) X(vkResetCommandPool) \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) \
    X(vkResetCommandBuffer) X(vkCmdExecuteCommands) \
    X(vkCreateFence) X(vkDestroyFence) X(vkWaitForFences) X(vkQueueSubmit)

struct Device {
    VkDevice handle = VK_NULL_HANDLE;
#define DECLARE(name) PFN_##name name = nullptr;
    DEVICE_FUNCTIONS(DECLARE)
#undef DECLARE
    Tracker tracker;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer primary = VK_NULL_HANDLE, secondary = VK_NULL_HANDLE;
    long baseline = 0; // live pool allocations with nothing recorded
};

static void open_device(const Api &api, Device &out, std::vector<const char *> extensions)
{
    const auto create = reinterpret_cast<PFN_vkCreateDevice>(
        api.gipa(api.instance, "vkCreateDevice"));
    CHECK(create);
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    CHECK(create(api.physical, &info, nullptr, &out.handle) == VK_SUCCESS && out.handle);
#define LOAD(name) \
    out.name = reinterpret_cast<PFN_##name>(api.gdpa(out.handle, #name)); \
    CHECK(out.name);
    DEVICE_FUNCTIONS(LOAD)
#undef LOAD
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    CHECK(out.vkCreateCommandPool(out.handle, &pool_info, &out.tracker.callbacks,
        &out.pool) == VK_SUCCESS);
    VkCommandBufferAllocateInfo buffers{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    buffers.commandPool = out.pool;
    buffers.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    buffers.commandBufferCount = 1;
    CHECK(out.vkAllocateCommandBuffers(out.handle, &buffers, &out.primary) == VK_SUCCESS);
    buffers.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    CHECK(out.vkAllocateCommandBuffers(out.handle, &buffers, &out.secondary) == VK_SUCCESS);
    out.baseline = out.tracker.live;
}

static void close_device(Device &device)
{
    device.vkDestroyCommandPool(device.handle, device.pool, &device.tracker.callbacks);
    CHECK(device.tracker.live == 0);
    device.vkDestroyDevice(device.handle, nullptr);
}

static void begin(Device &device, VkCommandBuffer buffer)
{
    VkCommandBufferInheritanceInfo inheritance{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
    VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    if (buffer == device.secondary) info.pInheritanceInfo = &inheritance;
    CHECK(device.vkBeginCommandBuffer(buffer, &info) == VK_SUCCESS);
    CHECK(device.tracker.live == device.baseline); // re-recording released the state
}

static void reset(Device &device, VkCommandBuffer buffer)
{
    CHECK(device.vkResetCommandBuffer(buffer, 0) == VK_SUCCESS);
    CHECK(device.tracker.live == device.baseline);
}

template <typename Pfn>
struct Case {
    uint64_t valid_bits; // exact osvgpu_dynamic_state::valid after `record`
    std::function<void(Pfn, VkCommandBuffer)> record;
    std::function<void(const osvgpu_dynamic_state &)> expect;
    std::vector<std::function<void(Pfn, VkCommandBuffer)>> rejected;
};

static unsigned commands_checked = 0;
static unsigned rejections_checked = 0;

template <typename Pfn>
static void run_case(const Api &api, Device &device, const char *name, const Case<Pfn> &test)
{
    current_command = name;
    const auto command = reinterpret_cast<Pfn>(api.gdpa(device.handle, name));
    if (!command) { std::printf("missing device command %s\n", name); probe_fatal(); }
    const VkCommandBuffer buffer = device.primary;

    // The driver receives the command: first use takes state from the pool.
    begin(device, buffer);
    long total = device.tracker.total;
    test.record(command, buffer);
    CHECK(device.tracker.total == total + 1);
    CHECK(device.tracker.live == device.baseline + 1);
    void *const storage = expect_state_allocation(device.tracker);
    test.record(command, buffer);
    CHECK(device.tracker.total == total + 1);
#ifdef OSVGPU_WDDM_FIXTURE
    const osvgpu_dynamic_state *state = osvgpu_vulkan_fixture_dynamic_state(buffer);
    CHECK(state && state == storage);
    CHECK(state->valid == test.valid_bits);
    test.expect(*state);
#endif
    CHECK(device.vkEndCommandBuffer(buffer) == VK_SUCCESS);
    CHECK(device.tracker.is_live(storage)); // retained until the buffer is reset
#ifdef OSVGPU_WDDM_FIXTURE
    // Outside the recording state the command changes nothing.
    osvgpu_dynamic_state kept = *state;
    for (const auto &bad : test.rejected) bad(command, buffer);
    CHECK(!std::memcmp(&kept, state, sizeof(kept)));
    CHECK(device.tracker.total == total + 1);
#endif
    reset(device, buffer);
    CHECK(!device.tracker.is_live(storage));

    // A failed state allocation is reported by vkEndCommandBuffer.
    begin(device, buffer);
    device.tracker.fail = true;
    test.record(command, buffer);
    device.tracker.fail = false;
    CHECK(device.vkEndCommandBuffer(buffer) == VK_ERROR_OUT_OF_HOST_MEMORY);
    reset(device, buffer);

    // A rejected argument fails the recording. It stores nothing, both as the
    // first command and after valid state.
    for (const auto &bad : test.rejected) {
        begin(device, buffer);
        total = device.tracker.total;
        bad(command, buffer);
        CHECK(device.tracker.total == total);
        const VkResult first = device.vkEndCommandBuffer(buffer);
        CHECK(first != VK_SUCCESS && first != VK_ERROR_OUT_OF_HOST_MEMORY);
        reset(device, buffer);

        begin(device, buffer);
        test.record(command, buffer);
#ifdef OSVGPU_WDDM_FIXTURE
        const osvgpu_dynamic_state before = *osvgpu_vulkan_fixture_dynamic_state(buffer);
#endif
        bad(command, buffer);
#ifdef OSVGPU_WDDM_FIXTURE
        CHECK(!std::memcmp(&before, osvgpu_vulkan_fixture_dynamic_state(buffer),
            sizeof(before)));
#endif
        CHECK(device.vkEndCommandBuffer(buffer) != VK_SUCCESS);
        reset(device, buffer);
        ++rejections_checked;
    }

    // The command buffer records normally afterwards.
    begin(device, buffer);
    test.record(command, buffer);
    CHECK(device.vkEndCommandBuffer(buffer) == VK_SUCCESS);
    reset(device, buffer);
    ++commands_checked;
    std::printf("PASS %s rejected_inputs=%zu\n", name, test.rejected.size());
    current_command = "";
}

static constexpr uint64_t bit(osvgpu_dynamic_bit value) { return uint64_t{1} << value; }
static const float not_a_number = NAN;
static const float infinite = INFINITY;

#define BAD(...) [](auto set, VkCommandBuffer cb) { __VA_ARGS__; }

// ---- Vulkan 1.0 -----------------------------------------------------------

static const VkViewport good_viewports[2] = {
    {1.0f, 2.0f, 64.0f, 32.0f, 0.25f, 0.75f}, {-4.0f, -8.0f, 16.0f, 8.0f, 1.0f, 0.0f}};
static const VkRect2D good_scissors[2] = {{{3, 4}, {50, 60}}, {{0, 0}, {0x7fffffffu, 0}}};

static VkViewport viewport_with(size_t offset, float value)
{
    VkViewport out = good_viewports[0];
    std::memcpy(reinterpret_cast<char *>(&out) + offset, &value, sizeof(value));
    return out;
}

// The production configuration enables no feature, so its accepted inputs stay
// within the feature rules: one viewport and scissor at index 0, line width 1.0
// and no depth bias clamp. The extension fixtures use further indices and values
// to tell the stored fields apart.
#ifdef OSVGPU_DYNAMIC_STATE_FIXTURE
static constexpr uint32_t first_index = 14, index_count = 2;
static constexpr float bias_clamp = 0.5f;
#else
static constexpr uint32_t first_index = 0, index_count = 1;
static constexpr float bias_clamp = 0.0f;
#endif

static void test_core10(const Api &api, Device &device)
{
    Case<PFN_vkCmdSetViewport> viewport{0,
        [](auto set, VkCommandBuffer cb) {
            set(cb, first_index, index_count, good_viewports);
        },
        [](const osvgpu_dynamic_state &s) {
            CHECK(s.viewport_mask == ((1u << index_count) - 1u) << first_index);
            CHECK(!std::memcmp(&s.viewports[first_index], good_viewports,
                index_count * sizeof(good_viewports[0])));
        },
        {BAD(set(cb, 0, 0, good_viewports)), BAD(set(cb, 0, 1, nullptr)),
         BAD(set(cb, 16, 1, good_viewports)), BAD(set(cb, 15, 2, good_viewports)),
         BAD(set(cb, 1, UINT32_MAX, good_viewports)),
         BAD(const VkViewport v = viewport_with(offsetof(VkViewport, x), not_a_number);
             set(cb, 0, 1, &v)),
         BAD(const VkViewport v = viewport_with(offsetof(VkViewport, width), 0.0f);
             set(cb, 0, 1, &v)),
         BAD(const VkViewport v = viewport_with(offsetof(VkViewport, width), infinite);
             set(cb, 0, 1, &v)),
         BAD(const VkViewport v = viewport_with(offsetof(VkViewport, minDepth), -0.5f);
             set(cb, 0, 1, &v)),
         BAD(const VkViewport v = viewport_with(offsetof(VkViewport, maxDepth), 1.5f);
             set(cb, 0, 1, &v))}};
    // Before 1.1, a negative height needs VK_KHR_maintenance1.
    if (expected_api_version < VK_API_VERSION_1_1)
        viewport.rejected.push_back(
            BAD(const VkViewport v = viewport_with(offsetof(VkViewport, height), -32.0f);
                set(cb, 0, 1, &v)));
    run_case<PFN_vkCmdSetViewport>(api, device, "vkCmdSetViewport", viewport);

    run_case<PFN_vkCmdSetScissor>(api, device, "vkCmdSetScissor", {0,
        [](auto set, VkCommandBuffer cb) { set(cb, 0, index_count, good_scissors); },
        [](const osvgpu_dynamic_state &s) {
            CHECK(s.scissor_mask == (1u << index_count) - 1u);
            CHECK(!std::memcmp(s.scissors, good_scissors,
                index_count * sizeof(good_scissors[0])));
        },
        {BAD(set(cb, 0, 0, good_scissors)), BAD(set(cb, 0, 1, nullptr)),
         BAD(set(cb, 15, 2, good_scissors)),
         BAD(const VkRect2D r{{-1, 0}, {1, 1}}; set(cb, 0, 1, &r)),
         BAD(const VkRect2D r{{0, -1}, {1, 1}}; set(cb, 0, 1, &r)),
         BAD(const VkRect2D r{{1, 0}, {0x7fffffffu, 1}}; set(cb, 0, 1, &r)),
         BAD(const VkRect2D r{{0, 1}, {1, 0x7fffffffu}}; set(cb, 0, 1, &r))}});

    run_case<PFN_vkCmdSetLineWidth>(api, device, "vkCmdSetLineWidth",
        {bit(OSVGPU_DYN_LINE_WIDTH),
        [](auto set, VkCommandBuffer cb) { set(cb, 1.0f); },
        [](const osvgpu_dynamic_state &s) { CHECK(s.line_width == 1.0f); },
        {BAD(set(cb, 0.0f)), BAD(set(cb, -1.0f)), BAD(set(cb, not_a_number)),
         BAD(set(cb, infinite))}});

    run_case<PFN_vkCmdSetDepthBias>(api, device, "vkCmdSetDepthBias",
        {bit(OSVGPU_DYN_DEPTH_BIAS),
        [](auto set, VkCommandBuffer cb) { set(cb, 1.25f, bias_clamp, -2.5f); },
        [](const osvgpu_dynamic_state &s) {
            CHECK(s.depth_bias_constant == 1.25f && s.depth_bias_clamp == bias_clamp &&
                s.depth_bias_slope == -2.5f);
        },
        {BAD(set(cb, not_a_number, 0.0f, 0.0f)), BAD(set(cb, 0.0f, infinite, 0.0f)),
         BAD(set(cb, 0.0f, 0.0f, not_a_number))}});

    run_case<PFN_vkCmdSetBlendConstants>(api, device, "vkCmdSetBlendConstants",
        {bit(OSVGPU_DYN_BLEND_CONSTANTS),
        [](auto set, VkCommandBuffer cb) {
            const float values[4] = {0.1f, 0.2f, -3.0f, 4.0f}; set(cb, values);
        },
        [](const osvgpu_dynamic_state &s) {
            CHECK(s.blend_constants[0] == 0.1f && s.blend_constants[1] == 0.2f &&
                s.blend_constants[2] == -3.0f && s.blend_constants[3] == 4.0f);
        },
        {BAD(set(cb, nullptr))}});

    run_case<PFN_vkCmdSetDepthBounds>(api, device, "vkCmdSetDepthBounds",
        {bit(OSVGPU_DYN_DEPTH_BOUNDS),
        [](auto set, VkCommandBuffer cb) { set(cb, 0.125f, 0.875f); },
        [](const osvgpu_dynamic_state &s) {
            CHECK(s.min_depth_bounds == 0.125f && s.max_depth_bounds == 0.875f);
        },
        {BAD(set(cb, -0.1f, 1.0f)), BAD(set(cb, 0.0f, 1.1f)),
         BAD(set(cb, not_a_number, 1.0f)), BAD(set(cb, 0.0f, not_a_number)),
         // In range, but reversed (VUID-vkCmdSetDepthBounds-minDepthBounds-10912).
         BAD(set(cb, 0.875f, 0.125f)), BAD(set(cb, 1.0f, 0.0f)),
         BAD(set(cb, std::nextafterf(0.5f, 1.0f), 0.5f))}});

#define STENCIL_WORD(vk_name, member, faces_member) \
    run_case<PFN_##vk_name>(api, device, #vk_name, {0, \
        [](auto set, VkCommandBuffer cb) { \
            set(cb, VK_STENCIL_FACE_FRONT_AND_BACK, 0x11u); \
            set(cb, VK_STENCIL_FACE_BACK_BIT, 0x22u); \
        }, \
        [](const osvgpu_dynamic_state &s) { \
            CHECK(s.faces_member == VK_STENCIL_FACE_FRONT_AND_BACK); \
            CHECK(s.stencil[0].member == 0x11u && s.stencil[1].member == 0x22u); \
        }, \
        {BAD(set(cb, 0, 1u)), BAD(set(cb, 4, 1u))}})
    STENCIL_WORD(vkCmdSetStencilCompareMask, compare_mask, stencil_compare_mask_faces);
    STENCIL_WORD(vkCmdSetStencilWriteMask, write_mask, stencil_write_mask_faces);
    STENCIL_WORD(vkCmdSetStencilReference, reference, stencil_reference_faces);
#undef STENCIL_WORD
}

static const char *core10_names[] = {"vkCmdSetViewport", "vkCmdSetScissor",
    "vkCmdSetLineWidth", "vkCmdSetDepthBias", "vkCmdSetBlendConstants",
    "vkCmdSetDepthBounds", "vkCmdSetStencilCompareMask", "vkCmdSetStencilWriteMask",
    "vkCmdSetStencilReference"};

// Vulkan 1.3 name and the extension group of its EXT alias (1 or 2).
#define PROMOTED_NAMES(X) \
    X(vkCmdSetCullMode, 1) X(vkCmdSetFrontFace, 1) X(vkCmdSetPrimitiveTopology, 1) \
    X(vkCmdSetViewportWithCount, 1) X(vkCmdSetScissorWithCount, 1) \
    X(vkCmdSetDepthTestEnable, 1) X(vkCmdSetDepthWriteEnable, 1) \
    X(vkCmdSetDepthCompareOp, 1) X(vkCmdSetDepthBoundsTestEnable, 1) \
    X(vkCmdSetStencilTestEnable, 1) X(vkCmdSetStencilOp, 1) \
    X(vkCmdSetRasterizerDiscardEnable, 2) X(vkCmdSetDepthBiasEnable, 2) \
    X(vkCmdSetPrimitiveRestartEnable, 2)

// The commands VK_EXT_extended_dynamic_state3 provides with no further
// extension, then the ones it provides only together with another one.
#define EDS3_BASE_NAMES(X) \
    X(vkCmdSetDepthClampEnableEXT) X(vkCmdSetPolygonModeEXT) \
    X(vkCmdSetRasterizationSamplesEXT) X(vkCmdSetSampleMaskEXT) \
    X(vkCmdSetAlphaToCoverageEnableEXT) X(vkCmdSetAlphaToOneEnableEXT) \
    X(vkCmdSetLogicOpEnableEXT) X(vkCmdSetColorBlendEnableEXT) \
    X(vkCmdSetColorBlendEquationEXT) X(vkCmdSetColorWriteMaskEXT)
#define EDS3_CONDITIONAL_NAMES(X) \
    X(vkCmdSetTessellationDomainOriginEXT) X(vkCmdSetRasterizationStreamEXT) \
    X(vkCmdSetConservativeRasterizationModeEXT) \
    X(vkCmdSetExtraPrimitiveOverestimationSizeEXT) X(vkCmdSetDepthClipEnableEXT) \
    X(vkCmdSetSampleLocationsEnableEXT) X(vkCmdSetColorBlendAdvancedEXT) \
    X(vkCmdSetProvokingVertexModeEXT) X(vkCmdSetLineRasterizationModeEXT) \
    X(vkCmdSetLineStippleEnableEXT) X(vkCmdSetDepthClipNegativeOneToOneEXT)

static const char *const dynamic_extensions[3] = {
    VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME,
    VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME,
    VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME};

struct Extra { const char *name; unsigned group; };
// Group 0: Vulkan 1.3 core; 1 to 3: VK_EXT_extended_dynamic_state{,2,3}. Group 4:
// the base commands of the third, which resolve with group 3 and also alone.
static const Extra extra_names[] = {
#define PAIR(name, group) {#name, 0}, {#name "EXT", group},
    PROMOTED_NAMES(PAIR)
#undef PAIR
    {"vkCmdSetLogicOpEXT", 2},
#define ONE(name) {#name, 4},
    EDS3_BASE_NAMES(ONE)
#undef ONE
#define ONE(name) {#name, 3},
    EDS3_CONDITIONAL_NAMES(ONE)
#undef ONE
};
static_assert(sizeof(extra_names) / sizeof(extra_names[0]) == 50, "14*2 + 1 + 21");

// Lookup groups: bit 0 is the Vulkan 1.3 names, bits 1 to 3 the names of the
// three extensions, bit 4 the base commands of the third alone. The nine 1.0 commands are expected in every case.
static void expect_names(const std::function<bool(const char *)> &resolves,
    const char *kind, unsigned groups)
{
    unsigned missing = 0;
    for (const char *name : core10_names) {
        if (!resolves(name)) {
            std::printf("missing %s command %s\n", kind, name);
            ++missing;
        }
    }
    CHECK(!missing);
    unsigned resolved = 0;
    for (const Extra &extra : extra_names) {
        current_command = extra.name;
        const bool expected = ((groups >> extra.group) & 1u) ||
            (extra.group == 4 && ((groups >> 3) & 1u));
        CHECK(resolves(extra.name) == expected);
        resolved += expected;
    }
    current_command = "";
    std::printf("PASS %s lookup groups=0x%x: 9 core 1.0 commands, %u of 50 others\n",
        kind, groups, resolved);
}

// A loader may hand out an instance-level trampoline for a command the driver
// lacks, so this checks vkGetDeviceProcAddr, which reaches the driver.
static void expect_dispatch(const Api &api, VkDevice device, unsigned groups)
{
    expect_names([&](const char *name) { return api.gdpa(device, name) != nullptr; },
        "device", groups);
}

// The driver's own vkGetInstanceProcAddr, with no loader in between.
static void expect_instance_lookup(PFN_vkGetInstanceProcAddr driver, VkInstance instance,
    unsigned groups)
{
    expect_names([&](const char *name) { return driver(instance, name) != nullptr; },
        "driver instance", groups);
}

// All Vulkan 1.0 state in one command buffer, secondaries, a real submission
// and release by pool destruction.
static void test_command_buffer_lifetime(const Api &api, Device &device)
{
#define PROC(name) const auto name = reinterpret_cast<PFN_##name>( \
        api.gdpa(device.handle, #name)); CHECK(name)
    PROC(vkCmdSetViewport); PROC(vkCmdSetScissor); PROC(vkCmdSetLineWidth);
    PROC(vkCmdSetDepthBias); PROC(vkCmdSetBlendConstants); PROC(vkCmdSetDepthBounds);
    PROC(vkCmdSetStencilCompareMask); PROC(vkCmdSetStencilWriteMask);
    PROC(vkCmdSetStencilReference);
#undef PROC
    const auto record_all = [&](VkCommandBuffer cb) {
        const float constants[4] = {1, 1, 1, 1};
        vkCmdSetViewport(cb, 0, 1, good_viewports);
        vkCmdSetScissor(cb, 0, 1, good_scissors);
        vkCmdSetLineWidth(cb, 1.0f);
        vkCmdSetDepthBias(cb, 0, 0, 0);
        vkCmdSetBlendConstants(cb, constants);
        vkCmdSetDepthBounds(cb, 0, 1);
        vkCmdSetStencilCompareMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, 1);
        vkCmdSetStencilWriteMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, 2);
        vkCmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_AND_BACK, 3);
    };
    long total = device.tracker.total;
    begin(device, device.primary);
    record_all(device.primary);
    CHECK(device.tracker.total == total + 1); // one allocation holds all state
    CHECK(device.vkEndCommandBuffer(device.primary) == VK_SUCCESS);
#ifdef OSVGPU_WDDM_FIXTURE
    const osvgpu_dynamic_state *state = osvgpu_vulkan_fixture_dynamic_state(device.primary);
    CHECK(state->valid == (bit(OSVGPU_DYN_LINE_WIDTH) | bit(OSVGPU_DYN_DEPTH_BIAS) |
        bit(OSVGPU_DYN_BLEND_CONSTANTS) | bit(OSVGPU_DYN_DEPTH_BOUNDS)));
    CHECK(state->viewport_mask == 1 && state->scissor_mask == 1);
    CHECK(state->stencil[0].reference == 3 && state->stencil[1].write_mask == 2);
#else
    // State without a draw does not disturb a submission to the real queue.
    VkQueue queue{};
    device.vkGetDeviceQueue(device.handle, 0, 0, &queue);
    CHECK(queue);
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence{};
    CHECK(device.vkCreateFence(device.handle, &fence_info, nullptr, &fence) == VK_SUCCESS);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &device.primary;
    CHECK(device.vkQueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS);
    CHECK(device.vkWaitForFences(device.handle, 1, &fence, VK_TRUE, 10000000000ull) ==
        VK_SUCCESS);
    device.vkDestroyFence(device.handle, fence, nullptr);
    std::puts("PASS state-only command buffer submitted, fence signalled");
#endif
    reset(device, device.primary);

    // Executing a secondary leaves the primary's dynamic state undefined.
    begin(device, device.secondary);
    vkCmdSetLineWidth(device.secondary, 1.0f);
    CHECK(device.vkEndCommandBuffer(device.secondary) == VK_SUCCESS);
    VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    CHECK(device.vkBeginCommandBuffer(device.primary, &info) == VK_SUCCESS);
    record_all(device.primary);
    device.vkCmdExecuteCommands(device.primary, 1, &device.secondary);
#ifdef OSVGPU_WDDM_FIXTURE
    state = osvgpu_vulkan_fixture_dynamic_state(device.primary);
    const osvgpu_dynamic_state empty{};
    CHECK(state && !std::memcmp(state, &empty, sizeof(empty)));
    CHECK(osvgpu_vulkan_fixture_dynamic_state(device.secondary)->line_width == 1.0f);
#endif
    vkCmdSetLineWidth(device.primary, 1.0f);
#ifdef OSVGPU_WDDM_FIXTURE
    CHECK(state->valid == bit(OSVGPU_DYN_LINE_WIDTH) && !state->viewport_mask);
#endif
    CHECK(device.vkEndCommandBuffer(device.primary) == VK_SUCCESS);
    // Both command buffers still hold state when close_device destroys the pool.
    CHECK(device.tracker.live > device.baseline);
    std::puts("PASS one allocation, vkCmdExecuteCommands and pool release");
}

// Ordered bounds are accepted up to and including equality.
static void test_depth_bounds_order(const Api &api, Device &device)
{
    current_command = "vkCmdSetDepthBounds";
    const auto set = reinterpret_cast<PFN_vkCmdSetDepthBounds>(
        api.gdpa(device.handle, "vkCmdSetDepthBounds"));
    CHECK(set);
    static const float accepted[][2] = {
        {0.0f, 0.0f}, {0.5f, 0.5f}, {1.0f, 1.0f}, {0.0f, 1.0f}};
    for (const auto &bounds : accepted) {
        begin(device, device.primary);
        set(device.primary, bounds[0], bounds[1]);
        CHECK(device.vkEndCommandBuffer(device.primary) == VK_SUCCESS);
#ifdef OSVGPU_WDDM_FIXTURE
        const auto *state = osvgpu_vulkan_fixture_dynamic_state(device.primary);
        CHECK(state->min_depth_bounds == bounds[0] && state->max_depth_bounds == bounds[1]);
#endif
        reset(device, device.primary);
    }
    // A reversed pair leaves the earlier bounds and fails the recording.
    begin(device, device.primary);
    set(device.primary, 0.25f, 0.75f);
    set(device.primary, 0.875f, 0.125f);
#ifdef OSVGPU_WDDM_FIXTURE
    const auto *state = osvgpu_vulkan_fixture_dynamic_state(device.primary);
    CHECK(state->min_depth_bounds == 0.25f && state->max_depth_bounds == 0.75f);
#endif
    CHECK(device.vkEndCommandBuffer(device.primary) != VK_SUCCESS);
    reset(device, device.primary);
    current_command = "";
    std::puts("PASS vkCmdSetDepthBounds accepts min <= max and rejects reversed bounds");
}

// Every way of discarding a recording releases the object-scoped state.
static void test_release_paths(const Api &api, Device &device)
{
    const auto set = reinterpret_cast<PFN_vkCmdSetLineWidth>(
        api.gdpa(device.handle, "vkCmdSetLineWidth"));
    CHECK(set);
    const auto record = [&](VkCommandBuffer cb) {
        set(cb, 1.0f);
        void *const storage = expect_state_allocation(device.tracker);
        CHECK(device.vkEndCommandBuffer(cb) == VK_SUCCESS);
        CHECK(device.tracker.is_live(storage));
        return storage;
    };
    begin(device, device.primary);
    void *storage = record(device.primary);
    CHECK(device.vkResetCommandBuffer(device.primary, 0) == VK_SUCCESS);
    CHECK(!device.tracker.is_live(storage) && device.tracker.live == device.baseline);

    begin(device, device.primary);
    storage = record(device.primary);
    begin(device, device.primary); // implicit reset; begin() checks the count
    CHECK(!device.tracker.is_live(storage));
    CHECK(device.vkEndCommandBuffer(device.primary) == VK_SUCCESS);

    begin(device, device.primary);
    storage = record(device.primary);
    CHECK(device.vkResetCommandPool(device.handle, device.pool, 0) == VK_SUCCESS);
    CHECK(!device.tracker.is_live(storage) && device.tracker.live == device.baseline);

    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = device.pool;
    allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate.commandBufferCount = 1;
    VkCommandBuffer extra{};
    CHECK(device.vkAllocateCommandBuffers(device.handle, &allocate, &extra) == VK_SUCCESS);
    VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    CHECK(device.vkBeginCommandBuffer(extra, &info) == VK_SUCCESS);
    storage = record(extra);
    device.vkFreeCommandBuffers(device.handle, device.pool, 1, &extra);
    CHECK(!device.tracker.is_live(storage) && device.tracker.live == device.baseline);
    std::puts("PASS object-scoped state released by buffer reset, re-begin, pool reset "
        "and buffer free");
}

// VK_KHR_maintenance1 permits a viewport of zero or negative height.
static void test_flipped_viewport(const Api &api, Device &device)
{
    current_command = "vkCmdSetViewport";
    const auto set = reinterpret_cast<PFN_vkCmdSetViewport>(
        api.gdpa(device.handle, "vkCmdSetViewport"));
    CHECK(set);
    begin(device, device.primary);
    const VkViewport flipped = viewport_with(offsetof(VkViewport, height), -32.0f);
    const VkViewport empty = viewport_with(offsetof(VkViewport, height), 0.0f);
    set(device.primary, 0, 1, &flipped);
    set(device.primary, 1, 1, &empty);
    CHECK(device.vkEndCommandBuffer(device.primary) == VK_SUCCESS);
#ifdef OSVGPU_WDDM_FIXTURE
    CHECK(osvgpu_vulkan_fixture_dynamic_state(device.primary)->viewports[0].height == -32.0f);
#endif
    reset(device, device.primary);
    current_command = "";
    std::puts("PASS vkCmdSetViewport accepts negative and zero height");
}

#ifdef OSVGPU_DYNAMIC_STATE_FIXTURE
// ---- Vulkan 1.3 and VK_EXT_extended_dynamic_state{,2} ------------------------

template <typename Pfn>
static void run_promoted(const Api &api, Device &device, const char *core,
    const char *alias, const Case<Pfn> &test)
{
    if (expected_core13) {
        run_case<Pfn>(api, device, core, test);
        CHECK(api.gdpa(device.handle, core) == api.gdpa(device.handle, alias));
    } else {
        CHECK(!api.gdpa(device.handle, core));
    }
    run_case<Pfn>(api, device, alias, test);
}
#define PROMOTED(name) run_promoted<PFN_##name>(api, device, #name, #name "EXT",

#define BOOL_CASE(member, flag) \
    {bit(flag), \
    [](auto set, VkCommandBuffer cb) { set(cb, VK_TRUE); }, \
    [](const osvgpu_dynamic_state &s) { CHECK(s.member == VK_TRUE); }, \
    {BAD(set(cb, 2))}}

#define ENUM_CASE(type, member, flag, value, first_bad) \
    {bit(flag), \
    [](auto set, VkCommandBuffer cb) { set(cb, value); }, \
    [](const osvgpu_dynamic_state &s) { CHECK(s.member == value); }, \
    {BAD(set(cb, static_cast<type>(first_bad))), BAD(set(cb, static_cast<type>(-1)))}}

static void test_promoted(const Api &api, Device &device)
{
    PROMOTED(vkCmdSetCullMode) {bit(OSVGPU_DYN_CULL_MODE),
        [](auto set, VkCommandBuffer cb) { set(cb, VK_CULL_MODE_FRONT_AND_BACK); },
        [](const osvgpu_dynamic_state &s) {
            CHECK(s.cull_mode == VK_CULL_MODE_FRONT_AND_BACK);
        },
        {BAD(set(cb, 4))}});
    PROMOTED(vkCmdSetFrontFace) ENUM_CASE(VkFrontFace, front_face,
        OSVGPU_DYN_FRONT_FACE, VK_FRONT_FACE_CLOCKWISE, 2));
    PROMOTED(vkCmdSetPrimitiveTopology) ENUM_CASE(VkPrimitiveTopology,
        primitive_topology, OSVGPU_DYN_PRIMITIVE_TOPOLOGY,
        VK_PRIMITIVE_TOPOLOGY_PATCH_LIST, 11));
    PROMOTED(vkCmdSetViewportWithCount) {bit(OSVGPU_DYN_VIEWPORT_COUNT),
        [](auto set, VkCommandBuffer cb) { set(cb, 2, good_viewports); },
        [](const osvgpu_dynamic_state &s) {
            CHECK(s.viewport_count == 2 && s.viewport_mask == 3);
            CHECK(!std::memcmp(s.viewports, good_viewports, sizeof(good_viewports)));
        },
        {BAD(set(cb, 0, good_viewports)), BAD(set(cb, 17, good_viewports)),
         BAD(set(cb, 1, nullptr)),
         BAD(const VkViewport v = viewport_with(offsetof(VkViewport, width), -1.0f);
             set(cb, 1, &v))}});
    PROMOTED(vkCmdSetScissorWithCount) {bit(OSVGPU_DYN_SCISSOR_COUNT),
        [](auto set, VkCommandBuffer cb) { set(cb, 2, good_scissors); },
        [](const osvgpu_dynamic_state &s) {
            CHECK(s.scissor_count == 2 && s.scissor_mask == 3);
            CHECK(!std::memcmp(s.scissors, good_scissors, sizeof(good_scissors)));
        },
        {BAD(set(cb, 0, good_scissors)), BAD(set(cb, 17, good_scissors)),
         BAD(set(cb, 1, nullptr))}});
    PROMOTED(vkCmdSetDepthTestEnable)
        BOOL_CASE(depth_test_enable, OSVGPU_DYN_DEPTH_TEST_ENABLE));
    PROMOTED(vkCmdSetDepthWriteEnable)
        BOOL_CASE(depth_write_enable, OSVGPU_DYN_DEPTH_WRITE_ENABLE));
    PROMOTED(vkCmdSetDepthCompareOp) ENUM_CASE(VkCompareOp, depth_compare_op,
        OSVGPU_DYN_DEPTH_COMPARE_OP, VK_COMPARE_OP_GREATER_OR_EQUAL, 8));
    PROMOTED(vkCmdSetDepthBoundsTestEnable)
        BOOL_CASE(depth_bounds_test_enable, OSVGPU_DYN_DEPTH_BOUNDS_TEST_ENABLE));
    PROMOTED(vkCmdSetStencilTestEnable)
        BOOL_CASE(stencil_test_enable, OSVGPU_DYN_STENCIL_TEST_ENABLE));
    PROMOTED(vkCmdSetStencilOp) {0,
        [](auto set, VkCommandBuffer cb) {
            set(cb, VK_STENCIL_FACE_FRONT_AND_BACK, VK_STENCIL_OP_ZERO,
                VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_INVERT, VK_COMPARE_OP_LESS);
            set(cb, VK_STENCIL_FACE_BACK_BIT, VK_STENCIL_OP_DECREMENT_AND_WRAP,
                VK_STENCIL_OP_KEEP, VK_STENCIL_OP_ZERO, VK_COMPARE_OP_ALWAYS);
        },
        [](const osvgpu_dynamic_state &s) {
            CHECK(s.stencil_op_faces == VK_STENCIL_FACE_FRONT_AND_BACK);
            CHECK(s.stencil[0].fail_op == VK_STENCIL_OP_ZERO &&
                s.stencil[0].pass_op == VK_STENCIL_OP_REPLACE &&
                s.stencil[0].depth_fail_op == VK_STENCIL_OP_INVERT &&
                s.stencil[0].compare_op == VK_COMPARE_OP_LESS);
            CHECK(s.stencil[1].fail_op == VK_STENCIL_OP_DECREMENT_AND_WRAP &&
                s.stencil[1].pass_op == VK_STENCIL_OP_KEEP &&
                s.stencil[1].depth_fail_op == VK_STENCIL_OP_ZERO &&
                s.stencil[1].compare_op == VK_COMPARE_OP_ALWAYS);
            CHECK(!s.stencil_compare_mask_faces && !s.stencil_reference_faces);
        },
#define STENCIL_BAD(face, a, b, c, d) BAD(set(cb, face, static_cast<VkStencilOp>(a), \
    static_cast<VkStencilOp>(b), static_cast<VkStencilOp>(c), static_cast<VkCompareOp>(d)))
        {STENCIL_BAD(0, 0, 0, 0, 0), STENCIL_BAD(4, 0, 0, 0, 0),
         STENCIL_BAD(1, 8, 0, 0, 0), STENCIL_BAD(1, 0, 8, 0, 0),
         STENCIL_BAD(1, 0, 0, 8, 0), STENCIL_BAD(1, 0, 0, 0, 8)}});
#undef STENCIL_BAD
    PROMOTED(vkCmdSetRasterizerDiscardEnable)
        BOOL_CASE(rasterizer_discard_enable, OSVGPU_DYN_RASTERIZER_DISCARD_ENABLE));
    PROMOTED(vkCmdSetDepthBiasEnable)
        BOOL_CASE(depth_bias_enable, OSVGPU_DYN_DEPTH_BIAS_ENABLE));
    PROMOTED(vkCmdSetPrimitiveRestartEnable)
        BOOL_CASE(primitive_restart_enable, OSVGPU_DYN_PRIMITIVE_RESTART_ENABLE));
    run_case<PFN_vkCmdSetLogicOpEXT>(api, device, "vkCmdSetLogicOpEXT",
        ENUM_CASE(VkLogicOp, logic_op, OSVGPU_DYN_LOGIC_OP, VK_LOGIC_OP_XOR, 16));
}

// ---- VK_EXT_extended_dynamic_state3 ------------------------------------------

#define RUN(name, ...) run_case<PFN_##name>(api, device, #name, __VA_ARGS__)

static const VkColorBlendEquationEXT good_equations[2] = {
    {VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_OP_ADD,
     VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_MAX},
    {VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA, VK_BLEND_FACTOR_DST_COLOR,
     VK_BLEND_OP_REVERSE_SUBTRACT, VK_BLEND_FACTOR_SRC1_COLOR,
     VK_BLEND_FACTOR_CONSTANT_ALPHA, VK_BLEND_OP_MIN}};
static const VkColorBlendAdvancedEXT good_advanced[2] = {
    {VK_BLEND_OP_MULTIPLY_EXT, VK_TRUE, VK_FALSE, VK_BLEND_OVERLAP_CONJOINT_EXT, VK_TRUE},
    {VK_BLEND_OP_BLUE_EXT, VK_FALSE, VK_TRUE, VK_BLEND_OVERLAP_DISJOINT_EXT, VK_FALSE}};

static VkColorBlendEquationEXT equation_with(size_t offset, int value)
{
    VkColorBlendEquationEXT out = good_equations[0];
    std::memcpy(reinterpret_cast<char *>(&out) + offset, &value, sizeof(value));
    return out;
}

static VkColorBlendAdvancedEXT advanced_with(size_t offset, int value)
{
    VkColorBlendAdvancedEXT out = good_advanced[0];
    std::memcpy(reinterpret_cast<char *>(&out) + offset, &value, sizeof(value));
    return out;
}

#define EQUATION_BAD(field, value) BAD(const VkColorBlendEquationEXT e = \
    equation_with(offsetof(VkColorBlendEquationEXT, field), value); set(cb, 0, 1, &e))
#define ADVANCED_BAD(field, value) BAD(const VkColorBlendAdvancedEXT e = \
    advanced_with(offsetof(VkColorBlendAdvancedEXT, field), value); set(cb, 0, 1, &e))

static void test_extended3(const Api &api, Device &device)
{
    RUN(vkCmdSetDepthClampEnableEXT,
        BOOL_CASE(depth_clamp_enable, OSVGPU_DYN_DEPTH_CLAMP_ENABLE));
    RUN(vkCmdSetPolygonModeEXT, ENUM_CASE(VkPolygonMode, polygon_mode,
        OSVGPU_DYN_POLYGON_MODE, VK_POLYGON_MODE_LINE, 3));
    RUN(vkCmdSetRasterizationSamplesEXT, {bit(OSVGPU_DYN_RASTERIZATION_SAMPLES),
        [](auto set, VkCommandBuffer cb) { set(cb, VK_SAMPLE_COUNT_8_BIT); },
        [](const osvgpu_dynamic_state &s) {
            CHECK(s.rasterization_samples == VK_SAMPLE_COUNT_8_BIT);
        },
        {BAD(set(cb, static_cast<VkSampleCountFlagBits>(0))),
         BAD(set(cb, static_cast<VkSampleCountFlagBits>(3))),
         BAD(set(cb, static_cast<VkSampleCountFlagBits>(128)))}});
    RUN(vkCmdSetSampleMaskEXT, {bit(OSVGPU_DYN_SAMPLE_MASK),
        [](auto set, VkCommandBuffer cb) {
            const VkSampleMask mask[2] = {0xdeadbeefu, 0x01234567u};
            set(cb, VK_SAMPLE_COUNT_64_BIT, mask);
        },
        [](const osvgpu_dynamic_state &s) {
            CHECK(s.sample_mask_samples == VK_SAMPLE_COUNT_64_BIT &&
                s.sample_mask[0] == 0xdeadbeefu && s.sample_mask[1] == 0x01234567u);
        },
        {BAD(set(cb, VK_SAMPLE_COUNT_1_BIT, nullptr)),
         BAD(const VkSampleMask m = 1; set(cb, static_cast<VkSampleCountFlagBits>(5), &m))}});
    RUN(vkCmdSetAlphaToCoverageEnableEXT,
        BOOL_CASE(alpha_to_coverage_enable, OSVGPU_DYN_ALPHA_TO_COVERAGE_ENABLE));
    RUN(vkCmdSetAlphaToOneEnableEXT,
        BOOL_CASE(alpha_to_one_enable, OSVGPU_DYN_ALPHA_TO_ONE_ENABLE));
    RUN(vkCmdSetLogicOpEnableEXT,
        BOOL_CASE(logic_op_enable, OSVGPU_DYN_LOGIC_OP_ENABLE));
    RUN(vkCmdSetColorBlendEnableEXT, {0,
        [](auto set, VkCommandBuffer cb) {
            const VkBool32 on[2] = {VK_TRUE, VK_FALSE}; set(cb, 6, 2, on);
        },
        [](const osvgpu_dynamic_state &s) {
            CHECK(s.color_blend_enable_mask == 0xc0u &&
                s.color_blend_enables[6] == VK_TRUE && s.color_blend_enables[7] == VK_FALSE);
        },
        {BAD(const VkBool32 v[2] = {1, 1}; set(cb, 7, 2, v)),
         BAD(const VkBool32 v = 1; set(cb, 8, 1, &v)),
         BAD(const VkBool32 v = 1; set(cb, 0, 0, &v)), BAD(set(cb, 0, 1, nullptr)),
         BAD(const VkBool32 v[2] = {1, 2}; set(cb, 0, 2, v))}});
    RUN(vkCmdSetColorBlendEquationEXT, {0,
        [](auto set, VkCommandBuffer cb) { set(cb, 1, 2, good_equations); },
        [](const osvgpu_dynamic_state &s) {
            CHECK(s.color_blend_equation_mask == 6u && !s.color_blend_advanced_mask);
            CHECK(!std::memcmp(&s.color_blend_equations[1], good_equations,
                sizeof(good_equations)));
        },
        {BAD(set(cb, 7, 2, good_equations)), BAD(set(cb, 0, 0, good_equations)),
         BAD(set(cb, 0, 1, nullptr)), EQUATION_BAD(srcColorBlendFactor, 19),
         EQUATION_BAD(dstColorBlendFactor, 19), EQUATION_BAD(colorBlendOp, 5),
         EQUATION_BAD(srcAlphaBlendFactor, 19), EQUATION_BAD(dstAlphaBlendFactor, 19),
         EQUATION_BAD(alphaBlendOp, 5)}});
    RUN(vkCmdSetColorWriteMaskEXT, {0,
        [](auto set, VkCommandBuffer cb) {
            const VkColorComponentFlags masks[2] = {0x5, 0xf}; set(cb, 0, 2, masks);
        },
        [](const osvgpu_dynamic_state &s) {
            CHECK(s.color_write_mask_mask == 3u && s.color_write_masks[0] == 0x5 &&
                s.color_write_masks[1] == 0xf);
        },
        {BAD(const VkColorComponentFlags v = 0x10; set(cb, 0, 1, &v)),
         BAD(const VkColorComponentFlags v[2] = {1, 1}; set(cb, 7, 2, v)),
         BAD(set(cb, 0, 1, nullptr))}});
    RUN(vkCmdSetTessellationDomainOriginEXT, ENUM_CASE(VkTessellationDomainOrigin,
        tessellation_domain_origin, OSVGPU_DYN_TESSELLATION_DOMAIN_ORIGIN,
        VK_TESSELLATION_DOMAIN_ORIGIN_LOWER_LEFT, 2));
    RUN(vkCmdSetRasterizationStreamEXT, {bit(OSVGPU_DYN_RASTERIZATION_STREAM),
        [](auto set, VkCommandBuffer cb) { set(cb, 3); },
        [](const osvgpu_dynamic_state &s) { CHECK(s.rasterization_stream == 3); },
        {BAD(set(cb, 4))}});
    RUN(vkCmdSetConservativeRasterizationModeEXT,
        ENUM_CASE(VkConservativeRasterizationModeEXT, conservative_rasterization_mode,
            OSVGPU_DYN_CONSERVATIVE_RASTERIZATION_MODE,
            VK_CONSERVATIVE_RASTERIZATION_MODE_UNDERESTIMATE_EXT, 3));
    RUN(vkCmdSetExtraPrimitiveOverestimationSizeEXT,
        {bit(OSVGPU_DYN_EXTRA_PRIMITIVE_OVERESTIMATION_SIZE),
        [](auto set, VkCommandBuffer cb) { set(cb, 0.5f); },
        [](const osvgpu_dynamic_state &s) {
            CHECK(s.extra_primitive_overestimation_size == 0.5f);
        },
        {BAD(set(cb, -0.5f)), BAD(set(cb, not_a_number)), BAD(set(cb, infinite))}});
    RUN(vkCmdSetDepthClipEnableEXT,
        BOOL_CASE(depth_clip_enable, OSVGPU_DYN_DEPTH_CLIP_ENABLE));
    RUN(vkCmdSetSampleLocationsEnableEXT,
        BOOL_CASE(sample_locations_enable, OSVGPU_DYN_SAMPLE_LOCATIONS_ENABLE));
    RUN(vkCmdSetColorBlendAdvancedEXT, {0,
        [](auto set, VkCommandBuffer cb) { set(cb, 2, 2, good_advanced); },
        [](const osvgpu_dynamic_state &s) {
            CHECK(s.color_blend_advanced_mask == 0xcu && !s.color_blend_equation_mask);
            CHECK(!std::memcmp(&s.color_blend_advanced[2], good_advanced,
                sizeof(good_advanced)));
        },
        {BAD(set(cb, 7, 2, good_advanced)), BAD(set(cb, 0, 0, good_advanced)),
         BAD(set(cb, 0, 1, nullptr)), ADVANCED_BAD(advancedBlendOp, 5),
         ADVANCED_BAD(advancedBlendOp, VK_BLEND_OP_BLUE_EXT + 1),
         ADVANCED_BAD(srcPremultiplied, 2), ADVANCED_BAD(dstPremultiplied, 2),
         ADVANCED_BAD(blendOverlap, 3), ADVANCED_BAD(clampResults, 2)}});
    RUN(vkCmdSetProvokingVertexModeEXT, ENUM_CASE(VkProvokingVertexModeEXT,
        provoking_vertex_mode, OSVGPU_DYN_PROVOKING_VERTEX_MODE,
        VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT, 2));
    RUN(vkCmdSetLineRasterizationModeEXT, ENUM_CASE(VkLineRasterizationModeEXT,
        line_rasterization_mode, OSVGPU_DYN_LINE_RASTERIZATION_MODE,
        VK_LINE_RASTERIZATION_MODE_RECTANGULAR_SMOOTH_EXT, 4));
    RUN(vkCmdSetLineStippleEnableEXT,
        BOOL_CASE(line_stipple_enable, OSVGPU_DYN_LINE_STIPPLE_ENABLE));
    RUN(vkCmdSetDepthClipNegativeOneToOneEXT,
        BOOL_CASE(depth_clip_negative_one_to_one,
            OSVGPU_DYN_DEPTH_CLIP_NEGATIVE_ONE_TO_ONE));
}

// The last call wins: every boolean setter also stores VK_FALSE over VK_TRUE.
static void test_boolean_overwrite(const Api &api, Device &device)
{
    static const struct { const char *name; VkBool32 osvgpu_dynamic_state::*member; } commands[] = {
#define FLAG(name, member) {#name, &osvgpu_dynamic_state::member},
        FLAG(vkCmdSetDepthTestEnableEXT, depth_test_enable)
        FLAG(vkCmdSetDepthWriteEnableEXT, depth_write_enable)
        FLAG(vkCmdSetDepthBoundsTestEnableEXT, depth_bounds_test_enable)
        FLAG(vkCmdSetStencilTestEnableEXT, stencil_test_enable)
        FLAG(vkCmdSetRasterizerDiscardEnableEXT, rasterizer_discard_enable)
        FLAG(vkCmdSetDepthBiasEnableEXT, depth_bias_enable)
        FLAG(vkCmdSetPrimitiveRestartEnableEXT, primitive_restart_enable)
        FLAG(vkCmdSetDepthClampEnableEXT, depth_clamp_enable)
        FLAG(vkCmdSetAlphaToCoverageEnableEXT, alpha_to_coverage_enable)
        FLAG(vkCmdSetAlphaToOneEnableEXT, alpha_to_one_enable)
        FLAG(vkCmdSetLogicOpEnableEXT, logic_op_enable)
        FLAG(vkCmdSetDepthClipEnableEXT, depth_clip_enable)
        FLAG(vkCmdSetSampleLocationsEnableEXT, sample_locations_enable)
        FLAG(vkCmdSetLineStippleEnableEXT, line_stipple_enable)
        FLAG(vkCmdSetDepthClipNegativeOneToOneEXT, depth_clip_negative_one_to_one)
#undef FLAG
    };
    for (const auto &command : commands) {
        current_command = command.name;
        const auto set = reinterpret_cast<void (VKAPI_PTR *)(VkCommandBuffer, VkBool32)>(
            api.gdpa(device.handle, command.name));
        CHECK(set);
        begin(device, device.primary);
        set(device.primary, VK_TRUE);
        const osvgpu_dynamic_state &s = *osvgpu_vulkan_fixture_dynamic_state(device.primary);
        CHECK(s.*command.member == VK_TRUE);
        set(device.primary, VK_FALSE);
        CHECK(s.*command.member == VK_FALSE);
        // No other boolean state moved with it.
        for (const auto &other : commands) CHECK(s.*other.member == VK_FALSE);
        set(device.primary, VK_TRUE);
        for (const auto &other : commands)
            CHECK(s.*other.member ==
                static_cast<VkBool32>(other.member == command.member));
        CHECK(device.vkEndCommandBuffer(device.primary) == VK_SUCCESS);
        reset(device, device.primary);
    }
    current_command = "";
    std::puts("PASS 15 boolean setters store both values in their own field");
}

// Interactions between commands that write the same state.
static void test_overrides(const Api &api, Device &device)
{
#define PROC(name) const auto name = reinterpret_cast<PFN_##name>( \
        api.gdpa(device.handle, #name)); CHECK(name)
    PROC(vkCmdSetViewport); PROC(vkCmdSetViewportWithCountEXT);
    PROC(vkCmdSetColorBlendEquationEXT); PROC(vkCmdSetColorBlendAdvancedEXT);
    PROC(vkCmdSetSampleMaskEXT); PROC(vkCmdSetCullModeEXT);
#undef PROC
    begin(device, device.primary);
    const VkCommandBuffer cb = device.primary;
    vkCmdSetViewportWithCountEXT(cb, 2, good_viewports);
    vkCmdSetViewport(cb, 2, 1, good_viewports);
    vkCmdSetColorBlendEquationEXT(cb, 0, 2, good_equations);
    vkCmdSetColorBlendAdvancedEXT(cb, 1, 2, good_advanced);
    const osvgpu_dynamic_state &s = *osvgpu_vulkan_fixture_dynamic_state(cb);
    CHECK(s.viewport_count == 2 && s.viewport_mask == 7);
    CHECK(s.color_blend_equation_mask == 1 && s.color_blend_advanced_mask == 6);
    vkCmdSetColorBlendEquationEXT(cb, 2, 1, good_equations);
    CHECK(s.color_blend_equation_mask == 5 && s.color_blend_advanced_mask == 2);
    // With up to 32 samples only the first mask word is read.
    const VkSampleMask one_word = 0xabcdu;
    vkCmdSetSampleMaskEXT(cb, VK_SAMPLE_COUNT_32_BIT, &one_word);
    CHECK(s.sample_mask[0] == 0xabcdu && s.sample_mask[1] == 0);
    vkCmdSetCullModeEXT(cb, VK_CULL_MODE_BACK_BIT);
    vkCmdSetCullModeEXT(cb, VK_CULL_MODE_NONE);
    CHECK(s.cull_mode == VK_CULL_MODE_NONE && s.is_set(OSVGPU_DYN_CULL_MODE));
    CHECK(device.vkEndCommandBuffer(cb) == VK_SUCCESS);
    reset(device, cb);
    std::puts("PASS state overrides between viewport, blend, sample mask and cull commands");
}

#endif

static std::vector<VkExtensionProperties> device_extensions(const Api &api)
{
    const auto enumerate = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
        api.gipa(api.instance, "vkEnumerateDeviceExtensionProperties"));
    CHECK(enumerate);
    uint32_t count = 0;
    CHECK(enumerate(api.physical, nullptr, &count, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> properties(count);
    CHECK(enumerate(api.physical, nullptr, &count, properties.data()) == VK_SUCCESS);
    return properties;
}

// Number of the three extended dynamic state extensions the device advertises.
static unsigned advertised_dynamic_extensions(const Api &api)
{
    unsigned found = 0;
    for (const auto &property : device_extensions(api))
        found += !std::strncmp(property.extensionName, "VK_EXT_extended_dynamic_state", 29);
    return found;
}

#ifndef OSVGPU_DYNAMIC_STATE_FIXTURE
// The production configuration. What it advertises depends on the miniport:
// nothing, VK_EXT_extended_dynamic_state with the raster state profile, or all
// three with the output state profile. An
// unadvertised extension is refused. An advertised one unlocks its own names,
// and no other extension it advertises unlocks any of the 50.
static void test_production_extensions(const Api &api)
{
    const std::vector<VkExtensionProperties> properties = device_extensions(api);
    const auto create_device = reinterpret_cast<PFN_vkCreateDevice>(
        api.gipa(api.instance, "vkCreateDevice"));
    CHECK(create_device);
    unsigned listed_count = 0;
    for (unsigned i = 0; i < 3; ++i) {
        const char *extension = dynamic_extensions[i];
        bool listed = false;
        for (const auto &property : properties)
            listed |= !std::strcmp(property.extensionName, extension);
        if (listed) {
            ++listed_count;
            Device device;
            open_device(api, device, {extension});
            expect_dispatch(api, device.handle, i == 2 ? 1u << 4 : 2u << i);
            close_device(device);
            std::printf("PASS advertised %s unlocks its own names\n", extension);
            continue;
        }
        const float priority = 1.0f;
        VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        queue.queueCount = 1;
        queue.pQueuePriorities = &priority;
        VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        info.queueCreateInfoCount = 1;
        info.pQueueCreateInfos = &queue;
        info.enabledExtensionCount = 1;
        info.ppEnabledExtensionNames = &extension;
        VkDevice device = VK_NULL_HANDLE;
        CHECK(create_device(api.physical, &info, nullptr, &device) ==
            VK_ERROR_EXTENSION_NOT_PRESENT);
        std::printf("PASS device creation refuses %s\n", extension);
    }
    CHECK(advertised_dynamic_extensions(api) == listed_count);
    std::vector<const char *> names;
    for (const auto &property : properties) {
        std::printf("advertised device extension %s\n", property.extensionName);
        if (std::strncmp(property.extensionName, "VK_EXT_extended_dynamic_state", 29))
            names.push_back(property.extensionName);
    }
    Device device;
    open_device(api, device, names);
    expect_dispatch(api, device.handle, 0u);
    close_device(device);
    std::printf("PASS %zu other advertised extensions enabled, no further name resolves\n",
        names.size());
}
#endif

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef OSVGPU_WDDM_FIXTURE
    if (argc > 1 && !std::strcmp(argv[argc - 1], "--attachment-work")) {
        attachment_work = true;
        --argc;
    }
    std::printf("profile=%s\n", attachment_work ? "attachment-work" : "release-357");
#else
    vulkan_probe::Arguments args;
    if (!vulkan_probe::parse(argc, argv, {1, {}, false, true, true}, args))
        return vulkan_probe::finish("arguments", 2);
    attachment_work = args.attachment_work;
#endif
    Api api;
    std::vector<const char *> instance_extensions;
    VkInstanceCreateInfo instance_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instance_extensions.push_back(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
    // The test also enables every advertised device extension; VK_EXT_debug_marker
    // depends on this instance extension.
    instance_extensions.push_back(VK_EXT_DEBUG_REPORT_EXTENSION_NAME);
    PFN_vkGetInstanceProcAddr driver_gipa = nullptr; // the ICD's own lookup
#ifdef OSVGPU_WDDM_FIXTURE
    (void)argv;
    CHECK(argc == 1);
    api.gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(vk_icdGetInstanceProcAddr);
    driver_gipa = api.gipa;
#ifdef OSVGPU_DYNAMIC_STATE_FIXTURE
    std::puts("mode=offline-fixture extensions=extended-dynamic-state-1,2,3");
#else
    std::puts("mode=offline-fixture extensions=as-shipped");
#endif
#else
    const HMODULE loader = LoadLibraryA(args.positional[0]);
    if (!loader) return vulkan_probe::finish("vulkan setup", 2);
    {
        const FARPROC raw = GetProcAddress(loader, "vkGetInstanceProcAddr");
        std::memcpy(&api.gipa, &raw, sizeof(raw));
    }
    VkDirectDriverLoadingInfoLUNARG driver{
        VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    VkDirectDriverLoadingListLUNARG list{
        VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
    char path[MAX_PATH]{};
    if (args.count == 2) {
        const HMODULE icd = LoadLibraryA(args.positional[1]);
        if (!icd) return vulkan_probe::finish("vulkan setup", 2);
        const FARPROC raw = GetProcAddress(icd, "vk_icdGetInstanceProcAddr");
        if (!raw) return vulkan_probe::finish("vulkan setup", 2);
        std::memcpy(&driver.pfnGetInstanceProcAddr, &raw, sizeof(raw));
        std::memcpy(&driver_gipa, &raw, sizeof(raw));
        list.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
        list.driverCount = 1;
        list.pDrivers = &driver;
        instance_extensions.push_back(VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME);
        instance_info.pNext = &list;
        GetModuleFileNameA(icd, path, sizeof(path));
    }
#endif
#ifdef OSVGPU_WDDM_FIXTURE
    CHECK(api.gipa);
#else
    if (!api.gipa) return vulkan_probe::finish("vulkan setup", 2);
    std::printf("profile=%s\n", attachment_work ? "attachment-work" : "release-357");
    if (args.count == 2)
        std::printf("mode=loader-direct icd=%s\n", path);
    else
        std::puts("mode=loader-discovery");
#endif
    instance_info.enabledExtensionCount = static_cast<uint32_t>(instance_extensions.size());
    instance_info.ppEnabledExtensionNames = instance_extensions.data();
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_0;
    instance_info.pApplicationInfo = &app;
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(
        api.gipa(nullptr, "vkCreateInstance"));
    CHECK(create && create(&instance_info, nullptr, &api.instance) == VK_SUCCESS);
#ifdef OSVGPU_WDDM_FIXTURE
    const osvgpu_vulkan_discovery_backend backend{nullptr, fixture::adapter_at,
        fixture::probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(api.instance, &backend);
#endif
    const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        api.gipa(api.instance, "vkEnumeratePhysicalDevices"));
    uint32_t count = 1;
    CHECK(enumerate && enumerate(api.instance, &count, &api.physical) == VK_SUCCESS);
    CHECK(count == 1 && api.physical);
    api.gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        api.gipa(api.instance, "vkGetDeviceProcAddr"));
    CHECK(api.gdpa);
    {
        const auto get = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
            api.gipa(api.instance, "vkGetPhysicalDeviceProperties"));
        CHECK(get);
        VkPhysicalDeviceProperties properties{};
        get(api.physical, &properties);
        std::printf("device=\"%s\" vendor=0x%04x device_id=0x%04x api=%u.%u\n",
            properties.deviceName, properties.vendorID, properties.deviceID,
            VK_API_VERSION_MAJOR(properties.apiVersion),
            VK_API_VERSION_MINOR(properties.apiVersion));
        // The lookup expectations below follow the version the device reports.
        CHECK(properties.apiVersion == expected_api_version);
    }
    const unsigned core13_group = expected_core13 ? 1u : 0u;

    {
        Device device;
        open_device(api, device, {});
        expect_dispatch(api, device.handle, core13_group);
        test_core10(api, device);
        test_depth_bounds_order(api, device);
        test_release_paths(api, device);
        test_command_buffer_lifetime(api, device);
        close_device(device);
    }
    {
        Device device;
        std::vector<const char *> extensions; // a 1.1 device needs none
        if (expected_api_version < VK_API_VERSION_1_1)
            extensions.push_back(VK_KHR_MAINTENANCE1_EXTENSION_NAME);
        open_device(api, device, extensions);
        test_flipped_viewport(api, device);
        close_device(device);
    }
#ifdef OSVGPU_DYNAMIC_STATE_FIXTURE
    CHECK(advertised_dynamic_extensions(api) == 3);
    expect_instance_lookup(driver_gipa, api.instance, core13_group | 0xeu);
    // Every combination of the three extensions, from none to all.
    for (unsigned subset = 0; subset < 8; ++subset) {
        std::vector<const char *> enabled;
        for (unsigned i = 0; i < 3; ++i)
            if (subset & (1u << i)) enabled.push_back(dynamic_extensions[i]);
        Device device;
        open_device(api, device, enabled);
        expect_dispatch(api, device.handle, core13_group | (subset << 1));
        close_device(device);
    }
    {
        Device device;
        open_device(api, device, {dynamic_extensions[0], dynamic_extensions[1],
            dynamic_extensions[2]});
        test_promoted(api, device);
        test_extended3(api, device);
        test_boolean_overwrite(api, device);
        test_overrides(api, device);
        close_device(device);
    }
    CHECK(commands_checked == (expected_core13 ? 59u : 45u));
#else
    if (driver_gipa) {
#ifdef OSVGPU_WDDM_FIXTURE
        // This instance enables the dependency of the three extensions.
        expect_instance_lookup(driver_gipa, api.instance, attachment_work ? 1u << 4 : 0u);
#else
        // A second instance, created on the ICD itself, without the dependency
        // of the extensions: none of their names resolves in either profile.
        VkInstanceCreateInfo plain{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        const auto create_direct = reinterpret_cast<PFN_vkCreateInstance>(
            driver_gipa(nullptr, "vkCreateInstance"));
        VkInstance direct = VK_NULL_HANDLE;
        CHECK(create_direct && create_direct(&plain, nullptr, &direct) == VK_SUCCESS);
        expect_instance_lookup(driver_gipa, direct, 0);
        reinterpret_cast<PFN_vkDestroyInstance>(driver_gipa(direct, "vkDestroyInstance"))(
            direct, nullptr);
        // And one that enables it.
        const char *dependency = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
        plain.enabledExtensionCount = 1;
        plain.ppEnabledExtensionNames = &dependency;
        CHECK(create_direct(&plain, nullptr, &direct) == VK_SUCCESS);
        expect_instance_lookup(driver_gipa, direct, attachment_work ? 1u << 4 : 0u);
        reinterpret_cast<PFN_vkDestroyInstance>(driver_gipa(direct, "vkDestroyInstance"))(
            direct, nullptr);
#endif
    }
    test_production_extensions(api);
    CHECK(commands_checked == 9);
#endif
    reinterpret_cast<PFN_vkDestroyInstance>(api.gipa(api.instance, "vkDestroyInstance"))(
        api.instance, nullptr);
    std::printf("commands=%u rejected_inputs=%u\n", commands_checked, rejections_checked);
    std::puts("RESULT PASS");
#ifdef OSVGPU_WDDM_FIXTURE
    return 0;
#else
    return vulkan_probe::finish("vulkan checks", 0);
#endif
}
