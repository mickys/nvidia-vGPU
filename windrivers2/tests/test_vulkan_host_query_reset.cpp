// SPDX-License-Identifier: MIT
//
// VK_EXT_host_query_reset (vkResetQueryPoolEXT).
//
//   test_vulkan_host_query_reset.exe graphics <vulkan-1.dll> <icd.dll>
//   test_vulkan_host_query_reset.exe transfer <vulkan-1.dll> <icd.dll>
//   test_vulkan_host_query_reset.exe graphics|transfer installed <vulkan-1.dll>
//   test_vulkan_host_query_reset_fixture.exe [transfer-only]
//
// "installed" leaves the choice of driver to the loader and judges only that
// path.
// "graphics" needs an adapter whose miniport was built with the internal SPIR-V
// submit and buffer copy switches; "transfer" needs a transfer-only adapter (the
// released miniport) and proves that the extension is absent there. Both load
// the ICD through the loader with VK_LUNARG_direct_driver_loading in exclusive
// mode, and then again through the ICD's own entry points. No shader or
// compiler is needed. The fixture links the ICD with controlled WDDM
// callbacks.
//
// The only way this driver can make a query available is an occlusion scope
// with no rendering work in it (its count, zero, is exact). Every call of the
// native modes is valid usage. The fixture adds cases outside it (unknown
// structure types, enabling the extension without its dependency, invalid
// ranges): offline robustness only.
#define VK_USE_PLATFORM_WIN32_KHR
#ifdef OSVGPU_WDDM_FIXTURE
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <dxgi1_2.h>
#include <d3d10.h>
#include <winternl.h>
#include <ntstatus.h>
#include "../include/osvgpu/spirv_graphics.h"
#include "../src/um/osvgpu_vulkan_wddm.hpp"
#else
#define VK_NO_PROTOTYPES
#include <windows.h>
#endif
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <thread>
#include <vector>

namespace {
bool transfer_only = false;
}

#ifdef OSVGPU_WDDM_FIXTURE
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
    info->features = OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY |
        (transfer_only ? 0u : OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS);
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
    static std::atomic<D3DKMT_HANDLE> next{100};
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
static NTSTATUS APIENTRY render(D3DKMT_RENDER *args)
{
    args->pNewCommandBuffer = command_buffer;
    args->pNewAllocationList = allocation_list;
    args->NewCommandBufferSize = sizeof(command_buffer);
    args->NewAllocationListSize = 16;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY signal(const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args)
{
    SetEvent(args->CpuEventHandle);
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY lock(D3DKMT_LOCK *) { return STATUS_UNSUCCESSFUL; }
static NTSTATUS APIENTRY unlock(const D3DKMT_UNLOCK *) { return STATUS_SUCCESS; }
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
    fixture::destroy_device, fixture::close_adapter, fixture::render, fixture::signal,
    fixture::lock, fixture::unlock};
bool fixture_wddm_candidate(LUID candidate)
{
    return candidate.LowPart == fixture::luid.LowPart &&
        candidate.HighPart == fixture::luid.HighPart;
}
bool fixture_wddm_pin_module() { return true; }
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(
    VkInstance, const osvgpu_vulkan_discovery_backend *);
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetPhysicalDeviceProcAddr(
    VkInstance, const char *);
#endif

namespace {

unsigned checks = 0, failures = 0;
const char *current_section = "setup";

__attribute__((format(printf, 1, 2))) void say(const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    std::vprintf(format, arguments);
    va_end(arguments);
    std::fflush(stdout);
}

[[noreturn]] void finish()
{
    say("summary checks=%u failures=%u result=%s\n", checks, failures,
        failures ? "FAIL" : "pass");
    // Skip DLL unload: a failed run can leave driver objects and threads live.
    TerminateProcess(GetCurrentProcess(), failures ? 1u : 0u);
    std::abort();
}

bool check(bool ok, const char *what, int line)
{
    ++checks;
    // A broken driver can fail the same check many times.
    if (!ok && ++failures <= 24)
        say("FAIL section=%s line=%d: %s\n", current_section, line, what);
    return ok;
}
#define CHECK(condition) check(!!(condition), #condition, __LINE__)
#define NEED(condition) \
    do { if (!CHECK(condition)) finish(); } while (0)

unsigned section_start = 0, section_failures = 0;
void section(const char *name)
{
    current_section = name;
    section_start = checks;
    section_failures = failures;
}
void section_end()
{
    say("section=%s checks=%u failed=%u\n", current_section, checks - section_start,
        failures - section_failures);
}

PFN_vkGetInstanceProcAddr loader_gipa; // the loader, or the ICD in the fixture
// "installed" mode: the loader picks the installed driver itself.
bool installed_driver;
PFN_vkGetInstanceProcAddr icd_gipa;
PFN_vkVoidFunction (VKAPI_CALL *icd_physical_proc)(VkInstance, const char *);

template <class T> T cast(PFN_vkVoidFunction raw)
{
    T typed = nullptr;
    static_assert(sizeof(typed) == sizeof(raw), "function pointer size");
    std::memcpy(&typed, &raw, sizeof(typed));
    return typed;
}

struct Instance {
    bool direct = false; // the ICD's own entry points, without the loader
    PFN_vkGetInstanceProcAddr gipa = nullptr;
    VkInstance handle = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    template <class T> T get(const char *name) const { return cast<T>(gipa(handle, name)); }
};
#define IGET(instance, name) auto name = (instance).get<PFN_vk##name>("vk" #name)

// "dependency" enables VK_KHR_get_physical_device_properties2, which
// VK_EXT_host_query_reset depends on for a 1.0 instance.
Instance open_instance(bool direct, bool dependency = true)
{
    Instance out;
    out.direct = direct;
    bool through_loader = !direct;
#ifdef OSVGPU_WDDM_FIXTURE
    through_loader = false;
#endif
    out.gipa = through_loader ? loader_gipa : icd_gipa;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_0;
    VkDirectDriverLoadingInfoLUNARG driver{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    driver.pfnGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddrLUNARG>(
        reinterpret_cast<void *>(icd_gipa));
    VkDirectDriverLoadingListLUNARG list{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
    list.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
    list.driverCount = 1;
    list.pDrivers = &driver;
    std::vector<const char *> extensions;
    if (dependency)
        extensions.push_back(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &app;
    if (through_loader && !installed_driver) {
        extensions.push_back(VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME);
        info.pNext = &list;
    }
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    const auto create = cast<PFN_vkCreateInstance>(
        out.gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    NEED(create && create(&info, nullptr, &out.handle) == VK_SUCCESS && out.handle);
#ifdef OSVGPU_WDDM_FIXTURE
    static const osvgpu_vulkan_discovery_backend backend{nullptr, fixture::adapter_at,
        fixture::probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(out.handle, &backend);
#endif
    IGET(out, EnumeratePhysicalDevices);
    uint32_t count = 1;
    NEED(EnumeratePhysicalDevices &&
        EnumeratePhysicalDevices(out.handle, &count, &out.physical) == VK_SUCCESS &&
        count == 1 && out.physical);
    return out;
}

void close_instance(Instance &instance)
{
    IGET(instance, DestroyInstance);
    DestroyInstance(instance.handle, nullptr);
}

VkResult try_create_device(const Instance &instance, bool extension, const void *chain,
    const VkPhysicalDeviceFeatures *features, VkDevice *out)
{
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    const char *name = VK_EXT_HOST_QUERY_RESET_EXTENSION_NAME;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.pNext = chain;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = extension ? 1 : 0;
    info.ppEnabledExtensionNames = &name;
    info.pEnabledFeatures = features;
    IGET(instance, CreateDevice);
    return CreateDevice(instance.physical, &info, nullptr, out);
}

#define DEVICE_FUNCTIONS(X) \
    X(DestroyDevice) X(GetDeviceQueue) X(QueueSubmit) X(QueueWaitIdle) X(CreateFence) \
    X(DestroyFence) X(ResetFences) X(WaitForFences) X(CreateCommandPool) \
    X(DestroyCommandPool) X(AllocateCommandBuffers) X(BeginCommandBuffer) \
    X(EndCommandBuffer) X(CreateQueryPool) X(DestroyQueryPool) X(GetQueryPoolResults) \
    X(CmdResetQueryPool) X(CmdBeginQuery) X(CmdEndQuery)

struct Device {
    VkDevice handle = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    PFN_vkResetQueryPoolEXT ResetQueryPoolEXT = nullptr;
#define MEMBER(name) PFN_vk##name name = nullptr;
    DEVICE_FUNCTIONS(MEMBER)
#undef MEMBER

    VkCommandBuffer record(const std::function<void(VkCommandBuffer)> &body)
    {
        VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        allocate.commandPool = pool;
        allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocate.commandBufferCount = 1;
        VkCommandBuffer buffer = VK_NULL_HANDLE;
        NEED(AllocateCommandBuffers(handle, &allocate, &buffer) == VK_SUCCESS && buffer);
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        NEED(BeginCommandBuffer(buffer, &begin) == VK_SUCCESS);
        body(buffer);
        NEED(EndCommandBuffer(buffer) == VK_SUCCESS);
        return buffer;
    }
    // Submits and waits: afterwards no submission refers to any query.
    void submit(VkCommandBuffer buffer)
    {
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.commandBufferCount = 1;
        info.pCommandBuffers = &buffer;
        NEED(QueueSubmit(queue, 1, &info, fence) == VK_SUCCESS);
        NEED(WaitForFences(handle, 1, &fence, VK_TRUE, 10000000000ull) == VK_SUCCESS);
        NEED(ResetFences(handle, 1, &fence) == VK_SUCCESS);
    }
    VkQueryPool query_pool(uint32_t count, VkQueryType type = VK_QUERY_TYPE_OCCLUSION,
        const VkAllocationCallbacks *allocator = nullptr)
    {
        VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        info.queryType = type;
        info.queryCount = count;
        VkQueryPool out = VK_NULL_HANDLE;
        NEED(CreateQueryPool(handle, &info, allocator, &out) == VK_SUCCESS && out);
        return out;
    }
    // Empty occlusion scopes for [first, first + count). The queries must be
    // unavailable when this executes.
    void scopes(VkCommandBuffer buffer, VkQueryPool queries, uint32_t first, uint32_t count)
    {
        for (uint32_t i = first; i < first + count; ++i) {
            CmdBeginQuery(buffer, queries, i, 0);
            CmdEndQuery(buffer, queries, i);
        }
    }
};

Device open_device(const Instance &instance, const void *chain,
    const VkPhysicalDeviceFeatures *features = nullptr)
{
    Device device;
    NEED(try_create_device(instance, true, chain, features, &device.handle) ==
        VK_SUCCESS && device.handle);
    IGET(instance, GetDeviceProcAddr);
#define LOAD(name) device.name = cast<PFN_vk##name>(GetDeviceProcAddr(device.handle, "vk" #name)); \
    NEED(device.name);
    DEVICE_FUNCTIONS(LOAD)
    LOAD(ResetQueryPoolEXT)
#undef LOAD
    device.GetDeviceQueue(device.handle, 0, 0, &device.queue);
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    NEED(device.CreateCommandPool(device.handle, &pool, nullptr, &device.pool) == VK_SUCCESS);
    VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    NEED(device.CreateFence(device.handle, &fence, nullptr, &device.fence) == VK_SUCCESS);
    return device;
}

void close_device(Device &device)
{
    CHECK(device.QueueWaitIdle(device.queue) == VK_SUCCESS);
    device.DestroyFence(device.handle, device.fence, nullptr);
    device.DestroyCommandPool(device.handle, device.pool, nullptr);
    device.DestroyDevice(device.handle, nullptr);
}

// ---------------------------------------------------------------- results ---

constexpr uint64_t poison = 0x5a5a5a5a5a5a5a5aull;
enum class State { available, unavailable, broken };

// Reads [first, first + count) as 64-bit values with availability, over a
// poisoned buffer, without WAIT or PARTIAL. A result is available (value zero
// written, availability one) or unavailable (value untouched, availability
// zero), and the return code must say whether all are available.
std::vector<State> states(Device &device, VkQueryPool pool, uint32_t first, uint32_t count)
{
    std::vector<uint64_t> data(2 * count + 2, poison);
    const VkResult result = device.GetQueryPoolResults(device.handle, pool, first, count,
        2 * count * sizeof(uint64_t), data.data(), 2 * sizeof(uint64_t),
        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
    std::vector<State> out;
    bool all = true;
    for (uint32_t i = 0; i < count; ++i) {
        const uint64_t value = data[2 * i], availability = data[2 * i + 1];
        State state = State::broken;
        if (value == 0 && availability == 1) state = State::available;
        if (value == poison && availability == 0) state = State::unavailable;
        all = all && state == State::available;
        out.push_back(state);
    }
    CHECK(result == (all ? VK_SUCCESS : VK_NOT_READY));
    CHECK(data[2 * count] == poison && data[2 * count + 1] == poison);
    return out;
}

bool all_are(const std::vector<State> &list, State wanted)
{
    for (State state : list)
        if (state != wanted) return false;
    return true;
}

// ----------------------------------------------------------- the extension ---

std::vector<VkExtensionProperties> extension_list(const Instance &instance)
{
    IGET(instance, EnumerateDeviceExtensionProperties);
    uint32_t count = 0;
    NEED(EnumerateDeviceExtensionProperties(instance.physical, nullptr, &count, nullptr) ==
        VK_SUCCESS && count);
    std::vector<VkExtensionProperties> list(count);
    NEED(EnumerateDeviceExtensionProperties(instance.physical, nullptr, &count,
        list.data()) == VK_SUCCESS && count == list.size());
    return list;
}

void enumeration_checks(const Instance &instance)
{
    section("enumeration");
    const auto list = extension_list(instance);
    const uint32_t total = static_cast<uint32_t>(list.size());
    unsigned found = 0;
    for (const auto &item : list)
        if (!std::strcmp(item.extensionName, VK_EXT_HOST_QUERY_RESET_EXTENSION_NAME)) {
            ++found;
            CHECK(item.specVersion == VK_EXT_HOST_QUERY_RESET_SPEC_VERSION);
        }
    say("device extensions=%u host-query-reset-listed=%u\n", total, found);
    CHECK(found == (transfer_only ? 0u : 1u));
    IGET(instance, EnumerateDeviceExtensionProperties);
    // Every capacity from none to more than enough.
    for (uint32_t capacity = 0; capacity <= total + 2; ++capacity) {
        std::vector<VkExtensionProperties> out(total + 3);
        std::memset(out.data(), 0x5a, out.size() * sizeof(out[0]));
        const std::vector<VkExtensionProperties> before = out;
        uint32_t count = capacity;
        const VkResult result = EnumerateDeviceExtensionProperties(instance.physical,
            nullptr, &count, out.data());
        const uint32_t written = capacity < total ? capacity : total;
        CHECK(result == (capacity < total ? VK_INCOMPLETE : VK_SUCCESS) && count == written);
        for (uint32_t i = 0; i < written; ++i)
            CHECK(!std::strcmp(out[i].extensionName, list[i].extensionName) &&
                out[i].specVersion == list[i].specVersion);
        CHECK(!std::memcmp(&out[written], &before[written],
            (out.size() - written) * sizeof(out[0])));
    }
    section_end();
}

#ifdef OSVGPU_WDDM_FIXTURE
// Structure types no application may chain. How the driver skips them is a
// robustness property, judged against the fixture only.
constexpr VkStructureType unknown_type = static_cast<VkStructureType>(0x7ffffff0);
#endif

void feature_checks(const Instance &instance)
{
    section("features");
    IGET(instance, GetPhysicalDeviceFeatures2KHR);
    NEED(GetPhysicalDeviceFeatures2KHR);
#ifdef OSVGPU_WDDM_FIXTURE
    struct Unknown { VkStructureType sType; void *pNext; uint32_t payload[6]; };
    for (VkBool32 before : {VkBool32{VK_FALSE}, VkBool32{0x5a5a5a5a}}) {
        Unknown tail{unknown_type, nullptr, {1, 2, 3, 4, 5, 6}};
        VkPhysicalDeviceHostQueryResetFeatures reset{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES, &tail, before};
        Unknown head{unknown_type, &reset, {7, 8, 9, 10, 11, 12}};
        VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
            &head, {}};
        GetPhysicalDeviceFeatures2KHR(instance.physical, &features);
        CHECK(features.pNext == &head && head.pNext == &reset && reset.pNext == &tail &&
            !tail.pNext);
        CHECK(reset.sType ==
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES);
        CHECK(head.payload[0] == 7 && head.payload[5] == 12 && tail.payload[0] == 1 &&
            tail.payload[5] == 6);
        // A device without the extension leaves the structure as it was.
        CHECK(reset.hostQueryReset == (transfer_only ? before : VkBool32{VK_TRUE}));
    }
#endif
    // The structure can follow itself in no chain, but it can be asked for alone.
    VkPhysicalDeviceHostQueryResetFeatures reset{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES, nullptr, VK_FALSE};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        &reset, {}};
    GetPhysicalDeviceFeatures2KHR(instance.physical, &features);
    CHECK(reset.hostQueryReset == (transfer_only ? VK_FALSE : VK_TRUE));
    say("hostQueryReset=%u\n", reset.hostQueryReset);
    section_end();
}

// A fresh pool is reset by the new command, used, and reset again. Enough to
// show that a device created with some chain has a working command.
void smoke(Device &device)
{
    VkQueryPool pool = device.query_pool(2);
    device.ResetQueryPoolEXT(device.handle, pool, 0, 2);
    VkCommandBuffer buffer = device.record([&](VkCommandBuffer cb) {
        device.scopes(cb, pool, 0, 2);
    });
    device.submit(buffer);
    CHECK(all_are(states(device, pool, 0, 2), State::available));
    device.ResetQueryPoolEXT(device.handle, pool, 0, 2);
    CHECK(all_are(states(device, pool, 0, 2), State::unavailable));
    device.DestroyQueryPool(device.handle, pool, nullptr);
}

void creation_checks(const Instance &instance)
{
    section("device-creation");
    VkPhysicalDeviceHostQueryResetFeatures on{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES, nullptr, VK_TRUE};
    VkPhysicalDeviceHostQueryResetFeatures off = on;
    off.hostQueryReset = VK_FALSE;
    // The extension without a request for its feature is a legal device; its
    // command may not be used there, so only creation and lookup are checked.
    for (const void *chain : {static_cast<const void *>(nullptr),
                              static_cast<const void *>(&off)}) {
        VkDevice device = VK_NULL_HANDLE;
        CHECK(try_create_device(instance, true, chain, nullptr, &device) == VK_SUCCESS &&
            device);
        if (!device) continue;
        IGET(instance, GetDeviceProcAddr);
        CHECK(GetDeviceProcAddr(device, "vkResetQueryPoolEXT"));
        cast<PFN_vkDestroyDevice>(GetDeviceProcAddr(device, "vkDestroyDevice"))(device,
            nullptr);
    }
    const auto use = [&](const char *name, const void *chain,
                         const VkPhysicalDeviceFeatures *features) {
        say("chain=%s\n", name);
        Device device = open_device(instance, chain, features);
        smoke(device);
        close_device(device);
    };
    use("feature-struct", &on, nullptr);
    const VkPhysicalDeviceFeatures none{};
    use("feature-struct-with-pEnabledFeatures", &on, &none);
    VkPhysicalDeviceFeatures2 features2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        &on, {}};
    use("features2-then-feature-struct", &features2, nullptr);
    VkPhysicalDeviceFeatures2 tail{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        nullptr, {}};
    VkPhysicalDeviceHostQueryResetFeatures head = on;
    head.pNext = &tail;
    use("feature-struct-then-features2", &head, nullptr);
#ifdef OSVGPU_WDDM_FIXTURE
    // A structure the driver does not know is skipped.
    struct { VkStructureType sType; const void *pNext; uint32_t payload; }
        opaque{unknown_type, &on, 5};
    use("unknown-then-feature-struct", &opaque, nullptr);
    VkPhysicalDeviceHostQueryResetFeatures middle = on;
    opaque.pNext = nullptr;
    middle.pNext = &opaque;
    use("feature-struct-then-unknown", &middle, nullptr);
#endif
    CHECK(on.hostQueryReset == VK_TRUE && !on.pNext && features2.pNext == &on);
    section_end();
}

void dispatch_checks(const Instance &instance)
{
    section("dispatch");
    IGET(instance, GetDeviceProcAddr);
    VkDevice plain = VK_NULL_HANDLE;
    NEED(try_create_device(instance, false, nullptr, nullptr, &plain) == VK_SUCCESS);
    const bool plain_null = !GetDeviceProcAddr(plain, "vkResetQueryPoolEXT");
    say("path=%s without-extension vkResetQueryPoolEXT=%s\n",
        instance.direct ? "direct" : "loader", plain_null ? "null" : "resolved");
    CHECK(plain_null);
    CHECK(!GetDeviceProcAddr(plain, "vkResetQueryPool"));
    cast<PFN_vkDestroyDevice>(GetDeviceProcAddr(plain, "vkDestroyDevice"))(plain, nullptr);
    if (!transfer_only) {
        VkDevice enabled = VK_NULL_HANDLE;
        NEED(try_create_device(instance, true, nullptr, nullptr, &enabled) == VK_SUCCESS);
        CHECK(GetDeviceProcAddr(enabled, "vkResetQueryPoolEXT"));
        // The device reports Vulkan 1.0.
        CHECK(!GetDeviceProcAddr(enabled, "vkResetQueryPool"));
        cast<PFN_vkDestroyDevice>(GetDeviceProcAddr(enabled, "vkDestroyDevice"))(enabled,
            nullptr);
    }
    if (instance.direct) {
        CHECK(!!icd_gipa(instance.handle, "vkResetQueryPoolEXT") == !transfer_only);
        CHECK(!icd_gipa(instance.handle, "vkResetQueryPool"));
        CHECK(!icd_gipa(VK_NULL_HANDLE, "vkResetQueryPoolEXT"));
        // A device command, not a physical-device command.
        CHECK(!icd_physical_proc(instance.handle, "vkResetQueryPoolEXT"));
    }
    section_end();
}

void refusal_checks(const Instance &instance)
{
    section("refusal");
    VkDevice device = VK_NULL_HANDLE;
    CHECK(try_create_device(instance, true, nullptr, nullptr, &device) ==
        VK_ERROR_EXTENSION_NOT_PRESENT && !device);
    // Requesting the feature this adapter lacks is refused, alone and behind
    // VkPhysicalDeviceFeatures2; not requesting it is not.
    VkPhysicalDeviceHostQueryResetFeatures request{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES, nullptr, VK_TRUE};
    VkPhysicalDeviceFeatures2 wrapped{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        &request, {}};
    for (const void *chain : {static_cast<const void *>(&request),
                              static_cast<const void *>(&wrapped)}) {
        device = VK_NULL_HANDLE;
        CHECK(try_create_device(instance, false, chain, nullptr, &device) ==
            VK_ERROR_FEATURE_NOT_PRESENT && !device);
    }
    request.hostQueryReset = VK_FALSE;
    device = VK_NULL_HANDLE;
    CHECK(try_create_device(instance, false, &wrapped, nullptr, &device) == VK_SUCCESS &&
        device);
    if (device) {
        IGET(instance, GetDeviceProcAddr);
        cast<PFN_vkDestroyDevice>(GetDeviceProcAddr(device, "vkDestroyDevice"))(device,
            nullptr);
    }
    section_end();
}

// -------------------------------------------------------------- behaviour ---

void fresh_pool_checks(Device &device)
{
    section("fresh-pool");
    constexpr uint32_t n = 8;
    VkQueryPool pool = device.query_pool(n);
    // The host reset alone makes the queries of a new pool readable and usable:
    // no vkCmdResetQueryPool appears in this section.
    device.ResetQueryPoolEXT(device.handle, pool, 0, n);
    CHECK(all_are(states(device, pool, 0, n), State::unavailable));
    for (bool wide : {false, true})
        for (bool availability : {false, true})
            for (bool partial : {false, true}) {
                const size_t element = wide ? 8 : 4;
                const size_t per = element * (availability ? 2 : 1);
                std::vector<uint64_t> storage(2 * n + 1, poison);
                auto *bytes = reinterpret_cast<unsigned char *>(storage.data());
                const VkResult result = device.GetQueryPoolResults(device.handle, pool, 0,
                    n, per * n, bytes, per,
                    (wide ? VK_QUERY_RESULT_64_BIT : 0) |
                    (availability ? VK_QUERY_RESULT_WITH_AVAILABILITY_BIT : 0) |
                    (partial ? VK_QUERY_RESULT_PARTIAL_BIT : 0));
                CHECK(result == VK_NOT_READY);
                std::vector<unsigned char> wanted(storage.size() * 8, 0x5a);
                for (uint32_t i = 0; i < n; ++i) {
                    if (partial) std::memset(&wanted[per * i], 0, element);
                    if (availability) std::memset(&wanted[per * i + element], 0, element);
                }
                CHECK(!std::memcmp(bytes, wanted.data(), wanted.size()));
            }
    VkCommandBuffer use = device.record([&](VkCommandBuffer cb) {
        device.scopes(cb, pool, 0, n);
    });
    // Recording leaves the queries unavailable; execution makes them available.
    CHECK(all_are(states(device, pool, 0, n), State::unavailable));
    device.submit(use);
    CHECK(all_are(states(device, pool, 0, n), State::available));
    // The same command buffer, with no reset in it, runs again after a host
    // reset, every time.
    unsigned wrong = 0;
    for (unsigned round = 0; round < 64; ++round) {
        device.ResetQueryPoolEXT(device.handle, pool, 0, n);
        if (!all_are(states(device, pool, 0, n), State::unavailable)) ++wrong;
        device.submit(use);
        if (!all_are(states(device, pool, 0, n), State::available)) ++wrong;
    }
    CHECK(wrong == 0);
    device.DestroyQueryPool(device.handle, pool, nullptr);
    section_end();
}

// Every range of a pool, the empty ones included: exactly the range becomes
// unavailable.
void range_checks(Device &device)
{
    section("every-range");
    constexpr uint32_t n = 7;
    VkQueryPool pool = device.query_pool(n);
    VkCommandBuffer refill = device.record([&](VkCommandBuffer cb) {
        device.CmdResetQueryPool(cb, pool, 0, n);
        device.scopes(cb, pool, 0, n);
    });
    unsigned cases = 0, wrong = 0;
    for (uint32_t first = 0; first < n; ++first)
        for (uint32_t count = 0; count <= n - first; ++count, ++cases) {
            device.submit(refill);
            NEED(all_are(states(device, pool, 0, n), State::available));
            device.ResetQueryPoolEXT(device.handle, pool, first, count);
            const auto after = states(device, pool, 0, n);
            bool ok = true;
            for (uint32_t i = 0; i < n; ++i)
                ok = ok && after[i] == (i >= first && i - first < count ?
                    State::unavailable : State::available);
            if (!ok) {
                if (!wrong++) say("first wrong range first=%u count=%u\n", first, count);
            }
        }
    say("ranges=%u wrong=%u\n", cases, wrong);
    CHECK(wrong == 0);
    // Resetting an unavailable query again, and touching ranges one by one,
    // accumulates.
    device.submit(refill);
    device.ResetQueryPoolEXT(device.handle, pool, 2, 1);
    device.ResetQueryPoolEXT(device.handle, pool, 2, 1);
    device.ResetQueryPoolEXT(device.handle, pool, 5, 2);
    const auto after = states(device, pool, 0, n);
    for (uint32_t i = 0; i < n; ++i)
        CHECK(after[i] == (i == 2 || i >= 5 ? State::unavailable : State::available));
    // Only the reset queries may be begun again; the others keep their result.
    device.submit(device.record([&](VkCommandBuffer cb) {
        device.scopes(cb, pool, 2, 1);
        device.scopes(cb, pool, 5, 2);
    }));
    CHECK(all_are(states(device, pool, 0, n), State::available));
    device.DestroyQueryPool(device.handle, pool, nullptr);

    // The last queries of a large pool.
    constexpr uint32_t large = 65536;
    VkQueryPool big = device.query_pool(large);
    device.ResetQueryPoolEXT(device.handle, big, 0, large);
    CHECK(all_are(states(device, big, 0, large), State::unavailable));
    device.submit(device.record([&](VkCommandBuffer cb) {
        device.scopes(cb, big, large - 3, 3);
    }));
    device.ResetQueryPoolEXT(device.handle, big, large - 1, 1);
    const auto end = states(device, big, large - 3, 3);
    CHECK(end[0] == State::available && end[1] == State::available &&
        end[2] == State::unavailable);
    CHECK(all_are(states(device, big, 0, large - 3), State::unavailable));
    device.DestroyQueryPool(device.handle, big, nullptr);
    section_end();
}

void pool_isolation_checks(Device &device)
{
    section("pool-isolation");
    constexpr uint32_t n = 4, pools = 3;
    VkQueryPool pool[pools];
    for (auto &item : pool) item = device.query_pool(n);
    VkCommandBuffer refill = device.record([&](VkCommandBuffer cb) {
        for (auto item : pool) {
            device.CmdResetQueryPool(cb, item, 0, n);
            device.scopes(cb, item, 0, n);
        }
    });
    for (uint32_t target = 0; target < pools; ++target) {
        device.submit(refill);
        device.ResetQueryPoolEXT(device.handle, pool[target], 0, n);
        for (uint32_t i = 0; i < pools; ++i)
            CHECK(all_are(states(device, pool[i], 0, n),
                i == target ? State::unavailable : State::available));
    }
    // A host reset between recording and submission leaves the recorded
    // commands valid, both for the reset queries and for the others.
    device.submit(refill);
    device.ResetQueryPoolEXT(device.handle, pool[1], 1, 1);
    VkCommandBuffer later = device.record([&](VkCommandBuffer cb) {
        device.scopes(cb, pool[1], 1, 1);
    });
    device.ResetQueryPoolEXT(device.handle, pool[1], 1, 1);
    device.ResetQueryPoolEXT(device.handle, pool[0], 0, n);
    device.submit(later);
    CHECK(all_are(states(device, pool[1], 0, n), State::available));
    CHECK(all_are(states(device, pool[0], 0, n), State::unavailable));
    CHECK(all_are(states(device, pool[2], 0, n), State::available));
    for (auto item : pool) device.DestroyQueryPool(device.handle, item, nullptr);
    section_end();
}

// After a host reset a waiting read has to wait for the next execution. A driver
// that leaves the old result in place returns at once.
void wait_checks(Device &device)
{
    section("wait-after-host-reset");
    VkQueryPool pool = device.query_pool(2);
    VkCommandBuffer refill = device.record([&](VkCommandBuffer cb) {
        device.CmdResetQueryPool(cb, pool, 0, 2);
        device.scopes(cb, pool, 0, 2);
    });
    VkCommandBuffer only = device.record([&](VkCommandBuffer cb) {
        device.scopes(cb, pool, 1, 1);
    });
    for (unsigned round = 0; round < 3; ++round) {
        device.submit(refill);
        NEED(all_are(states(device, pool, 0, 2), State::available));
        device.ResetQueryPoolEXT(device.handle, pool, 1, 1);
        std::atomic<bool> entered{false}, returned{false};
        uint64_t data[2] = {poison, poison};
        VkResult result = VK_ERROR_UNKNOWN;
        std::thread waiter([&] {
            entered = true;
            result = device.GetQueryPoolResults(device.handle, pool, 1, 1, sizeof(data),
                data, sizeof(data), VK_QUERY_RESULT_64_BIT |
                VK_QUERY_RESULT_WITH_AVAILABILITY_BIT | VK_QUERY_RESULT_WAIT_BIT);
            returned = true;
        });
        while (!entered) std::this_thread::yield();
        Sleep(300);
        CHECK(!returned);
        // The query that was not reset can be read while the other is awaited.
        CHECK(all_are(states(device, pool, 0, 1), State::available));
        device.submit(only);
        const ULONGLONG deadline = GetTickCount64() + 10000;
        while (!returned && GetTickCount64() < deadline) Sleep(1);
        NEED(returned);
        waiter.join();
        CHECK(result == VK_SUCCESS && data[0] == 0 && data[1] == 1);
    }
    device.DestroyQueryPool(device.handle, pool, nullptr);
    section_end();
}

struct Counter {
    std::atomic<long> live{0}, calls{0};
    VkAllocationCallbacks callbacks{};
    Counter()
    {
        callbacks.pUserData = this;
        callbacks.pfnAllocation = [](void *user, size_t size, size_t alignment,
                VkSystemAllocationScope) -> void * {
            auto *self = static_cast<Counter *>(user);
            ++self->calls;
            ++self->live;
            return _aligned_malloc(size, alignment < 16 ? 16 : alignment);
        };
        callbacks.pfnReallocation = [](void *user, void *original, size_t size,
                size_t alignment, VkSystemAllocationScope) -> void * {
            ++static_cast<Counter *>(user)->calls;
            return _aligned_realloc(original, size, alignment < 16 ? 16 : alignment);
        };
        callbacks.pfnFree = [](void *user, void *memory) {
            if (!memory) return;
            --static_cast<Counter *>(user)->live;
            _aligned_free(memory);
        };
    }
};

// Timestamp queries cannot be made available on this driver (no timestamp
// bits), so for them only the reset-to-unavailable contract is visible.
void other_pool_checks(Device &device)
{
    section("timestamp-pool-and-allocator");
    VkQueryPool stamps = device.query_pool(4, VK_QUERY_TYPE_TIMESTAMP);
    device.ResetQueryPoolEXT(device.handle, stamps, 0, 4);
    CHECK(all_are(states(device, stamps, 0, 4), State::unavailable));
    device.ResetQueryPoolEXT(device.handle, stamps, 3, 1);
    CHECK(all_are(states(device, stamps, 0, 4), State::unavailable));
    device.DestroyQueryPool(device.handle, stamps, nullptr);

    Counter counter;
    VkQueryPool pool = device.query_pool(5, VK_QUERY_TYPE_OCCLUSION, &counter.callbacks);
    const long calls = counter.calls, live = counter.live;
    for (unsigned i = 0; i < 100; ++i)
        device.ResetQueryPoolEXT(device.handle, pool, i % 5, 5 - i % 5);
    CHECK(counter.calls == calls && counter.live == live);
    CHECK(all_are(states(device, pool, 0, 5), State::unavailable));
    device.DestroyQueryPool(device.handle, pool, &counter.callbacks);
    CHECK(counter.live == 0);
    section_end();
}

// Freed blocks are filled with 0xdd and never reused or returned: a driver that
// walks its pool list while another thread unlinks a pool follows a poisoned
// pointer and crashes.
struct Quarantine {
    VkAllocationCallbacks callbacks{};
    Quarantine()
    {
        callbacks.pfnAllocation = [](void *, size_t size, size_t alignment,
                VkSystemAllocationScope) -> void * {
            const size_t align = alignment < 16 ? 16 : alignment;
            char *block = static_cast<char *>(_aligned_malloc(size + align, align));
            if (!block) return nullptr;
            *reinterpret_cast<size_t *>(block + align - sizeof(size_t)) = size;
            return block + align;
        };
        callbacks.pfnReallocation = [](void *, void *, size_t, size_t,
                VkSystemAllocationScope) -> void * { return nullptr; };
        callbacks.pfnFree = [](void *, void *memory) {
            if (memory)
                std::memset(memory, 0xdd, *(static_cast<size_t *>(memory) - 1));
        };
    }
};

// Other threads may create and destroy pools, and reset other queries of the
// same pool, while one thread resets and reads its own queries.
void thread_checks(Device &device)
{
    section("other-threads");
    constexpr uint32_t n = 64;
    VkQueryPool pool = device.query_pool(n);
    device.ResetQueryPoolEXT(device.handle, pool, 0, n);
    VkCommandBuffer fill = device.record([&](VkCommandBuffer cb) {
        device.scopes(cb, pool, 0, n);
    });
    device.submit(fill);
    Quarantine quarantine;
    std::atomic<unsigned> create_failures{0}, churning{3}, wrong{0}, own{0};
    // Newer pools come first in the driver's list, so every reset of the old
    // pool walks past the ones being destroyed.
    std::vector<std::thread> churn;
    for (unsigned t = 0; t < 3; ++t)
        churn.emplace_back([&] {
            VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            info.queryType = VK_QUERY_TYPE_OCCLUSION;
            info.queryCount = 1;
            for (unsigned i = 0; i < 20000; ++i) {
                VkQueryPool other = VK_NULL_HANDLE;
                if (device.CreateQueryPool(device.handle, &info, &quarantine.callbacks,
                        &other) != VK_SUCCESS) {
                    ++create_failures;
                    break;
                }
                device.DestroyQueryPool(device.handle, other, &quarantine.callbacks);
            }
            --churning;
        });
    std::thread upper([&] {
        for (unsigned i = 0; churning; ++i)
            device.ResetQueryPoolEXT(device.handle, pool, n / 2 + i % (n / 2), 1);
    });
    // The lower half belongs to this thread: reset one query, read it back.
    for (unsigned i = 0; churning || i < n / 2; ++i, ++own) {
        const uint32_t query = i % (n / 2);
        device.ResetQueryPoolEXT(device.handle, pool, query, 1);
        uint64_t data[2] = {poison, poison};
        const VkResult result = device.GetQueryPoolResults(device.handle, pool, query, 1,
            sizeof(data), data, sizeof(data),
            VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        if (result != VK_NOT_READY || data[0] != poison || data[1] != 0) ++wrong;
    }
    upper.join();
    for (auto &thread : churn) thread.join();
    say("own-thread-reset-and-read=%u wrong=%u\n", own.load(), wrong.load());
    CHECK(wrong == 0 && create_failures == 0);
    device.ResetQueryPoolEXT(device.handle, pool, n / 2, n / 2);
    CHECK(all_are(states(device, pool, 0, n), State::unavailable));
    device.DestroyQueryPool(device.handle, pool, nullptr);
    section_end();
}

#ifdef OSVGPU_WDDM_FIXTURE
// INVALID usage, in the fixture only: the driver changes nothing, and it does
// not enable a feature without its extension. No claim rests on this.
void invalid_usage_checks(const Instance &instance, Device &device)
{
    section("fixture-invalid-usage");
    VkPhysicalDeviceHostQueryResetFeatures request{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES, nullptr, VK_TRUE};
    VkDevice refused = VK_NULL_HANDLE;
    CHECK(try_create_device(instance, false, &request, nullptr, &refused) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !refused);
    VkQueryPool pool = device.query_pool(4);
    device.ResetQueryPoolEXT(device.handle, pool, 0, 4);
    device.submit(device.record([&](VkCommandBuffer cb) {
        device.scopes(cb, pool, 0, 4);
    }));
    device.ResetQueryPoolEXT(device.handle, pool, 4, 0);
    device.ResetQueryPoolEXT(device.handle, pool, 2, 3);
    device.ResetQueryPoolEXT(device.handle, pool, 1, UINT32_MAX);
    device.ResetQueryPoolEXT(device.handle, pool, UINT32_MAX, 2);
    device.ResetQueryPoolEXT(device.handle, VK_NULL_HANDLE, 0, 1);
    CHECK(all_are(states(device, pool, 0, 4), State::available));
    device.DestroyQueryPool(device.handle, pool, nullptr);
    device.ResetQueryPoolEXT(device.handle, pool, 0, 4); // a destroyed pool
    section_end();
}
#endif

// The command resolved through vkGetInstanceProcAddr works too (on the loader
// path this is the loader's own trampoline).
void instance_pointer_checks(const Instance &instance)
{
    section("instance-pointer");
    VkPhysicalDeviceHostQueryResetFeatures on{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES, nullptr, VK_TRUE};
    Device device = open_device(instance, &on);
    device.ResetQueryPoolEXT = instance.get<PFN_vkResetQueryPoolEXT>("vkResetQueryPoolEXT");
    NEED(device.ResetQueryPoolEXT);
    smoke(device);
    close_device(device);
    section_end();
}

// A device extension whose instance dependency was not enabled is unsupported:
// not listed, not enableable and not resolved. Natively only the listing and the
// lookups are judged.
void without_dependency_checks(bool direct)
{
    section("without-dependency");
    Instance instance = open_instance(direct, false);
    bool listed = false;
    for (const auto &item : extension_list(instance))
        listed |= !std::strcmp(item.extensionName, VK_EXT_HOST_QUERY_RESET_EXTENSION_NAME);
    CHECK(!listed);
    VkDevice device = VK_NULL_HANDLE;
#ifdef OSVGPU_WDDM_FIXTURE
    // Enabling it here is invalid usage; the driver's refusal is judged against
    // the fixture only.
    CHECK(try_create_device(instance, true, nullptr, nullptr, &device) ==
        VK_ERROR_EXTENSION_NOT_PRESENT);
    CHECK(device == VK_NULL_HANDLE);
#endif
    NEED(try_create_device(instance, false, nullptr, nullptr, &device) == VK_SUCCESS);
    IGET(instance, GetDeviceProcAddr);
    CHECK(!GetDeviceProcAddr(device, "vkResetQueryPoolEXT"));
    cast<PFN_vkDestroyDevice>(GetDeviceProcAddr(device, "vkDestroyDevice"))(device, nullptr);
    // The loader answers instance lookups of device commands with trampolines
    // of its own; the driver's answer is judged.
    if (direct) CHECK(!icd_gipa(instance.handle, "vkResetQueryPoolEXT"));
    close_instance(instance);
    say("path=%s without-dependency listed=%d\n", direct ? "direct" : "loader", listed);
    section_end();
}

void run_path(bool direct)
{
    without_dependency_checks(direct);
    say("path=%s begin\n", direct ? "direct" : "loader");
    Instance instance = open_instance(direct);
    {
        IGET(instance, GetPhysicalDeviceProperties);
        IGET(instance, GetPhysicalDeviceQueueFamilyProperties);
        VkPhysicalDeviceProperties properties{};
        GetPhysicalDeviceProperties(instance.physical, &properties);
        uint32_t families = 4;
        VkQueueFamilyProperties family[4] = {};
        GetPhysicalDeviceQueueFamilyProperties(instance.physical, &families, family);
        say("device=\"%s\" api=%u.%u queue-families=%u family0-flags=0x%x\n",
            properties.deviceName, VK_API_VERSION_MAJOR(properties.apiVersion),
            VK_API_VERSION_MINOR(properties.apiVersion), families, family[0].queueFlags);
        NEED(properties.apiVersion == VK_API_VERSION_1_0 && families == 1);
        // A graphics miniport may offer compute on the same family as well.
        NEED((family[0].queueFlags & (transfer_only ? ~VkQueueFlags{0} :
                ~VkQueueFlags{VK_QUEUE_COMPUTE_BIT})) ==
            (transfer_only ? VkQueueFlags{VK_QUEUE_TRANSFER_BIT} :
            VkQueueFlags{VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_TRANSFER_BIT}));
    }
    enumeration_checks(instance);
    feature_checks(instance);
    dispatch_checks(instance);
    if (transfer_only) {
        refusal_checks(instance);
    } else {
        creation_checks(instance);
        VkPhysicalDeviceHostQueryResetFeatures on{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES, nullptr, VK_TRUE};
        Device device = open_device(instance, &on);
        fresh_pool_checks(device);
        range_checks(device);
        pool_isolation_checks(device);
        wait_checks(device);
        other_pool_checks(device);
        thread_checks(device);
#ifdef OSVGPU_WDDM_FIXTURE
        invalid_usage_checks(instance, device);
#endif
        close_device(device);
        instance_pointer_checks(instance);
    }
    close_instance(instance);
}

} // namespace

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef OSVGPU_WDDM_FIXTURE
    transfer_only = argc == 2 && !std::strcmp(argv[1], "transfer-only");
    say("mode=offline-fixture adapter=%s\n", transfer_only ? "transfer" : "graphics");
    icd_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(vk_icdGetInstanceProcAddr);
    icd_physical_proc = vk_icdGetPhysicalDeviceProcAddr;
    loader_gipa = icd_gipa;
    run_path(true);
#else
    installed_driver = argc == 4 && !std::strcmp(argv[2], "installed");
    if (installed_driver) {
        // The loader selects the installed driver; there are no direct entry
        // points to judge.
        transfer_only = !std::strcmp(argv[1], "transfer");
        say("mode=native-installed adapter=%s\n", argv[1]);
        const HMODULE loader = LoadLibraryA(argv[3]);
        if (!loader) { say("cannot load the loader: %lu\n", GetLastError()); return 2; }
        const FARPROC raw = GetProcAddress(loader, "vkGetInstanceProcAddr");
        if (!raw) { say("missing exports\n"); return 2; }
        std::memcpy(&loader_gipa, &raw, sizeof(raw));
        run_path(false);
        finish();
    }
    if (argc != 4 || (std::strcmp(argv[1], "graphics") && std::strcmp(argv[1], "transfer"))) {
        std::fprintf(stderr, "usage: %s graphics|transfer <vulkan-1.dll> <icd.dll>\n"
            "       %s graphics|transfer installed <vulkan-1.dll>\n", argv[0], argv[0]);
        return 2;
    }
    transfer_only = !std::strcmp(argv[1], "transfer");
    say("mode=native adapter=%s\n", argv[1]);
    const HMODULE icd = LoadLibraryA(argv[3]);
    const HMODULE loader = LoadLibraryA(argv[2]);
    if (!icd || !loader) { say("cannot load the ICD or the loader: %lu\n", GetLastError()); return 2; }
    const auto export_of = [](HMODULE module, const char *name) {
        FARPROC raw = GetProcAddress(module, name);
        PFN_vkVoidFunction typed = nullptr;
        static_assert(sizeof(typed) == sizeof(raw), "function pointer size");
        std::memcpy(&typed, &raw, sizeof(typed));
        return typed;
    };
    icd_gipa = cast<PFN_vkGetInstanceProcAddr>(export_of(icd, "vk_icdGetInstanceProcAddr"));
    icd_physical_proc = cast<decltype(icd_physical_proc)>(
        export_of(icd, "vk_icdGetPhysicalDeviceProcAddr"));
    loader_gipa = cast<PFN_vkGetInstanceProcAddr>(export_of(loader, "vkGetInstanceProcAddr"));
    if (!icd_gipa || !icd_physical_proc || !loader_gipa) { say("missing exports\n"); return 2; }
    run_path(false);
    run_path(true);
#endif
    finish();
}
