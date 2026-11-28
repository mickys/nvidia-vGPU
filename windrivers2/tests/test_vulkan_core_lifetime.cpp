// SPDX-License-Identifier: MIT
//
// Command pool lifetimes and idle waits, with the ICD linked against
// controlled WDDM callbacks. Needs no adapter. It covers what a real adapter
// cannot show yet: queue work that stays pending after vkQueueSubmit returns
// (the fixture's timeline semaphores), debug-utils object naming (a
// fixture-only instance extension), and the driver's view of command buffer
// state after a cross-pool invalidation.
//
//   test_vulkan_core_lifetime.exe
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#define VK_USE_PLATFORM_WIN32_KHR
#define VK_NO_PROTOTYPES
#define WIN32_NO_STATUS
#include <windows.h>
#include <dxgi1_2.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
#include "../src/um/osvgpu_vulkan_wddm.hpp"
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>

#include "vulkan_pool_lifetime.hpp"

#include <cstdio>
#include <cstring>

extern "C" PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance, const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(VkInstance,
    const osvgpu_vulkan_discovery_backend *);
extern "C" void osvgpu_vulkan_fixture_hold_command_registry(VkDevice, bool);
extern "C" uint32_t osvgpu_vulkan_fixture_command_state(VkCommandBuffer);
extern "C" VkResult WINAPI osvgpu_vulkan_fixture_set_debug_utils_object_name(
    VkDevice, const VkDebugUtilsObjectNameInfoEXT *);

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
static NTSTATUS APIENTRY create_allocation(D3DKMT_CREATEALLOCATION *args)
{
    static D3DKMT_HANDLE next = 100;
    args->pAllocationInfo[0].hAllocation = next++;
    return STATUS_SUCCESS;
}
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

namespace {

unsigned failures = 0, checks = 0;

bool check(bool ok, const char *what, int line)
{
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL line %d: %s\n", line, what);
    }
    return ok;
}
#define CHECK(condition) check(!!(condition), #condition, __LINE__)
// For states the run cannot continue from.
#define NEED(condition) \
    do { if (!CHECK(condition)) { std::puts("RESULT FAIL"); \
        TerminateProcess(GetCurrentProcess(), 1); } } while (0)

// Command buffer states as the driver numbers them.
enum : uint32_t { initial = 0, recording = 1, executable = 2, invalid = 3 };

#define FUNCTIONS(X) \
    X(DestroyDevice) X(GetDeviceQueue) X(QueueSubmit) X(QueueWaitIdle) X(DeviceWaitIdle) \
    X(CreateFence) X(DestroyFence) X(GetFenceStatus) X(CreateSemaphore) X(DestroySemaphore) \
    X(CreateCommandPool) X(DestroyCommandPool) X(ResetCommandPool) \
    X(AllocateCommandBuffers) X(FreeCommandBuffers) X(BeginCommandBuffer) \
    X(EndCommandBuffer) X(ResetCommandBuffer) X(CmdPipelineBarrier) X(CmdExecuteCommands)

struct Device {
    VkDevice handle = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    PFN_vkSignalSemaphoreKHR SignalSemaphoreKHR = nullptr;
#define DECLARE(name) PFN_vk##name name = nullptr;
    FUNCTIONS(DECLARE)
#undef DECLARE
    pool_lifetime::Table table() const
    {
        return {handle, CreateCommandPool, DestroyCommandPool, ResetCommandPool,
            AllocateCommandBuffers, FreeCommandBuffers, BeginCommandBuffer,
            EndCommandBuffer, ResetCommandBuffer, CmdPipelineBarrier, CmdExecuteCommands};
    }
};

Device create(VkInstance instance, VkPhysicalDevice physical, bool timeline)
{
    const auto create_device = reinterpret_cast<PFN_vkCreateDevice>(
        vk_icdGetInstanceProcAddr(instance, "vkCreateDevice"));
    const auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        vk_icdGetInstanceProcAddr(instance, "vkGetDeviceProcAddr"));
    NEED(create_device && gdpa);
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkPhysicalDeviceTimelineSemaphoreFeatures feature{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
    feature.timelineSemaphore = VK_TRUE;
    const char *extension = VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    if (timeline) {
        info.pNext = &feature;
        info.enabledExtensionCount = 1;
        info.ppEnabledExtensionNames = &extension;
    }
    Device device;
    NEED(create_device(physical, &info, nullptr, &device.handle) == VK_SUCCESS);
#define LOAD(name) \
    device.name = reinterpret_cast<PFN_vk##name>(gdpa(device.handle, "vk" #name)); \
    NEED(device.name);
    FUNCTIONS(LOAD)
#undef LOAD
    if (timeline) {
        device.SignalSemaphoreKHR = reinterpret_cast<PFN_vkSignalSemaphoreKHR>(
            gdpa(device.handle, "vkSignalSemaphoreKHR"));
        NEED(device.SignalSemaphoreKHR);
    }
    device.GetDeviceQueue(device.handle, 0, 0, &device.queue);
    NEED(device.queue);
    return device;
}

struct Call {
    void (*run)(void *);
    void *context;
    static DWORD WINAPI entry(void *argument)
    {
        auto *call = static_cast<Call *>(argument);
        call->run(call->context);
        return 0;
    }
};

HANDLE start(Call &call)
{
    const HANDLE thread = CreateThread(nullptr, 0, Call::entry, &call, 0, nullptr);
    NEED(thread);
    return thread;
}

// vkQueueWaitIdle and vkDeviceWaitIdle while a batch is pending: it waits for a
// timeline value that only a later host signal provides, so a return before
// that signal is wrong.
void idle_waits_for_pending_work(const Device &device, bool whole_device)
{
    const char *name = whole_device ? "vkDeviceWaitIdle" : "vkQueueWaitIdle";
    VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo semaphore_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type, 0};
    VkSemaphore semaphore = VK_NULL_HANDLE;
    NEED(device.CreateSemaphore(device.handle, &semaphore_info, nullptr, &semaphore) == VK_SUCCESS);
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    NEED(device.CreateFence(device.handle, &fence_info, nullptr, &fence) == VK_SUCCESS);
    const uint64_t wait_value = 1;
    VkTimelineSemaphoreSubmitInfo values{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
    values.waitSemaphoreValueCount = 1;
    values.pWaitSemaphoreValues = &wait_value;
    const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, &values};
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &semaphore;
    submit.pWaitDstStageMask = &stage;
    NEED(device.QueueSubmit(device.queue, 1, &submit, fence) == VK_SUCCESS);
    CHECK(device.GetFenceStatus(device.handle, fence) == VK_NOT_READY);

    struct Wait {
        const Device *device;
        bool whole;
        VkResult result;
        VkResult fence_status;
        VkFence fence;
    } wait{&device, whole_device, VK_ERROR_UNKNOWN, VK_ERROR_UNKNOWN, fence};
    Call call{[](void *argument) {
        auto *w = static_cast<Wait *>(argument);
        w->result = w->whole ? w->device->DeviceWaitIdle(w->device->handle) :
            w->device->QueueWaitIdle(w->device->queue);
        // The pending batch has retired once the wait returns.
        w->fence_status = w->device->GetFenceStatus(w->device->handle, w->fence);
    }, &wait};
    const HANDLE thread = start(call);
    const bool blocked = WaitForSingleObject(thread, 500) == WAIT_TIMEOUT;
    CHECK(blocked);
    VkSemaphoreSignalInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
    signal.semaphore = semaphore;
    signal.value = wait_value;
    CHECK(device.SignalSemaphoreKHR(device.handle, &signal) == VK_SUCCESS);
    NEED(WaitForSingleObject(thread, 10000) == WAIT_OBJECT_0);
    CloseHandle(thread);
    CHECK(wait.result == VK_SUCCESS);
    CHECK(wait.fence_status == VK_SUCCESS);
    // Idle with nothing pending returns at once.
    CHECK((whole_device ? device.DeviceWaitIdle(device.handle) :
        device.QueueWaitIdle(device.queue)) == VK_SUCCESS);
    device.DestroyFence(device.handle, fence, nullptr);
    device.DestroySemaphore(device.handle, semaphore, nullptr);
    std::printf("%s pending-work blocked_500ms=%s result_after_signal=%d fence_at_return=%d\n",
        name, blocked ? "yes" : "no", wait.result, wait.fence_status);
}

// Which primaries become invalid when a secondary in another pool changes.
void invalidation_across_pools(const Device &device)
{
    const pool_lifetime::Table vk = device.table();
    const VkCommandPool primaries = pool_lifetime::make_pool(vk, nullptr);
    VkCommandPool secondaries = pool_lifetime::make_pool(vk, nullptr);
    NEED(primaries && secondaries);
    VkCommandBuffer s = pool_lifetime::make_buffer(vk, secondaries, VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    const VkCommandBuffer user = pool_lifetime::make_buffer(vk, primaries, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
    const VkCommandBuffer open = pool_lifetime::make_buffer(vk, primaries, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
    const VkCommandBuffer other = pool_lifetime::make_buffer(vk, primaries, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
    NEED(s && user && open && other);
    const auto record_secondary = [&] {
        NEED(pool_lifetime::begin(vk, s, true) == VK_SUCCESS);
        NEED(device.EndCommandBuffer(s) == VK_SUCCESS);
    };
    const auto record_user = [&] {
        NEED(pool_lifetime::begin(vk, user, false) == VK_SUCCESS);
        device.CmdExecuteCommands(user, 1, &s);
        NEED(device.EndCommandBuffer(user) == VK_SUCCESS);
    };
    const auto state = osvgpu_vulkan_fixture_command_state;
    unsigned cases = 0;
    for (unsigned method = 0; method < 5; ++method) {
        record_secondary();
        record_user();
        NEED(pool_lifetime::begin(vk, other, false) == VK_SUCCESS);
        NEED(device.EndCommandBuffer(other) == VK_SUCCESS);
        CHECK(state(user) == executable && state(other) == executable);
        if (method == 0) CHECK(device.ResetCommandBuffer(s, 0) == VK_SUCCESS);
        else if (method == 1) CHECK(pool_lifetime::begin(vk, s, true) == VK_SUCCESS &&
            device.EndCommandBuffer(s) == VK_SUCCESS);
        else if (method == 2) CHECK(device.ResetCommandPool(device.handle, secondaries, 0) == VK_SUCCESS);
        else if (method == 3) device.FreeCommandBuffers(device.handle, secondaries, 1, &s);
        else device.DestroyCommandPool(device.handle, secondaries, nullptr);
        CHECK(state(user) == invalid);
        CHECK(state(other) == executable);
        ++cases;
        if (method == 4) secondaries = pool_lifetime::make_pool(vk, nullptr);
        if (method >= 3)
            s = pool_lifetime::make_buffer(vk, secondaries, VK_COMMAND_BUFFER_LEVEL_SECONDARY);
        NEED(secondaries && s);
    }
    // A primary that is still recording becomes invalid and cannot end.
    record_secondary();
    NEED(pool_lifetime::begin(vk, open, false) == VK_SUCCESS);
    device.CmdExecuteCommands(open, 1, &s);
    CHECK(state(open) == recording);
    CHECK(device.ResetCommandBuffer(s, 0) == VK_SUCCESS);
    CHECK(state(open) == invalid);
    CHECK(device.EndCommandBuffer(open) != VK_SUCCESS);
    CHECK(state(open) == invalid);
    // Once the primary is reset, the old dependency is gone.
    CHECK(device.ResetCommandBuffer(open, 0) == VK_SUCCESS && state(open) == initial);
    record_secondary();
    CHECK(pool_lifetime::begin(vk, open, false) == VK_SUCCESS &&
        device.EndCommandBuffer(open) == VK_SUCCESS);
    CHECK(device.ResetCommandBuffer(s, 0) == VK_SUCCESS);
    CHECK(state(open) == executable);
    device.DestroyCommandPool(device.handle, primaries, nullptr);
    device.DestroyCommandPool(device.handle, secondaries, nullptr);
    std::printf("cross-pool-invalidation methods=%u\n", cases);
}

using SetName = VkResult (WINAPI *)(VkDevice, const VkDebugUtilsObjectNameInfoEXT *);

VkResult set_name(VkDevice device, VkObjectType type, const void *object, const char *name)
{
    VkDebugUtilsObjectNameInfoEXT info{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT};
    info.objectType = type;
    info.objectHandle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(object));
    info.pObjectName = name;
    return osvgpu_vulkan_fixture_set_debug_utils_object_name(device, &info);
}

// With the command registry lock held by the test, every operation that reads
// another pool's data or changes a list must wait for it.
template <typename Operation>
void waits_for_registry(const Device &device, const char *name, Operation operation)
{
    struct State { Operation *operation; } state{&operation};
    Call call{[](void *argument) { (*static_cast<State *>(argument)->operation)(); }, &state};
    osvgpu_vulkan_fixture_hold_command_registry(device.handle, true);
    const HANDLE thread = start(call);
    const bool blocked = WaitForSingleObject(thread, 200) == WAIT_TIMEOUT;
    osvgpu_vulkan_fixture_hold_command_registry(device.handle, false);
    NEED(WaitForSingleObject(thread, 10000) == WAIT_OBJECT_0);
    CloseHandle(thread);
    std::printf("registry-lock operation=%s waited=%s\n", name, blocked ? "yes" : "no");
    CHECK(blocked);
}

void registry_lock_coverage(const Device &device)
{
    const pool_lifetime::Table vk = device.table();
    VkCommandPool pool = pool_lifetime::make_pool(vk, nullptr);
    const VkCommandPool other = pool_lifetime::make_pool(vk, nullptr);
    NEED(pool && other);
    const VkCommandBuffer primary = pool_lifetime::make_buffer(vk, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
    VkCommandBuffer secondary = pool_lifetime::make_buffer(vk, other, VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    NEED(primary && secondary);
    waits_for_registry(device, "name-command-buffer", [&] {
        CHECK(set_name(device.handle, VK_OBJECT_TYPE_COMMAND_BUFFER, primary, "p") == VK_SUCCESS);
    });
    waits_for_registry(device, "name-command-pool", [&] {
        CHECK(set_name(device.handle, VK_OBJECT_TYPE_COMMAND_POOL, pool, "pool") == VK_SUCCESS);
    });
    VkCommandPool created = VK_NULL_HANDLE;
    waits_for_registry(device, "create-pool", [&] {
        created = pool_lifetime::make_pool(vk, nullptr);
    });
    NEED(created);
    waits_for_registry(device, "destroy-pool", [&] {
        device.DestroyCommandPool(device.handle, created, nullptr);
    });
    VkCommandBuffer extra = VK_NULL_HANDLE;
    waits_for_registry(device, "allocate-buffer", [&] {
        extra = pool_lifetime::make_buffer(vk, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
    });
    NEED(extra);
    waits_for_registry(device, "free-buffer", [&] {
        device.FreeCommandBuffers(device.handle, pool, 1, &extra);
    });
    NEED(pool_lifetime::begin(vk, secondary, true) == VK_SUCCESS &&
        device.EndCommandBuffer(secondary) == VK_SUCCESS &&
        pool_lifetime::begin(vk, primary, false) == VK_SUCCESS);
    waits_for_registry(device, "publish-execute-record", [&] {
        device.CmdExecuteCommands(primary, 1, &secondary);
    });
    CHECK(device.EndCommandBuffer(primary) == VK_SUCCESS);
    waits_for_registry(device, "withdraw-execute-records", [&] {
        CHECK(device.ResetCommandBuffer(primary, 0) == VK_SUCCESS);
    });
    waits_for_registry(device, "scan-for-dependents", [&] {
        CHECK(device.ResetCommandBuffer(secondary, 0) == VK_SUCCESS);
    });
    device.DestroyCommandPool(device.handle, other, nullptr);
    device.DestroyCommandPool(device.handle, pool, nullptr);
}

// A fixed interleaving of naming and removal. A second thread allocates two
// command buffers; the second allocation waits and then fails, so the first
// buffer, already linked into its pool, is removed and freed. A guard page on
// that buffer stops the naming thread exactly while it holds a pointer to it,
// and only then is the removal allowed to run.
struct Removal {
    pool_lifetime::Guard guard;
    VkAllocationCallbacks callbacks{};
    const pool_lifetime::Table *vk = nullptr;
    VkCommandPool pool = VK_NULL_HANDLE;
    void *node = nullptr;
    unsigned allocations = 0;
    HANDLE linked = nullptr, fail = nullptr, removed = nullptr;
    DWORD walker = 0;
    std::atomic<unsigned> stops{0};
    bool removed_during_walk = false;
    VkResult result = VK_SUCCESS;

    static Removal *&current()
    {
        static Removal *removal = nullptr;
        return removal;
    }
    static void *VKAPI_CALL allocate(void *user, size_t size, size_t alignment,
        VkSystemAllocationScope scope)
    {
        auto *self = static_cast<Removal *>(user);
        if (scope == VK_SYSTEM_ALLOCATION_SCOPE_COMMAND && ++self->allocations == 2) {
            DWORD previous = 0;
            VirtualProtect(self->node, 1, PAGE_READWRITE | PAGE_GUARD, &previous);
            SetEvent(self->linked);
            WaitForSingleObject(self->fail, 10000);
            return nullptr;
        }
        void *block = pool_lifetime::Guard::allocate(&self->guard, size, alignment, scope);
        if (scope == VK_SYSTEM_ALLOCATION_SCOPE_COMMAND) self->node = block;
        return block;
    }
    static void VKAPI_CALL release(void *user, void *block)
    {
        pool_lifetime::Guard::release(&static_cast<Removal *>(user)->guard, block);
    }
    static LONG CALLBACK stop_walker(EXCEPTION_POINTERS *exception)
    {
        Removal *self = current();
        if (!self || exception->ExceptionRecord->ExceptionCode !=
                static_cast<DWORD>(STATUS_GUARD_PAGE_VIOLATION) ||
            GetCurrentThreadId() != self->walker) return EXCEPTION_CONTINUE_SEARCH;
        ++self->stops;
        SetEvent(self->fail);
        // The removal either finishes now, or waits for the walk to end.
        self->removed_during_walk =
            WaitForSingleObject(self->removed, 500) == WAIT_OBJECT_0;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
};

void naming_during_removal(const Device &device)
{
    const pool_lifetime::Table vk = device.table();
    const VkCommandPool older = pool_lifetime::make_pool(vk, nullptr);
    NEED(older);
    const VkCommandBuffer named = pool_lifetime::make_buffer(vk, older, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
    NEED(named);
    Removal removal;
    removal.vk = &vk;
    removal.walker = GetCurrentThreadId();
    removal.linked = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    removal.fail = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    removal.removed = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    removal.callbacks.pUserData = &removal;
    removal.callbacks.pfnAllocation = Removal::allocate;
    removal.callbacks.pfnReallocation = pool_lifetime::Guard::reallocate;
    removal.callbacks.pfnFree = Removal::release;
    removal.pool = pool_lifetime::make_pool(vk, &removal.callbacks);
    NEED(removal.linked && removal.fail && removal.removed && removal.pool);
    Removal::current() = &removal;
    void *handler = AddVectoredExceptionHandler(1, Removal::stop_walker);
    Call call{[](void *argument) {
        auto *r = static_cast<Removal *>(argument);
        VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        info.commandPool = r->pool;
        info.commandBufferCount = 2;
        VkCommandBuffer buffers[2]{};
        r->result = r->vk->AllocateCommandBuffers(r->vk->device, &info, buffers);
        SetEvent(r->removed);
    }, &removal};
    const HANDLE thread = start(call);
    NEED(WaitForSingleObject(removal.linked, 10000) == WAIT_OBJECT_0);
    const long before = pool_lifetime::Guard::violations();
    const VkResult naming = set_name(device.handle, VK_OBJECT_TYPE_COMMAND_BUFFER, named, "kept");
    NEED(WaitForSingleObject(thread, 10000) == WAIT_OBJECT_0);
    CloseHandle(thread);
    RemoveVectoredExceptionHandler(handler);
    Removal::current() = nullptr;
    const long violations = pool_lifetime::Guard::violations() - before;
    std::printf("naming-during-removal walker_stopped=%u removed_during_walk=%s "
        "freed_memory_reads=%ld naming_result=%d allocation_result=%d\n",
        removal.stops.load(), removal.removed_during_walk ? "yes" : "no", violations,
        naming, removal.result);
    CHECK(removal.stops == 1 && naming == VK_SUCCESS &&
        removal.result == VK_ERROR_OUT_OF_HOST_MEMORY);
    CHECK(!removal.removed_during_walk);
    CHECK(violations == 0);
    device.DestroyCommandPool(device.handle, removal.pool, &removal.callbacks);
    CHECK(removal.guard.live == 0);
    device.DestroyCommandPool(device.handle, older, nullptr);
    CloseHandle(removal.linked);
    CloseHandle(removal.fail);
    CloseHandle(removal.removed);
}

// One thread names a command buffer and its pool. They are in the oldest pool,
// so finding them passes every newer pool, while other threads create, fill and
// destroy pools. Each round also makes an allocation of many buffers fail part
// way, so that the buffers already linked are removed again.
void naming_while_destroying(const Device &device)
{
    const pool_lifetime::Table vk = device.table();
    const VkCommandPool oldest = pool_lifetime::make_pool(vk, nullptr);
    NEED(oldest);
    const VkCommandBuffer named = pool_lifetime::make_buffer(vk, oldest, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
    NEED(named);
    constexpr unsigned churners = 4, rounds = 300, buffers_per_round = 48;
    struct Churner {
        const pool_lifetime::Table *vk;
        pool_lifetime::Guard guard;
        unsigned errors = 0, pools = 0, rollbacks = 0;
    } state[churners];
    HANDLE threads[churners]{};
    for (unsigned i = 0; i < churners; ++i) {
        state[i].vk = &vk;
        threads[i] = CreateThread(nullptr, 0, [](void *argument) -> DWORD {
            auto *c = static_cast<Churner *>(argument);
            const pool_lifetime::Table &vk = *c->vk;
            for (unsigned round = 0; round < rounds; ++round) {
                const VkCommandPool pool = pool_lifetime::make_pool(vk, &c->guard.callbacks);
                if (!pool) { ++c->errors; return 1; }
                VkCommandBuffer buffers[buffers_per_round]{};
                VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
                info.commandPool = pool;
                info.commandBufferCount = buffers_per_round;
                c->guard.fail_after = buffers_per_round - 4;
                if (vk.AllocateCommandBuffers(vk.device, &info, buffers) ==
                        VK_ERROR_OUT_OF_HOST_MEMORY && !buffers[0]) ++c->rollbacks;
                else ++c->errors;
                c->guard.fail_after = -1;
                if (vk.AllocateCommandBuffers(vk.device, &info, buffers) != VK_SUCCESS) ++c->errors;
                // Name an object that this thread is about to destroy, too.
                if (set_name(vk.device, VK_OBJECT_TYPE_COMMAND_BUFFER, buffers[0], "churn") !=
                        VK_SUCCESS) ++c->errors;
                vk.FreeCommandBuffers(vk.device, pool, 16, buffers + 16);
                vk.DestroyCommandPool(vk.device, pool, &c->guard.callbacks);
                ++c->pools;
            }
            return 0;
        }, &state[i], 0, nullptr);
        NEED(threads[i]);
    }
    const long before = pool_lifetime::Guard::violations();
    unsigned namings = 0, naming_errors = 0;
    while (WaitForMultipleObjects(churners, threads, TRUE, 0) == WAIT_TIMEOUT && namings < 5000000) {
        if (set_name(device.handle, VK_OBJECT_TYPE_COMMAND_BUFFER, named, "kept") != VK_SUCCESS ||
            set_name(device.handle, VK_OBJECT_TYPE_COMMAND_POOL, oldest, "oldest") != VK_SUCCESS)
            ++naming_errors;
        ++namings;
    }
    NEED(WaitForMultipleObjects(churners, threads, TRUE, 180000) < WAIT_OBJECT_0 + churners);
    for (HANDLE thread : threads) CloseHandle(thread);
    const long violations = pool_lifetime::Guard::violations() - before;
    unsigned errors = 0, pools = 0, rollbacks = 0;
    long live = 0;
    for (const Churner &c : state) {
        errors += c.errors;
        pools += c.pools;
        rollbacks += c.rollbacks;
        live += c.guard.live;
    }
    std::printf("naming-while-destroying namings=%u naming_errors=%u pools_destroyed=%u "
        "allocation_rollbacks=%u churn_errors=%u freed_memory_reads=%ld live_after=%ld\n",
        namings, naming_errors, pools, rollbacks, errors, violations, live);
    CHECK(namings > 0 && !naming_errors && !errors && pools == churners * rounds &&
        rollbacks == churners * rounds);
    CHECK(violations == 0);
    CHECK(live == 0);
    device.DestroyCommandPool(device.handle, oldest, nullptr);
}

void pool_threads(const Device &device)
{
    const pool_lifetime::Table vk = device.table();
    const auto elsewhere = pool_lifetime::reset_while_recording_elsewhere(vk);
    std::printf("reset-while-recording-elsewhere handoffs=%u timeouts=%u errors=%u "
        "freed_memory_reads=%ld live_after=%ld\n", elsewhere.handoffs, elsewhere.timeouts,
        elsewhere.errors, elsewhere.violations, elsewhere.live_after);
    CHECK(elsewhere.setup && elsewhere.handoffs >= 3 && !elsewhere.timeouts && !elsewhere.errors);
    CHECK(elsewhere.violations == 0);
    CHECK(elsewhere.live_after == 0);
    const auto stress = pool_lifetime::cross_pool_stress(vk, 400);
    std::printf("cross-pool-stress threads=%u rounds=%u errors=%u unrelated_ended=%u "
        "dependent_ended=%u secondary_resets=%u freed_memory_reads=%ld allocations=%ld "
        "live_after=%ld\n", stress.threads, stress.rounds, stress.errors, stress.unrelated_ended,
        stress.dependent_ended, stress.secondary_resets, stress.violations, stress.allocations,
        stress.live_after);
    CHECK(!stress.errors && stress.unrelated_ended == stress.threads * stress.rounds &&
        stress.dependent_ended == stress.threads * stress.rounds);
    CHECK(stress.violations == 0);
    CHECK(stress.live_after == 0);
}

VkPhysicalDevice enumerate(VkInstance instance)
{
    static const osvgpu_vulkan_discovery_backend backend{nullptr, fixture::adapter_at,
        fixture::probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(instance, &backend);
    const auto devices = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        vk_icdGetInstanceProcAddr(instance, "vkEnumeratePhysicalDevices"));
    uint32_t count = 1;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    NEED(devices && devices(instance, &count, &physical) == VK_SUCCESS && count == 1 && physical);
    return physical;
}

} // namespace

// An optional argument runs one group: idle, invalidation, lock, removal, naming,
// threads.
int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const char *only = argc > 1 ? argv[1] : nullptr;
    const auto wanted = [only](const char *group) { return !only || !std::strcmp(only, group); };

    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_0;
    // The timeline semaphore device extension needs the second one.
    const char *extensions[] = {VK_EXT_DEBUG_UTILS_EXTENSION_NAME,
        VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME};
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &app;
    info.enabledExtensionCount = 2;
    info.ppEnabledExtensionNames = extensions;
    VkInstance instance = VK_NULL_HANDLE;
    const auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(
        vk_icdGetInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
    NEED(create_instance && create_instance(&info, nullptr, &instance) == VK_SUCCESS);
    const VkPhysicalDevice physical = enumerate(instance);

    if (wanted("idle")) {
        const Device device = create(instance, physical, true);
        idle_waits_for_pending_work(device, false);
        idle_waits_for_pending_work(device, true);
        device.DestroyDevice(device.handle, nullptr);
    }
    const Device device = create(instance, physical, false);
    if (wanted("invalidation")) invalidation_across_pools(device);
    if (wanted("lock")) registry_lock_coverage(device);
    if (wanted("removal")) naming_during_removal(device);
    if (wanted("naming")) naming_while_destroying(device);
    if (wanted("threads")) pool_threads(device);
    device.DestroyDevice(device.handle, nullptr);
    const auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(
        vk_icdGetInstanceProcAddr(instance, "vkDestroyInstance"));
    destroy(instance, nullptr);
    std::printf("summary checks=%u failures=%u\nRESULT %s\n", checks, failures,
        failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
