// SPDX-License-Identifier: MIT
//
// VK_EXT_private_data, VK_KHR_deferred_host_operations, and the command names
// that must not resolve on this Vulkan 1.0, transfer-only device.
//
//   test_vulkan_host_objects.exe native <vulkan-1.dll> <icd.dll>
//   test_vulkan_host_objects_fixture.exe
//
// "native" needs a real OSVGPU adapter and gives the loader the ICD with
// VK_LUNARG_direct_driver_loading in exclusive mode. The command behaviour is
// driven through the loader; the name lookups are also made on the ICD's own
// entry points. The fixture links the ICD with controlled WDDM callbacks.
//
// It expects the device to report Vulkan 1.0 with one queue family: transfer
// only (the released miniport, and the fixture) or graphics. Only objects that
// may be created on a transfer-only device are created here (so no events,
// samplers, views, render passes or query pools).
//
// Every assertion names the command it exercises. The final table lists the
// assertion and failure counts per command.
#define VK_USE_PLATFORM_WIN32_KHR
#ifdef OSVGPU_WDDM_FIXTURE
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <dxgi1_2.h>
#include <d3d10.h>
#include <winternl.h>
#include <ntstatus.h>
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
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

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
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(
    VkInstance, const osvgpu_vulkan_discovery_backend *);
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetPhysicalDeviceProcAddr(
    VkInstance, const char *);
#endif

namespace {

HANDLE trace_file = INVALID_HANDLE_VALUE;

__attribute__((format(printf, 1, 2))) void say(const char *format, ...)
{
    char line[1024];
    va_list arguments;
    va_start(arguments, format);
    const int length = std::vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    if (length <= 0) return;
    std::fputs(line, stdout);
    std::fflush(stdout);
    if (trace_file != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        const DWORD bytes = static_cast<DWORD>(std::strlen(line));
        WriteFile(trace_file, line, bytes, &written, nullptr);
    }
}

struct Tally { unsigned checks = 0, failed = 0; };
std::map<std::string, Tally> tallies;
unsigned total_failures = 0;
// The tallies are plain data that only the main thread may touch. Workers count
// into atomics, and the main thread tallies those after joining them. A check
// made on another thread is counted here, left out of the tallies and fails the
// run, so that a worker never changes them or ends the run.
const DWORD tally_thread = GetCurrentThreadId();
std::atomic<unsigned> off_thread_checks{0};

bool check(const char *command, bool ok, const char *what, int line)
{
    if (GetCurrentThreadId() != tally_thread) {
        ++off_thread_checks;
        return true;
    }
    Tally &t = tallies[command];
    ++t.checks;
    if (!ok) {
        ++t.failed;
        // A broken driver can fail the same check thousands of times.
        if (t.failed <= 12) say("FAIL command=%s line=%d: %s\n", command, line, what);
        ++total_failures;
    }
    return ok;
}
#define CHECK(command, condition) check(command, !!(condition), #condition, __LINE__)
#define NEED(command, condition) \
    do { if (!CHECK(command, condition)) finish(); } while (0)

[[noreturn]] void finish()
{
    for (const auto &item : tallies)
        say("command=%s checks=%u failed=%u result=%s\n", item.first.c_str(),
            item.second.checks, item.second.failed, item.second.failed ? "FAIL" : "pass");
    const unsigned off_thread = off_thread_checks;
    if (off_thread) ++total_failures;
    say("tally off-thread-checks=%u result=%s\n", off_thread, off_thread ? "FAIL" : "pass");
    say("summary commands=%u failures=%u result=%s\n",
        static_cast<unsigned>(tallies.size()), total_failures,
        total_failures ? "FAIL" : "pass");
    std::fflush(stdout);
    // Skip DLL unload: a failed run can leave driver objects live.
    TerminateProcess(GetCurrentProcess(), total_failures ? 1u : 0u);
    std::abort();
}

void section(const char *name) { say("section=%s\n", name); }

// Thread-safe allocation callbacks that count live blocks and can fail the
// n-th following allocation. With "recycle", a freed block is handed to the
// next request of the same size, so an object created after a destroy gets the
// same address, and with it the same handle value.
struct Allocator {
    struct Header { size_t size, offset; };
    std::mutex lock;
    std::map<size_t, std::vector<void *>> cache;
    std::atomic<long> live{0}, total{0}, requests{0}, fail_after{-1};
    bool recycle = false;
    VkAllocationCallbacks callbacks{};
    explicit Allocator(bool reuse = false) : recycle(reuse)
    {
        callbacks.pUserData = this;
        callbacks.pfnAllocation = allocate;
        callbacks.pfnReallocation = reallocate;
        callbacks.pfnFree = release;
    }
    ~Allocator()
    {
        for (auto &list : cache)
            for (void *p : list.second) _aligned_free(raw(p));
    }
    static Header *header(void *p) { return static_cast<Header *>(p) - 1; }
    static void *raw(void *p) { return static_cast<char *>(p) - header(p)->offset; }
    bool should_fail()
    {
        long current = fail_after.load();
        if (current < 0) return false;
        if (current == 0) return true;
        fail_after.store(current - 1);
        return false;
    }
    static void *VKAPI_CALL allocate(void *user, size_t size, size_t alignment,
        VkSystemAllocationScope)
    {
        auto *self = static_cast<Allocator *>(user);
        ++self->requests;
        if (self->should_fail()) return nullptr;
        std::lock_guard<std::mutex> guard(self->lock);
        if (self->recycle) {
            auto &list = self->cache[size];
            if (!list.empty()) {
                void *p = list.back();
                list.pop_back();
                ++self->live;
                ++self->total;
                return p;
            }
        }
        const size_t align = alignment < 64 ? 64 : alignment;
        char *block = static_cast<char *>(_aligned_malloc(size + align, align));
        if (!block) return nullptr;
        void *p = block + align;
        header(p)->size = size;
        header(p)->offset = align;
        ++self->live;
        ++self->total;
        return p;
    }
    static void *VKAPI_CALL reallocate(void *user, void *original, size_t size,
        size_t alignment, VkSystemAllocationScope scope)
    {
        if (!original) return allocate(user, size, alignment, scope);
        if (!size) { release(user, original); return nullptr; }
        void *p = allocate(user, size, alignment, scope);
        if (!p) return nullptr;
        std::memcpy(p, original, header(original)->size < size ? header(original)->size : size);
        release(user, original);
        return p;
    }
    static void VKAPI_CALL release(void *user, void *p)
    {
        if (!p) return;
        auto *self = static_cast<Allocator *>(user);
        std::lock_guard<std::mutex> guard(self->lock);
        --self->live;
        // Poison the contents: a stale read is visible.
        std::memset(p, 0xdd, header(p)->size);
        if (self->recycle) self->cache[header(p)->size].push_back(p);
        else _aligned_free(raw(p));
    }
};

PFN_vkGetInstanceProcAddr app_gipa; // the loader, or the ICD in the fixture
PFN_vkGetInstanceProcAddr icd_gipa;
PFN_vkVoidFunction (VKAPI_CALL *icd_physical_proc)(VkInstance, const char *);
bool through_loader = false;

template <class T> T cast(PFN_vkVoidFunction raw)
{
    T typed = nullptr;
    static_assert(sizeof(typed) == sizeof(raw), "function pointer size");
    std::memcpy(&typed, &raw, sizeof(typed));
    return typed;
}

template <class T> uint64_t handle_of(T handle)
{
    static_assert(sizeof(handle) == sizeof(uint64_t), "64-bit handles");
    uint64_t value = 0;
    std::memcpy(&value, &handle, sizeof(value));
    return value;
}
template <class T> T as(uint64_t value)
{
    T handle{};
    static_assert(sizeof(handle) == sizeof(uint64_t), "64-bit handles");
    std::memcpy(&handle, &value, sizeof(value));
    return handle;
}

using Names = std::vector<const char *>;

struct Instance {
    PFN_vkGetInstanceProcAddr gipa = nullptr;
    VkInstance handle = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    template <class T> T get(const char *name) const { return cast<T>(gipa(handle, name)); }
};

#define IGET(instance, name) auto name = (instance).get<PFN_vk##name>("vk" #name)

VkResult try_create_instance(bool direct, const Names &requested, VkInstance *out)
{
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_0;
    VkDirectDriverLoadingInfoLUNARG driver{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    driver.pfnGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddrLUNARG>(
        reinterpret_cast<void *>(icd_gipa));
    VkDirectDriverLoadingListLUNARG list{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
    list.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
    list.driverCount = 1;
    list.pDrivers = &driver;
    Names extensions = requested;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &app;
    const bool load = through_loader && !direct;
    if (load) {
        extensions.push_back(VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME);
        info.pNext = &list;
    }
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    const auto gipa = load ? app_gipa : icd_gipa;
    return cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"))(
        &info, nullptr, out);
}

// "direct" bypasses the loader and talks to the ICD's own entry points.
Instance open_instance(bool direct, const Names &extensions)
{
    Instance out;
    out.gipa = through_loader && !direct ? app_gipa : icd_gipa;
    const VkResult result = try_create_instance(direct, extensions, &out.handle);
    if (result != VK_SUCCESS) say("vkCreateInstance returned %d\n", result);
    NEED("setup", result == VK_SUCCESS && out.handle);
#ifdef OSVGPU_WDDM_FIXTURE
    static const osvgpu_vulkan_discovery_backend backend{nullptr, fixture::adapter_at,
        fixture::probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(out.handle, &backend);
#endif
    IGET(out, EnumeratePhysicalDevices);
    uint32_t count = 1;
    NEED("setup", EnumeratePhysicalDevices &&
        EnumeratePhysicalDevices(out.handle, &count, &out.physical) == VK_SUCCESS &&
        count == 1 && out.physical);
    return out;
}

void close_instance(Instance &instance)
{
    IGET(instance, DestroyInstance);
    DestroyInstance(instance.handle, nullptr);
    instance.handle = VK_NULL_HANDLE;
}

std::vector<VkExtensionProperties> device_extensions(const Instance &instance)
{
    IGET(instance, EnumerateDeviceExtensionProperties);
    uint32_t count = 0;
    NEED("setup", EnumerateDeviceExtensionProperties(instance.physical, nullptr, &count,
        nullptr) == VK_SUCCESS && count);
    std::vector<VkExtensionProperties> list(count);
    NEED("setup", EnumerateDeviceExtensionProperties(instance.physical, nullptr, &count,
        list.data()) == VK_SUCCESS);
    return list;
}

uint32_t spec_version(const std::vector<VkExtensionProperties> &list, const char *name)
{
    for (const auto &item : list)
        if (!std::strcmp(item.extensionName, name)) return item.specVersion;
    return 0;
}

VkResult try_create_device(const Instance &instance, const Names &extensions,
    const void *chain, const VkAllocationCallbacks *allocator, VkDevice *out)
{
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.pNext = chain;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    IGET(instance, CreateDevice);
    return CreateDevice(instance.physical, &info, allocator, out);
}

#define DEVICE_FUNCTIONS(X) \
    X(DestroyDevice) X(GetDeviceQueue) X(CreateFence) X(DestroyFence) X(GetFenceStatus) \
    X(CreateSemaphore) X(DestroySemaphore) X(CreateCommandPool) X(DestroyCommandPool) \
    X(AllocateCommandBuffers) X(FreeCommandBuffers) X(CreateBuffer) X(DestroyBuffer) \
    X(AllocateMemory) X(FreeMemory) X(CreateImage) X(DestroyImage) \
    X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) X(CreatePipelineLayout) \
    X(DestroyPipelineLayout) X(CreateDescriptorPool) X(DestroyDescriptorPool) \
    X(ResetDescriptorPool) X(AllocateDescriptorSets) X(FreeDescriptorSets) \
    X(CreatePipelineCache) X(DestroyPipelineCache)
#define EXTENSION_FUNCTIONS(X) \
    X(CreatePrivateDataSlotEXT) X(DestroyPrivateDataSlotEXT) X(SetPrivateDataEXT) \
    X(GetPrivateDataEXT) X(CreateDeferredOperationKHR) X(DestroyDeferredOperationKHR) \
    X(GetDeferredOperationMaxConcurrencyKHR) X(GetDeferredOperationResultKHR) \
    X(DeferredOperationJoinKHR) X(CreateDescriptorUpdateTemplateKHR) \
    X(DestroyDescriptorUpdateTemplateKHR)

struct Device {
    VkDevice handle = VK_NULL_HANDLE;
    PFN_vkGetDeviceProcAddr gdpa = nullptr;
#define MEMBER(name) PFN_vk##name name = nullptr;
    DEVICE_FUNCTIONS(MEMBER)
    EXTENSION_FUNCTIONS(MEMBER)
#undef MEMBER
    template <class T> T get(const char *name) const { return cast<T>(gdpa(handle, name)); }
};

// "reservations" is the rest of the device create chain. Without any, every
// slot is allocated on demand.
Device open_device(const Instance &instance, const VkAllocationCallbacks *allocator,
    const VkDevicePrivateDataCreateInfo *reservations = nullptr)
{
    VkPhysicalDevicePrivateDataFeatures feature{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIVATE_DATA_FEATURES};
    feature.pNext = const_cast<VkDevicePrivateDataCreateInfo *>(reservations);
    feature.privateData = VK_TRUE;
    Device device;
    // The driver creates images only with VK_KHR_maintenance1 enabled.
    const VkResult result = try_create_device(instance,
        {VK_EXT_PRIVATE_DATA_EXTENSION_NAME, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
            VK_KHR_DESCRIPTOR_UPDATE_TEMPLATE_EXTENSION_NAME, VK_KHR_MAINTENANCE1_EXTENSION_NAME},
        &feature, allocator, &device.handle);
    if (result != VK_SUCCESS) say("vkCreateDevice returned %d\n", result);
    NEED("vkCreatePrivateDataSlotEXT", result == VK_SUCCESS && device.handle);
    IGET(instance, GetDeviceProcAddr);
    device.gdpa = GetDeviceProcAddr;
#define LOAD(name) device.name = device.get<PFN_vk##name>("vk" #name); \
    NEED("vk" #name, device.name);
    DEVICE_FUNCTIONS(LOAD)
    EXTENSION_FUNCTIONS(LOAD)
#undef LOAD
    return device;
}

void feature_and_extension_checks(const Instance &instance)
{
    section("features-and-extensions");
    const char *name = "vkCreatePrivateDataSlotEXT";
    const auto list = device_extensions(instance);
    for (const auto &item : list)
        say("device-extension %s %u\n", item.extensionName, item.specVersion);
    CHECK(name, spec_version(list, VK_EXT_PRIVATE_DATA_EXTENSION_NAME) == 1);
    CHECK("vkCreateDeferredOperationKHR",
        spec_version(list, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME) == 4);

    IGET(instance, GetPhysicalDeviceFeatures2KHR);
    NEED(name, GetPhysicalDeviceFeatures2KHR);
    VkPhysicalDevicePrivateDataFeatures feature{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIVATE_DATA_FEATURES};
    feature.privateData = 0x5a5a5a5a;
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &feature};
    GetPhysicalDeviceFeatures2KHR(instance.physical, &features);
    CHECK(name, feature.privateData == VK_TRUE);
    CHECK(name, feature.pNext == nullptr &&
        feature.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIVATE_DATA_FEATURES);

    // The extension without its feature, and the feature chained inside
    // VkPhysicalDeviceFeatures2, both create a device.
    for (VkBool32 enabled : {VK_FALSE, VK_TRUE}) {
        feature.privateData = enabled;
        std::memset(&features.features, 0, sizeof(features.features));
        VkDevice device = VK_NULL_HANDLE;
        CHECK(name, try_create_device(instance, {VK_EXT_PRIVATE_DATA_EXTENSION_NAME},
            &features, nullptr, &device) == VK_SUCCESS && device);
        if (device) {
            IGET(instance, GetDeviceProcAddr);
            cast<PFN_vkDestroyDevice>(GetDeviceProcAddr(device, "vkDestroyDevice"))(
                device, nullptr);
        }
    }

    // Each extension's names resolve only when that extension is enabled.
    struct Group { const char *extension; Names names; };
    const Group groups[] = {
        {VK_EXT_PRIVATE_DATA_EXTENSION_NAME, {"vkCreatePrivateDataSlotEXT",
            "vkDestroyPrivateDataSlotEXT", "vkSetPrivateDataEXT", "vkGetPrivateDataEXT"}},
        {VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME, {"vkCreateDeferredOperationKHR",
            "vkDestroyDeferredOperationKHR", "vkGetDeferredOperationMaxConcurrencyKHR",
            "vkGetDeferredOperationResultKHR", "vkDeferredOperationJoinKHR"}}};
    for (int enabled = -1; enabled < 2; ++enabled) {
        VkDevice device = VK_NULL_HANDLE;
        NEED(name, try_create_device(instance,
            enabled < 0 ? Names{} : Names{groups[enabled].extension}, nullptr, nullptr,
            &device) == VK_SUCCESS);
        IGET(instance, GetDeviceProcAddr);
        for (int group = 0; group < 2; ++group)
            for (const char *command : groups[group].names)
                CHECK(command, (GetDeviceProcAddr(device, command) != nullptr) ==
                    (group == enabled));
        cast<PFN_vkDestroyDevice>(GetDeviceProcAddr(device, "vkDestroyDevice"))(device, nullptr);
    }
}

constexpr const char *create_name = "vkCreatePrivateDataSlotEXT";
constexpr const char *destroy_name = "vkDestroyPrivateDataSlotEXT";
constexpr const char *set_name = "vkSetPrivateDataEXT";
constexpr const char *get_name = "vkGetPrivateDataEXT";

// Checks nothing, so any thread may call it.
VkResult try_make_slot(const Device &device, const VkAllocationCallbacks *allocator,
    VkPrivateDataSlot *out)
{
    VkPrivateDataSlotCreateInfo info{VK_STRUCTURE_TYPE_PRIVATE_DATA_SLOT_CREATE_INFO};
    return device.CreatePrivateDataSlotEXT(device.handle, &info, allocator, out);
}

// Main thread only.
VkPrivateDataSlot make_slot(const Device &device, const VkAllocationCallbacks *allocator)
{
    VkPrivateDataSlot slot = VK_NULL_HANDLE;
    NEED(create_name, try_make_slot(device, allocator, &slot) == VK_SUCCESS && slot);
    return slot;
}

// Reads with a poisoned output, so a driver that writes nothing is seen.
uint64_t read_data(const Device &device, VkObjectType type, uint64_t handle,
    VkPrivateDataSlot slot)
{
    uint64_t value = 0xa5a5a5a5a5a5a5a5ull;
    device.GetPrivateDataEXT(device.handle, type, handle, slot, &value);
    return value;
}

VkResult write_data(const Device &device, VkObjectType type, uint64_t handle,
    VkPrivateDataSlot slot, uint64_t value)
{
    return device.SetPrivateDataEXT(device.handle, type, handle, slot, value);
}

// Parents of the objects under test. Their allocator recycles blocks.
struct Parents {
    const Device &device;
    Allocator allocator{true};
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
    VkCommandPool command_pool = VK_NULL_HANDLE;
    VkDescriptorPool descriptor_pool = VK_NULL_HANDLE;

    VkDescriptorSetLayout make_set_layout(const VkAllocationCallbacks *callbacks)
    {
        VkDescriptorSetLayoutBinding binding{};
        binding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        binding.descriptorCount = 1;
        binding.stageFlags = VK_SHADER_STAGE_ALL;
        VkDescriptorSetLayoutCreateInfo info{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        info.bindingCount = 1;
        info.pBindings = &binding;
        VkDescriptorSetLayout layout = VK_NULL_HANDLE;
        NEED(get_name, device.CreateDescriptorSetLayout(device.handle, &info, callbacks,
            &layout) == VK_SUCCESS);
        return layout;
    }
    VkCommandPool make_command_pool(const VkAllocationCallbacks *callbacks)
    {
        VkCommandPoolCreateInfo info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        VkCommandPool pool = VK_NULL_HANDLE;
        NEED(get_name, device.CreateCommandPool(device.handle, &info, callbacks,
            &pool) == VK_SUCCESS);
        return pool;
    }
    VkDescriptorPool make_descriptor_pool(const VkAllocationCallbacks *callbacks)
    {
        const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4};
        VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        info.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        info.maxSets = 4;
        info.poolSizeCount = 1;
        info.pPoolSizes = &size;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        NEED(get_name, device.CreateDescriptorPool(device.handle, &info, callbacks,
            &pool) == VK_SUCCESS);
        return pool;
    }
    VkCommandBuffer make_command_buffer(VkCommandPool pool, VkCommandBufferLevel level)
    {
        VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        info.commandPool = pool;
        info.level = level;
        info.commandBufferCount = 1;
        VkCommandBuffer buffer = VK_NULL_HANDLE;
        NEED(get_name, device.AllocateCommandBuffers(device.handle, &info, &buffer) ==
            VK_SUCCESS);
        return buffer;
    }
    VkDescriptorSet make_set(VkDescriptorPool pool)
    {
        VkDescriptorSetAllocateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        info.descriptorPool = pool;
        info.descriptorSetCount = 1;
        info.pSetLayouts = &set_layout;
        VkDescriptorSet set = VK_NULL_HANDLE;
        NEED(get_name, device.AllocateDescriptorSets(device.handle, &info, &set) == VK_SUCCESS);
        return set;
    }

    explicit Parents(const Device &owner) : device(owner)
    {
        set_layout = make_set_layout(&allocator.callbacks);
        VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        NEED(get_name, device.CreatePipelineLayout(device.handle, &layout,
            &allocator.callbacks, &pipeline_layout) == VK_SUCCESS);
        command_pool = make_command_pool(&allocator.callbacks);
        descriptor_pool = make_descriptor_pool(&allocator.callbacks);
    }
    void close()
    {
        device.DestroyDescriptorPool(device.handle, descriptor_pool, &allocator.callbacks);
        device.DestroyCommandPool(device.handle, command_pool, &allocator.callbacks);
        device.DestroyPipelineLayout(device.handle, pipeline_layout, &allocator.callbacks);
        device.DestroyDescriptorSetLayout(device.handle, set_layout, &allocator.callbacks);
        CHECK(destroy_name, allocator.live == 0);
    }
};

// One way an object's handle stops being valid.
struct Kind {
    const char *name;
    VkObjectType type;
    std::function<uint64_t(Allocator &)> create;
    std::function<void(uint64_t, Allocator &)> destroy;
};

std::vector<Kind> object_kinds(Parents &parents)
{
    const Device &device = parents.device;
    const VkDevice d = device.handle;
    std::vector<Kind> kinds;
#define SIMPLE(label, object_type, Type, Create, Destroy, ...) \
    kinds.push_back({label, object_type, \
        [&device, &parents, d](Allocator &a) { \
            (void)parents; (void)device; \
            __VA_ARGS__ \
            Type object = VK_NULL_HANDLE; \
            NEED(get_name, device.Create(d, &info, &a.callbacks, &object) == VK_SUCCESS); \
            return handle_of(object); }, \
        [&device, d](uint64_t object, Allocator &a) { \
            device.Destroy(d, as<Type>(object), &a.callbacks); }})

    SIMPLE("fence", VK_OBJECT_TYPE_FENCE, VkFence, CreateFence, DestroyFence,
        VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};);
    SIMPLE("semaphore", VK_OBJECT_TYPE_SEMAPHORE, VkSemaphore, CreateSemaphore,
        DestroySemaphore, VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};);
    SIMPLE("command-pool", VK_OBJECT_TYPE_COMMAND_POOL, VkCommandPool, CreateCommandPool,
        DestroyCommandPool,
        VkCommandPoolCreateInfo info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};);
    SIMPLE("buffer", VK_OBJECT_TYPE_BUFFER, VkBuffer, CreateBuffer, DestroyBuffer,
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = 4096;
        info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;);
    SIMPLE("image", VK_OBJECT_TYPE_IMAGE, VkImage, CreateImage, DestroyImage,
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = VK_FORMAT_R8_UNORM;
        info.extent = {16, 16, 1};
        info.mipLevels = 1;
        info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_LINEAR;
        info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;);
    SIMPLE("pipeline-layout", VK_OBJECT_TYPE_PIPELINE_LAYOUT, VkPipelineLayout,
        CreatePipelineLayout, DestroyPipelineLayout,
        VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};);
    SIMPLE("pipeline-cache", VK_OBJECT_TYPE_PIPELINE_CACHE, VkPipelineCache,
        CreatePipelineCache, DestroyPipelineCache,
        VkPipelineCacheCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};);
    SIMPLE("descriptor-pool", VK_OBJECT_TYPE_DESCRIPTOR_POOL, VkDescriptorPool,
        CreateDescriptorPool, DestroyDescriptorPool,
        const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1};
        VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        info.maxSets = 1;
        info.poolSizeCount = 1;
        info.pPoolSizes = &size;);
    kinds.push_back({"descriptor-set-layout", VK_OBJECT_TYPE_DESCRIPTOR_SET_LAYOUT,
        [&parents](Allocator &a) { return handle_of(parents.make_set_layout(&a.callbacks)); },
        [&device, d](uint64_t object, Allocator &a) {
            device.DestroyDescriptorSetLayout(d, as<VkDescriptorSetLayout>(object),
                &a.callbacks); }});
    kinds.push_back({"descriptor-update-template", VK_OBJECT_TYPE_DESCRIPTOR_UPDATE_TEMPLATE,
        [&device, &parents, d](Allocator &a) {
            const VkDescriptorUpdateTemplateEntry entry{0, 0, 1,
                VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 0, sizeof(VkDescriptorBufferInfo)};
            VkDescriptorUpdateTemplateCreateInfo info{
                VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO};
            info.descriptorUpdateEntryCount = 1;
            info.pDescriptorUpdateEntries = &entry;
            info.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET;
            info.descriptorSetLayout = parents.set_layout;
            VkDescriptorUpdateTemplate object = VK_NULL_HANDLE;
            NEED(get_name, device.CreateDescriptorUpdateTemplateKHR(d, &info, &a.callbacks,
                &object) == VK_SUCCESS);
            return handle_of(object); },
        [&device, d](uint64_t object, Allocator &a) {
            device.DestroyDescriptorUpdateTemplateKHR(d,
                as<VkDescriptorUpdateTemplate>(object), &a.callbacks); }});
    kinds.push_back({"device-memory", VK_OBJECT_TYPE_DEVICE_MEMORY,
        [&device, d](Allocator &a) {
            VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            info.allocationSize = 4096;
            VkDeviceMemory memory = VK_NULL_HANDLE;
            NEED(get_name, device.AllocateMemory(d, &info, &a.callbacks, &memory) ==
                VK_SUCCESS);
            return handle_of(memory); },
        [&device, d](uint64_t object, Allocator &a) {
            device.FreeMemory(d, as<VkDeviceMemory>(object), &a.callbacks); }});
    // Command buffers come from the parents' recycling pool allocator.
    for (auto level : {VK_COMMAND_BUFFER_LEVEL_PRIMARY, VK_COMMAND_BUFFER_LEVEL_SECONDARY})
        kinds.push_back({level == VK_COMMAND_BUFFER_LEVEL_PRIMARY ?
                "command-buffer-freed" : "secondary-command-buffer-freed",
            VK_OBJECT_TYPE_COMMAND_BUFFER,
            [&parents, level](Allocator &) {
                return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(
                    parents.make_command_buffer(parents.command_pool, level))); },
            [&device, &parents, d](uint64_t object, Allocator &) {
                VkCommandBuffer buffer = reinterpret_cast<VkCommandBuffer>(
                    static_cast<uintptr_t>(object));
                device.FreeCommandBuffers(d, parents.command_pool, 1, &buffer); }});
    // A command buffer released by destroying its pool.
    static VkCommandPool transient_pool = VK_NULL_HANDLE;
    kinds.push_back({"command-buffer-pool-destroyed", VK_OBJECT_TYPE_COMMAND_BUFFER,
        [&parents](Allocator &a) {
            transient_pool = parents.make_command_pool(&a.callbacks);
            return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(
                parents.make_command_buffer(transient_pool,
                    VK_COMMAND_BUFFER_LEVEL_PRIMARY))); },
        [&device, d](uint64_t, Allocator &a) {
            device.DestroyCommandPool(d, transient_pool, &a.callbacks); }});
    kinds.push_back({"descriptor-set-freed", VK_OBJECT_TYPE_DESCRIPTOR_SET,
        [&parents](Allocator &) { return handle_of(parents.make_set(parents.descriptor_pool)); },
        [&device, &parents, d](uint64_t object, Allocator &) {
            const VkDescriptorSet set = as<VkDescriptorSet>(object);
            NEED(get_name, device.FreeDescriptorSets(d, parents.descriptor_pool, 1, &set) ==
                VK_SUCCESS); }});
    kinds.push_back({"descriptor-set-pool-reset", VK_OBJECT_TYPE_DESCRIPTOR_SET,
        [&parents](Allocator &) { return handle_of(parents.make_set(parents.descriptor_pool)); },
        [&device, &parents, d](uint64_t, Allocator &) {
            NEED(get_name, device.ResetDescriptorPool(d, parents.descriptor_pool, 0) ==
                VK_SUCCESS); }});
    static VkDescriptorPool transient_descriptors = VK_NULL_HANDLE;
    kinds.push_back({"descriptor-set-pool-destroyed", VK_OBJECT_TYPE_DESCRIPTOR_SET,
        [&parents](Allocator &a) {
            transient_descriptors = parents.make_descriptor_pool(&a.callbacks);
            return handle_of(parents.make_set(transient_descriptors)); },
        [&device, d](uint64_t, Allocator &a) {
            device.DestroyDescriptorPool(d, transient_descriptors, &a.callbacks); }});
    kinds.push_back({"private-data-slot", VK_OBJECT_TYPE_PRIVATE_DATA_SLOT,
        [&device](Allocator &a) { return handle_of(make_slot(device, &a.callbacks)); },
        [&device, d](uint64_t object, Allocator &a) {
            device.DestroyPrivateDataSlotEXT(d, as<VkPrivateDataSlot>(object),
                &a.callbacks); }});
    kinds.push_back({"deferred-operation", VK_OBJECT_TYPE_DEFERRED_OPERATION_KHR,
        [&device, d](Allocator &a) {
            VkDeferredOperationKHR operation = VK_NULL_HANDLE;
            NEED(get_name, device.CreateDeferredOperationKHR(d, &a.callbacks, &operation) ==
                VK_SUCCESS);
            return handle_of(operation); },
        [&device, d](uint64_t object, Allocator &a) {
            device.DestroyDeferredOperationKHR(d, as<VkDeferredOperationKHR>(object),
                &a.callbacks); }});
#undef SIMPLE
    return kinds;
}

void slot_lifecycle_checks(const Device &device, Allocator &device_allocator)
{
    section("private-data-slots");
    VkPrivateDataSlotCreateInfo info{VK_STRUCTURE_TYPE_PRIVATE_DATA_SLOT_CREATE_INFO};
    Allocator allocator;
    allocator.fail_after = 0;
    VkPrivateDataSlot slot = as<VkPrivateDataSlot>(0x1111);
    CHECK(create_name, device.CreatePrivateDataSlotEXT(device.handle, &info,
        &allocator.callbacks, &slot) == VK_ERROR_OUT_OF_HOST_MEMORY);
    CHECK(create_name, slot == VK_NULL_HANDLE && allocator.live == 0);
    allocator.fail_after = -1;
    VkPrivateDataSlot first = make_slot(device, &allocator.callbacks);
    CHECK(create_name, allocator.live == 1);
    VkPrivateDataSlot second = make_slot(device, &allocator.callbacks);
    CHECK(create_name, first != second && allocator.live == 2);
    const long before = device_allocator.live;
    VkPrivateDataSlot unnamed = make_slot(device, nullptr);
    CHECK(create_name, unnamed != first && unnamed != second && allocator.live == 2);
    // Without callbacks of its own, the slot uses the device's.
    CHECK(create_name, device_allocator.live == before + 1);
    device.DestroyPrivateDataSlotEXT(device.handle, unnamed, nullptr);
    CHECK(destroy_name, device_allocator.live == before);
    device.DestroyPrivateDataSlotEXT(device.handle, VK_NULL_HANDLE, nullptr);
    device.DestroyPrivateDataSlotEXT(device.handle, VK_NULL_HANDLE, &allocator.callbacks);
    CHECK(destroy_name, allocator.live == 2);
    device.DestroyPrivateDataSlotEXT(device.handle, first, &allocator.callbacks);
    CHECK(destroy_name, allocator.live == 1);
    device.DestroyPrivateDataSlotEXT(device.handle, second, &allocator.callbacks);
    CHECK(destroy_name, allocator.live == 0);
}

VkPhysicalDevicePrivateDataFeatures enabled_private_data(const void *next)
{
    VkPhysicalDevicePrivateDataFeatures feature{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIVATE_DATA_FEATURES};
    feature.pNext = const_cast<void *>(next);
    feature.privateData = VK_TRUE;
    return feature;
}

VkDevicePrivateDataCreateInfo reservation(uint32_t count, const void *next)
{
    VkDevicePrivateDataCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_PRIVATE_DATA_CREATE_INFO};
    info.pNext = next;
    info.privateDataSlotRequestCount = count;
    return info;
}

void destroy_raw_device(const Instance &instance, VkDevice device)
{
    IGET(instance, GetDeviceProcAddr);
    cast<PFN_vkDestroyDevice>(GetDeviceProcAddr(device, "vkDestroyDevice"))(device, nullptr);
}

// Device create chains that a valid application may pass. The device group is
// the one vkEnumeratePhysicalDeviceGroupsKHR reports, which has one device.
void device_chain_checks()
{
    section("device-create-chain");
    const char *row = "device-create-chain";
    Instance instance = open_instance(false,
        {VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
            VK_KHR_DEVICE_GROUP_CREATION_EXTENSION_NAME});
    IGET(instance, EnumeratePhysicalDeviceGroupsKHR);
    NEED(row, EnumeratePhysicalDeviceGroupsKHR);
    uint32_t groups = 1;
    VkPhysicalDeviceGroupProperties found{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES};
    NEED(row, EnumeratePhysicalDeviceGroupsKHR(instance.handle, &groups, &found) ==
        VK_SUCCESS && groups == 1);
    NEED(row, found.physicalDeviceCount == 1 && found.physicalDevices[0] == instance.physical);

    // Both ways of naming the group, after two private data reservations.
    for (uint32_t members : {1u, 0u}) {
        VkDeviceGroupDeviceCreateInfo group{VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO};
        group.physicalDeviceCount = members;
        group.pPhysicalDevices = members ? &instance.physical : nullptr;
        const auto second = reservation(2, &group);
        const auto first = reservation(4, &second);
        const auto feature = enabled_private_data(&first);
        VkDevice device = VK_NULL_HANDLE;
        const VkResult result = try_create_device(instance,
            {VK_EXT_PRIVATE_DATA_EXTENSION_NAME}, &feature, nullptr, &device);
        say("device-create-chain group-members=%u result=%d\n", members, result);
        CHECK(row, result == VK_SUCCESS && device);
        if (device) {
            IGET(instance, GetDeviceProcAddr);
            CHECK(row, GetDeviceProcAddr(device, "vkCreatePrivateDataSlotEXT"));
            destroy_raw_device(instance, device);
        }
    }
    // A feature the device lacks is still refused behind the group.
    VkPhysicalDeviceFeatures2 wanted{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    wanted.features.geometryShader = VK_TRUE;
    VkDeviceGroupDeviceCreateInfo group{VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO,
        &wanted, 1, &instance.physical};
    VkDevice refused = VK_NULL_HANDLE;
    CHECK(row, try_create_device(instance, {}, &group, nullptr, &refused) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !refused);
    if (refused) destroy_raw_device(instance, refused);
    close_instance(instance);
}

// VkDevicePrivateDataCreateInfo. The driver sets aside the storage of the
// requested slots with the device, so a slot within the reservation needs no
// host memory: it is created while every allocation fails. Slots beyond it are
// allocated on demand.
void reservation_checks(const Instance &instance)
{
    section("private-data-reservation");
    // Neither request, nor the larger one, equals the sum.
    constexpr uint32_t reserved = 6;
    const auto second = reservation(2, nullptr);
    const auto first = reservation(4, &second);
    Allocator device_allocator, allocator;
    Device device = open_device(instance, &device_allocator.callbacks, &first);
    const uint64_t device_handle =
        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(device.handle));
    // Slots with an odd index have callbacks of their own.
    const auto callbacks = [&allocator](uint32_t index) -> const VkAllocationCallbacks * {
        return index % 2 ? &allocator.callbacks : nullptr;
    };
    const auto refuse = [&](bool on) {
        allocator.fail_after = device_allocator.fail_after = on ? 0 : -1;
    };
    VkPrivateDataSlot slots[reserved] = {};
    // Creates all of the reservation while nothing can be allocated.
    const auto fill = [&] {
        refuse(true);
        const long asked = allocator.requests + device_allocator.requests;
        uint32_t made = 0;
        for (uint32_t i = 0; i < reserved; ++i) {
            slots[i] = VK_NULL_HANDLE;
            const bool ok = try_make_slot(device, callbacks(i), &slots[i]) == VK_SUCCESS &&
                slots[i];
            CHECK(create_name, ok);
            made += ok;
            for (uint32_t j = 0; ok && j < i; ++j) CHECK(create_name, slots[i] != slots[j]);
        }
        CHECK(create_name, allocator.requests + device_allocator.requests == asked);
        say("private-data-reservation requested=4+2 created-without-memory=%u\n", made);
        return made == reserved;
    };
    const auto drain = [&] {
        for (uint32_t i = 0; i < reserved; ++i)
            if (slots[i]) device.DestroyPrivateDataSlotEXT(device.handle, slots[i], callbacks(i));
    };
    const auto fails_for_memory = [&](const VkAllocationCallbacks *used) {
        VkPrivateDataSlot slot = as<VkPrivateDataSlot>(0x3333);
        const VkResult result = try_make_slot(device, used, &slot);
        const bool ok = result == VK_ERROR_OUT_OF_HOST_MEMORY && slot == VK_NULL_HANDLE;
        if (result == VK_SUCCESS) device.DestroyPrivateDataSlotEXT(device.handle, slot, used);
        return ok;
    };

    if (fill()) {
        // The next slot is on demand: it asks its allocator for memory.
        const long own = allocator.requests, of_device = device_allocator.requests;
        CHECK(create_name, fails_for_memory(&allocator.callbacks));
        CHECK(create_name, allocator.requests == own + 1);
        CHECK(create_name, fails_for_memory(nullptr));
        CHECK(create_name, device_allocator.requests == of_device + 1);
        refuse(false);
        const long live = allocator.live;
        VkPrivateDataSlot extra = make_slot(device, &allocator.callbacks);
        CHECK(create_name, allocator.live == live + 1);

        // Reserved and on-demand slots hold separate values.
        for (uint32_t i = 0; i < reserved; ++i)
            CHECK(set_name, write_data(device, VK_OBJECT_TYPE_DEVICE, device_handle, slots[i],
                100 + i) == VK_SUCCESS);
        CHECK(set_name, write_data(device, VK_OBJECT_TYPE_DEVICE, device_handle, extra,
            200) == VK_SUCCESS);
        for (uint32_t i = 0; i < reserved; ++i)
            CHECK(get_name, read_data(device, VK_OBJECT_TYPE_DEVICE, device_handle,
                slots[i]) == 100 + i);
        CHECK(get_name, read_data(device, VK_OBJECT_TYPE_DEVICE, device_handle, extra) == 200);

        // A destroyed reserved slot goes back to the reservation. Its successor,
        // which may have the same handle, carries nothing over: no value in
        // it, and none stored for its handle in another slot.
        const VkPrivateDataSlot old = slots[1];
        CHECK(set_name, write_data(device, VK_OBJECT_TYPE_PRIVATE_DATA_SLOT, handle_of(old),
            slots[0], 99) == VK_SUCCESS);
        device.DestroyPrivateDataSlotEXT(device.handle, old, callbacks(1));
        refuse(true);
        slots[1] = VK_NULL_HANDLE;
        CHECK(create_name, try_make_slot(device, callbacks(1), &slots[1]) == VK_SUCCESS &&
            slots[1]);
        say("private-data-reservation recycled-handle=%s\n", slots[1] == old ? "same" : "new");
        if (slots[1]) {
            CHECK(get_name, read_data(device, VK_OBJECT_TYPE_DEVICE, device_handle,
                slots[1]) == 0);
            CHECK(get_name, read_data(device, VK_OBJECT_TYPE_PRIVATE_DATA_SLOT,
                handle_of(slots[1]), slots[0]) == 0);
        }
        CHECK(create_name, fails_for_memory(&allocator.callbacks));
        // Destroying an on-demand slot adds nothing to the reservation.
        refuse(false);
        device.DestroyPrivateDataSlotEXT(device.handle, extra, &allocator.callbacks);
        refuse(true);
        CHECK(create_name, fails_for_memory(&allocator.callbacks));
        refuse(false);
    }
    refuse(false);
    drain();
    // The values of the slots that had callbacks went back to them.
    CHECK(destroy_name, allocator.live == 0);
    // The whole reservation is available again, and no more than that.
    if (fill()) CHECK(create_name, fails_for_memory(&allocator.callbacks));
    refuse(false);
    drain();

    // Slots are taken from and returned to the reservation by several threads,
    // more of them than there are reserved slots.
    constexpr unsigned threads = 8, rounds = 400;
    std::atomic<unsigned> errors{0}, completed{0};
    std::vector<std::thread> workers;
    for (unsigned t = 0; t < threads; ++t)
        workers.emplace_back([&, t] {
            for (unsigned round = 0; round < rounds; ++round) {
                VkPrivateDataSlot slot = VK_NULL_HANDLE;
                if (try_make_slot(device, nullptr, &slot) != VK_SUCCESS || !slot) {
                    ++errors;
                    continue;
                }
                const uint64_t mine = (uint64_t(t + 1) << 32) | (round + 1);
                if (read_data(device, VK_OBJECT_TYPE_DEVICE, device_handle, slot) != 0 ||
                    write_data(device, VK_OBJECT_TYPE_DEVICE, device_handle, slot, mine) !=
                        VK_SUCCESS) ++errors;
                std::this_thread::yield();
                // A slot handed to two threads at once would show the other's value.
                if (read_data(device, VK_OBJECT_TYPE_DEVICE, device_handle, slot) != mine)
                    ++errors;
                device.DestroyPrivateDataSlotEXT(device.handle, slot, nullptr);
                ++completed;
            }
        });
    for (auto &worker : workers) worker.join();
    say("private-data-reservation-threads threads=%u rounds=%u completed=%u errors=%u\n",
        threads, rounds, completed.load(), errors.load());
    CHECK(create_name, completed == threads * rounds);
    CHECK(get_name, errors == 0);
    if (fill()) CHECK(create_name, fails_for_memory(&allocator.callbacks));
    refuse(false);
    drain();

    device.DestroyDevice(device.handle, &device_allocator.callbacks);
    // The reservation is freed with the device.
    CHECK(destroy_name, device_allocator.live == 0 && allocator.live == 0);
}

#ifdef OSVGPU_WDDM_FIXTURE
// Fixture only: allocation failure inside vkCreateDevice, where the loader
// makes no allocations of its own. It depends on how this driver allocates.
void reservation_memory_checks(const Instance &instance)
{
    section("private-data-reservation-memory");
    const char *row = "robustness-reservation-memory";
    const Names extensions{VK_EXT_PRIVATE_DATA_EXTENSION_NAME};
    {
        const auto info = reservation(6, nullptr);
        const auto feature = enabled_private_data(&info);
        Allocator allocator;
        VkDevice device = VK_NULL_HANDLE;
        VkResult result = VK_ERROR_UNKNOWN;
        unsigned failures = 0;
        for (long allowed = 0; allowed < 16; ++allowed) {
            allocator.fail_after = allowed;
            result = try_create_device(instance, extensions, &feature, &allocator.callbacks,
                &device);
            if (result == VK_SUCCESS) break;
            ++failures;
            CHECK(row, result == VK_ERROR_OUT_OF_HOST_MEMORY && !device && !allocator.live);
        }
        say("reservation-memory failing-allocation-points=%u\n", failures);
        // The device itself, then the reservation.
        CHECK(row, result == VK_SUCCESS && device && failures == 2);
        allocator.fail_after = -1;
        if (device) {
            IGET(instance, GetDeviceProcAddr);
            cast<PFN_vkDestroyDevice>(GetDeviceProcAddr(device, "vkDestroyDevice"))(
                device, &allocator.callbacks);
        }
        CHECK(row, !allocator.live);
    }
    // Two requests whose sum does not fit in 32 bits.
    const auto second = reservation(0x80000000u, nullptr);
    const auto first = reservation(0x80000000u, &second);
    const auto feature = enabled_private_data(&first);
    Allocator allocator;
    VkDevice device = VK_NULL_HANDLE;
    const VkResult result = try_create_device(instance, extensions, &feature,
        &allocator.callbacks, &device);
    say("reservation-memory sum=0x100000000 result=%d\n", result);
    CHECK(row, result == VK_ERROR_OUT_OF_HOST_MEMORY && !device);
    if (device) {
        IGET(instance, GetDeviceProcAddr);
        cast<PFN_vkDestroyDevice>(GetDeviceProcAddr(device, "vkDestroyDevice"))(
            device, &allocator.callbacks);
    }
    CHECK(row, !allocator.live);
}

// Fixture only: the device create chain with structures a layer may add, which
// the driver has to skip without losing the validation of the ones it knows.
void layer_device_chain_checks(const Instance &instance)
{
    section("device-create-layer-pnext");
    const char *row = "robustness-device-chain";
    const auto unknown = [](const void *next) {
        return VkBaseInStructure{static_cast<VkStructureType>(0x7ffffff2),
            static_cast<const VkBaseInStructure *>(next)};
    };
    const auto expect = [&](const Names &extensions, const void *chain, VkResult wanted,
                            int line) {
        VkDevice device = VK_NULL_HANDLE;
        const VkResult result = try_create_device(instance, extensions, chain, nullptr,
            &device);
        check(row, result == wanted && (device != VK_NULL_HANDLE) == (wanted == VK_SUCCESS),
            "device create result", line);
        if (device) destroy_raw_device(instance, device);
    };
    const Names private_data{VK_EXT_PRIVATE_DATA_EXTENSION_NAME};
    {
        const auto last = unknown(nullptr);
        const auto info = reservation(1, &last);
        const auto middle = unknown(&info);
        const auto feature = enabled_private_data(&middle);
        const auto head = unknown(&feature);
        expect(private_data, &head, VK_SUCCESS, __LINE__);
        CHECK(row, head.pNext == reinterpret_cast<const VkBaseInStructure *>(&feature) &&
            feature.pNext == &middle && info.pNext == &last && !last.pNext);
        // The private data feature behind an unknown structure is still read.
        expect({}, &head, VK_ERROR_FEATURE_NOT_PRESENT, __LINE__);
    }
    VkPhysicalDeviceFeatures2 wanted{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    wanted.features.geometryShader = VK_TRUE;
    const auto before_wanted = unknown(&wanted);
    expect({}, &before_wanted, VK_ERROR_FEATURE_NOT_PRESENT, __LINE__);
    // The fixture's timeline semaphore validation.
    const Names timeline_extension{VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME};
    VkPhysicalDeviceTimelineSemaphoreFeatures timeline{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
    timeline.timelineSemaphore = VK_TRUE;
    const auto before_timeline = unknown(&timeline);
    expect(timeline_extension, &before_timeline, VK_SUCCESS, __LINE__);
    expect({}, &before_timeline, VK_ERROR_EXTENSION_NOT_PRESENT, __LINE__);
    VkPhysicalDeviceTimelineSemaphoreFeatures repeated = timeline;
    repeated.pNext = &timeline;
    expect(timeline_extension, &repeated, VK_ERROR_FEATURE_NOT_PRESENT, __LINE__);
    timeline.timelineSemaphore = 2;
    expect(timeline_extension, &before_timeline, VK_ERROR_FEATURE_NOT_PRESENT, __LINE__);
}

// Robustness, fixture only: a looping chain is not a legal chain. vkCreateDevice
// has to refuse it in bounded time, before it allocates anything. Each call runs
// on a thread of its own, so that a walk that never ends fails the run.
void looping_device_chain_checks(const Instance &instance)
{
    section("device-create-looping-pnext");
    const char *row = "robustness-device-chain-loop";
    const Names private_data{VK_EXT_PRIVATE_DATA_EXTENSION_NAME};
    // "from" is the link that closes the loop by pointing back at "to". With the
    // link left open the same structures make a device, so it is the loop that
    // is refused.
    const auto expect_refused = [&](const char *shape, const void *head, const void **from,
                                    const void *to, int line) {
        {
            VkDevice device = VK_NULL_HANDLE;
            check(row, !*from && try_create_device(instance, private_data, head, nullptr,
                &device) == VK_SUCCESS && device, "open chain makes a device", line);
            if (device) destroy_raw_device(instance, device);
        }
        *from = to;
        Allocator allocator;
        VkDevice device = VK_NULL_HANDLE;
        VkResult result = VK_ERROR_UNKNOWN;
        std::atomic<bool> returned{false};
        std::thread call([&] {
            result = try_create_device(instance, private_data, head, &allocator.callbacks,
                &device);
            returned = true;
        });
        const ULONGLONG deadline = GetTickCount64() + 10000;
        while (!returned && GetTickCount64() < deadline) Sleep(1);
        if (!returned) {
            say("device-create-looping-pnext shape=%s returned=no\n", shape);
            check(row, false, "vkCreateDevice returns within 10 s", line);
            finish(); // ends the process, and with it the thread still in the walk
        }
        call.join();
        say("device-create-looping-pnext shape=%s returned=yes result=%d allocations=%ld\n",
            shape, result, allocator.requests.load());
        check(row, result == VK_ERROR_FEATURE_NOT_PRESENT && !device,
            "looping chain refused", line);
        check(row, !allocator.requests, "nothing allocated", line);
        if (device) {
            IGET(instance, GetDeviceProcAddr);
            cast<PFN_vkDestroyDevice>(GetDeviceProcAddr(device, "vkDestroyDevice"))(
                device, &allocator.callbacks);
        }
        *from = nullptr;
    };
    struct Node { VkStructureType sType; const void *pNext; };
    const auto unknown = static_cast<VkStructureType>(0x7ffffff3);
    {
        Node only{unknown, nullptr};
        expect_refused("self", &only, &only.pNext, &only, __LINE__);
    }
    {
        Node third{unknown, nullptr}, second{unknown, &third}, first{unknown, &second};
        expect_refused("ring", &first, &third.pNext, &first, __LINE__);
    }
    {
        // The loop does not come back to the first structure.
        Node last{unknown, nullptr}, entry{unknown, &last}, head{unknown, &entry};
        expect_refused("tail", &head, &last.pNext, &entry, __LINE__);
    }
    {
        // Recognized structures ahead of the loop.
        Node last{unknown, nullptr}, entry{unknown, &last};
        const auto info = reservation(1, &entry);
        const auto feature = enabled_private_data(&info);
        expect_refused("behind-recognized", &feature, &last.pNext, &entry, __LINE__);
    }
    {
        // Recognized structures inside the loop.
        Node last{unknown, nullptr};
        const auto info = reservation(1, &last);
        const auto feature = enabled_private_data(&info);
        expect_refused("through-recognized", &feature, &last.pNext, &feature, __LINE__);
    }
}

// Robustness, fixture only: it decides no command's result. An application may
// not chain anything to VkPrivateDataSlotCreateInfo, but a layer may add a
// structure the driver does not know, and the driver has to skip it.
void layer_chain_checks(const Device &device)
{
    section("private-data-slot-layer-pnext");
    const char *row = "robustness-layer-pnext";
    VkBaseInStructure second{static_cast<VkStructureType>(0x7ffffff1), nullptr};
    VkBaseInStructure first{static_cast<VkStructureType>(0x7ffffff0), &second};
    VkPrivateDataSlotCreateInfo info{VK_STRUCTURE_TYPE_PRIVATE_DATA_SLOT_CREATE_INFO, &first};
    Allocator allocator;
    VkPrivateDataSlot slot = VK_NULL_HANDLE;
    CHECK(row, device.CreatePrivateDataSlotEXT(device.handle, &info, &allocator.callbacks,
        &slot) == VK_SUCCESS && slot);
    CHECK(row, allocator.live == 1);
    CHECK(row, info.pNext == &first && first.pNext == &second && !second.pNext);
    if (slot) {
        const uint64_t handle = static_cast<uint64_t>(
            reinterpret_cast<uintptr_t>(device.handle));
        CHECK(row, write_data(device, VK_OBJECT_TYPE_DEVICE, handle, slot, 41) == VK_SUCCESS);
        CHECK(row, read_data(device, VK_OBJECT_TYPE_DEVICE, handle, slot) == 41);
        device.DestroyPrivateDataSlotEXT(device.handle, slot, &allocator.callbacks);
    }
    CHECK(row, allocator.live == 0);
}
#endif

void value_checks(const Device &device)
{
    section("private-data-values");
    Allocator slot_allocator;
    VkPrivateDataSlot slots[2] = {make_slot(device, &slot_allocator.callbacks),
        make_slot(device, &slot_allocator.callbacks)};
    Parents parents(device);
    const auto kinds = object_kinds(parents);

    // One live object of every kind, plus the device and its queue.
    struct Live { const char *name; VkObjectType type; uint64_t handle; size_t kind;
        Allocator *allocator; };
    std::vector<Live> live;
    std::vector<Allocator *> allocators;
    VkQueue queue = VK_NULL_HANDLE;
    device.GetDeviceQueue(device.handle, 0, 0, &queue);
    NEED(get_name, queue);
    live.push_back({"device", VK_OBJECT_TYPE_DEVICE,
        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(device.handle)), SIZE_MAX, nullptr});
    live.push_back({"queue", VK_OBJECT_TYPE_QUEUE,
        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(queue)), SIZE_MAX, nullptr});
    for (size_t i = 0; i < kinds.size(); ++i) {
        // These share one parent pool, or use a single transient parent, so
        // only their first variant is kept alive here.
        const std::string label = kinds[i].name;
        if (label == "command-buffer-pool-destroyed" || label == "descriptor-set-pool-reset" ||
            label == "descriptor-set-pool-destroyed") continue;
        allocators.push_back(new Allocator(true));
        live.push_back({kinds[i].name, kinds[i].type, kinds[i].create(*allocators.back()), i,
            allocators.back()});
    }
    say("live-object-kinds=%u\n", static_cast<unsigned>(live.size()));
    for (const Live &object : live)
        for (VkPrivateDataSlot slot : slots)
            CHECK(get_name, read_data(device, object.type, object.handle, slot) == 0);
    // Zero may be stored before and after any other value.
    for (const Live &object : live) {
        CHECK(set_name, write_data(device, object.type, object.handle, slots[0], 0) ==
            VK_SUCCESS);
        CHECK(get_name, read_data(device, object.type, object.handle, slots[0]) == 0);
    }
    const auto value = [](size_t object, int slot) {
        return 0xfedcba9876540000ull + object * 2 + static_cast<unsigned>(slot);
    };
    for (size_t i = 0; i < live.size(); ++i)
        for (int s = 0; s < 2; ++s)
            CHECK(set_name, write_data(device, live[i].type, live[i].handle, slots[s],
                value(i, s)) == VK_SUCCESS);
    // Every value is read after every write: no object or slot overwrote another.
    for (size_t i = 0; i < live.size(); ++i)
        for (int s = 0; s < 2; ++s)
            CHECK(get_name, read_data(device, live[i].type, live[i].handle, slots[s]) ==
                value(i, s));
    for (size_t i = 0; i < live.size(); ++i)
        CHECK(set_name, write_data(device, live[i].type, live[i].handle, slots[0],
            i % 2 ? 0 : UINT64_MAX - i) == VK_SUCCESS);
    for (size_t i = 0; i < live.size(); ++i) {
        CHECK(get_name, read_data(device, live[i].type, live[i].handle, slots[0]) ==
            (i % 2 ? 0 : UINT64_MAX - i));
        CHECK(get_name, read_data(device, live[i].type, live[i].handle, slots[1]) ==
            value(i, 1));
    }
    // A slot created now has no data for objects that already carry some.
    VkPrivateDataSlot late = make_slot(device, &slot_allocator.callbacks);
    for (const Live &object : live)
        CHECK(get_name, read_data(device, object.type, object.handle, late) == 0);
    device.DestroyPrivateDataSlotEXT(device.handle, late, &slot_allocator.callbacks);

    // Destroying one object leaves the others' data alone.
    for (size_t i = live.size(); i-- > 2;) {
        kinds[live[i].kind].destroy(live[i].handle, *live[i].allocator);
        for (size_t j = 0; j < i; ++j)
            CHECK(get_name, read_data(device, live[j].type, live[j].handle, slots[1]) ==
                value(j, 1));
    }
    for (Allocator *allocator : allocators) {
        CHECK(destroy_name, allocator->live == 0);
        delete allocator;
    }
    parents.close();
    // The slots hold data for destroyed and living objects and free all of it.
    CHECK(set_name, slot_allocator.live > 2);
    for (VkPrivateDataSlot slot : slots)
        device.DestroyPrivateDataSlotEXT(device.handle, slot, &slot_allocator.callbacks);
    CHECK(destroy_name, slot_allocator.live == 0);
}

// A new object may get the handle value of a destroyed one. It must read zero.
void handle_reuse_checks(const Device &device)
{
    section("private-data-handle-reuse");
    Allocator slot_allocator;
    VkPrivateDataSlot slots[2] = {make_slot(device, &slot_allocator.callbacks),
        make_slot(device, &slot_allocator.callbacks)};
    Parents parents(device);
    const auto kinds = object_kinds(parents);
    for (const Kind &kind : kinds) {
        Allocator allocator(true);
        constexpr unsigned rounds = 24;
        unsigned reused = 0, stale = 0;
        uint64_t previous = 0;
        long settled_blocks = 0;
        for (unsigned round = 0; round < rounds; ++round) {
            const uint64_t handle = kind.create(allocator);
            if (handle == previous) ++reused;
            for (VkPrivateDataSlot slot : slots)
                if (read_data(device, kind.type, handle, slot) != 0) ++stale;
            for (int s = 0; s < 2; ++s)
                NEED(set_name, write_data(device, kind.type, handle, slots[s],
                    0x1000u + round * 2 + static_cast<unsigned>(s)) == VK_SUCCESS);
            for (int s = 0; s < 2; ++s)
                CHECK(get_name, read_data(device, kind.type, handle, slots[s]) ==
                    0x1000u + round * 2 + static_cast<unsigned>(s));
            kind.destroy(handle, allocator);
            previous = handle;
            if (round == rounds / 2) settled_blocks = slot_allocator.live;
        }
        say("handle-reuse kind=%s rounds=%u reused=%u stale_reads=%u slot_blocks=%ld->%ld\n",
            kind.name, rounds, reused, stale, settled_blocks, slot_allocator.live.load());
        // Without a reused handle the stale-read check would prove nothing.
        CHECK(get_name, reused > 0);
        CHECK(get_name, stale == 0);
        // Storage of destroyed objects is taken over, not accumulated.
        CHECK(set_name, slot_allocator.live == settled_blocks);
    }
    parents.close();
    for (VkPrivateDataSlot slot : slots)
        device.DestroyPrivateDataSlotEXT(device.handle, slot, &slot_allocator.callbacks);
    CHECK(destroy_name, slot_allocator.live == 0);
}

void allocation_failure_checks(const Device &device)
{
    section("private-data-allocation-failure");
    Allocator allocator;
    VkPrivateDataSlot slot = make_slot(device, &allocator.callbacks);
    const uint64_t handle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(device.handle));
    allocator.fail_after = 0;
    CHECK(set_name, write_data(device, VK_OBJECT_TYPE_DEVICE, handle, slot, 77) ==
        VK_ERROR_OUT_OF_HOST_MEMORY);
    CHECK(set_name, allocator.live == 1);
    CHECK(get_name, read_data(device, VK_OBJECT_TYPE_DEVICE, handle, slot) == 0);
    allocator.fail_after = -1;
    CHECK(set_name, write_data(device, VK_OBJECT_TYPE_DEVICE, handle, slot, 77) == VK_SUCCESS);
    CHECK(get_name, read_data(device, VK_OBJECT_TYPE_DEVICE, handle, slot) == 77);
    device.DestroyPrivateDataSlotEXT(device.handle, slot, &allocator.callbacks);
    CHECK(destroy_name, allocator.live == 0);
}

// Neither vkSetPrivateDataEXT nor vkGetPrivateDataEXT needs external
// synchronization. Threads share two slots and one object (the device) while
// creating and destroying their own objects and further slots.
void thread_checks(const Device &device)
{
    section("private-data-threads");
    Allocator slot_allocator;
    VkPrivateDataSlot shared = make_slot(device, &slot_allocator.callbacks);
    VkPrivateDataSlot contended = make_slot(device, &slot_allocator.callbacks);
    const uint64_t device_handle =
        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(device.handle));
    constexpr unsigned threads = 8, rounds = 600, kept = 12;
    std::atomic<unsigned> errors{0}, completed{0}, own_slots{0}, slot_failures{0};
    std::vector<std::thread> workers;
    for (unsigned t = 0; t < threads; ++t)
        workers.emplace_back([&, t] {
            VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            VkFence stable[kept] = {};
            for (unsigned i = 0; i < kept; ++i) {
                if (device.CreateFence(device.handle, &info, nullptr, &stable[i]) != VK_SUCCESS ||
                    write_data(device, VK_OBJECT_TYPE_FENCE, handle_of(stable[i]), shared,
                        (uint64_t(t + 1) << 32) | i) != VK_SUCCESS) ++errors;
            }
            for (unsigned round = 0; round < rounds; ++round) {
                VkFence fence = VK_NULL_HANDLE;
                if (device.CreateFence(device.handle, &info, nullptr, &fence) != VK_SUCCESS) {
                    ++errors;
                    break;
                }
                const uint64_t mine = (uint64_t(t + 1) << 32) | (1000u + round);
                if (read_data(device, VK_OBJECT_TYPE_FENCE, handle_of(fence), shared) != 0 ||
                    write_data(device, VK_OBJECT_TYPE_FENCE, handle_of(fence), shared, mine) !=
                        VK_SUCCESS ||
                    read_data(device, VK_OBJECT_TYPE_FENCE, handle_of(fence), shared) != mine)
                    ++errors;
                const unsigned i = round % kept;
                if (read_data(device, VK_OBJECT_TYPE_FENCE, handle_of(stable[i]), shared) !=
                    ((uint64_t(t + 1) << 32) | i)) ++errors;
                // All threads write one value; any thread's value may be read.
                if (write_data(device, VK_OBJECT_TYPE_DEVICE, device_handle, contended,
                        t + 1) != VK_SUCCESS) ++errors;
                const uint64_t seen =
                    read_data(device, VK_OBJECT_TYPE_DEVICE, device_handle, contended);
                if (seen < 1 || seen > threads) ++errors;
                if (round % threads == t) {
                    VkPrivateDataSlot own = VK_NULL_HANDLE;
                    if (try_make_slot(device, &slot_allocator.callbacks, &own) != VK_SUCCESS ||
                        !own) {
                        ++slot_failures;
                    } else {
                        ++own_slots;
                        if (write_data(device, VK_OBJECT_TYPE_FENCE, handle_of(fence), own,
                                mine) != VK_SUCCESS ||
                            read_data(device, VK_OBJECT_TYPE_FENCE, handle_of(fence), own) !=
                                mine) ++errors;
                        device.DestroyPrivateDataSlotEXT(device.handle, own,
                            &slot_allocator.callbacks);
                    }
                }
                device.DestroyFence(device.handle, fence, nullptr);
                ++completed;
            }
            for (unsigned i = 0; i < kept; ++i) {
                if (read_data(device, VK_OBJECT_TYPE_FENCE, handle_of(stable[i]), shared) !=
                    ((uint64_t(t + 1) << 32) | i)) ++errors;
                device.DestroyFence(device.handle, stable[i], nullptr);
            }
        });
    for (auto &worker : workers) worker.join();
    say("private-data-threads threads=%u rounds=%u completed=%u errors=%u "
        "own-slots=%u slot-failures=%u\n", threads, rounds, completed.load(), errors.load(),
        own_slots.load(), slot_failures.load());
    // Each round number below "rounds" made one slot, over all threads.
    CHECK(create_name, own_slots == rounds && slot_failures == 0);
    CHECK(set_name, completed == threads * rounds);
    CHECK(get_name, errors == 0);
    device.DestroyPrivateDataSlotEXT(device.handle, shared, &slot_allocator.callbacks);
    device.DestroyPrivateDataSlotEXT(device.handle, contended, &slot_allocator.callbacks);
    CHECK(destroy_name, slot_allocator.live == 0);
}

void deferred_operation_checks(const Device &device, Allocator &device_allocator)
{
    section("deferred-operations");
    const char *create = "vkCreateDeferredOperationKHR";
    const char *destroy = "vkDestroyDeferredOperationKHR";
    const char *concurrency = "vkGetDeferredOperationMaxConcurrencyKHR";
    const char *result = "vkGetDeferredOperationResultKHR";
    const char *join = "vkDeferredOperationJoinKHR";
    Allocator allocator;
    allocator.fail_after = 0;
    VkDeferredOperationKHR operation = as<VkDeferredOperationKHR>(0x2222);
    CHECK(create, device.CreateDeferredOperationKHR(device.handle, &allocator.callbacks,
        &operation) == VK_ERROR_OUT_OF_HOST_MEMORY);
    CHECK(create, operation == VK_NULL_HANDLE && allocator.live == 0);
    allocator.fail_after = -1;
    VkDeferredOperationKHR operations[3] = {};
    for (unsigned i = 0; i < 3; ++i) {
        CHECK(create, device.CreateDeferredOperationKHR(device.handle,
            i < 2 ? &allocator.callbacks : nullptr, &operations[i]) == VK_SUCCESS &&
            operations[i]);
    }
    CHECK(create, allocator.live == 2 && operations[0] != operations[1] &&
        operations[1] != operations[2] && operations[0] != operations[2]);
    // A new operation is complete with the result VK_SUCCESS. Nothing can be
    // deferred onto it with this driver, so it stays that way.
    for (VkDeferredOperationKHR item : operations) {
        CHECK(result, device.GetDeferredOperationResultKHR(device.handle, item) == VK_SUCCESS);
        CHECK(concurrency,
            device.GetDeferredOperationMaxConcurrencyKHR(device.handle, item) == 0);
        for (unsigned i = 0; i < 2; ++i)
            CHECK(join, device.DeferredOperationJoinKHR(device.handle, item) == VK_SUCCESS);
        CHECK(result, device.GetDeferredOperationResultKHR(device.handle, item) == VK_SUCCESS);
    }
    std::atomic<unsigned> errors{0}, joins{0};
    std::vector<std::thread> workers;
    for (unsigned t = 0; t < 8; ++t)
        workers.emplace_back([&] {
            for (unsigned i = 0; i < 500; ++i) {
                if (device.DeferredOperationJoinKHR(device.handle, operations[0]) != VK_SUCCESS ||
                    device.GetDeferredOperationResultKHR(device.handle, operations[0]) !=
                        VK_SUCCESS ||
                    device.GetDeferredOperationMaxConcurrencyKHR(device.handle,
                        operations[0]) != 0) ++errors;
                ++joins;
                // Other operations come and go while this one is joined.
                if (i % 50 == 0) {
                    VkDeferredOperationKHR own = VK_NULL_HANDLE;
                    if (device.CreateDeferredOperationKHR(device.handle, nullptr, &own) !=
                        VK_SUCCESS) ++errors;
                    device.DestroyDeferredOperationKHR(device.handle, own, nullptr);
                }
            }
        });
    for (auto &worker : workers) worker.join();
    say("deferred-threads joins=%u errors=%u\n", joins.load(), errors.load());
    CHECK(join, joins == 4000 && errors == 0);
    const long before = device_allocator.live;
    device.DestroyDeferredOperationKHR(device.handle, operations[2], nullptr);
    CHECK(destroy, device_allocator.live == before - 1);
    device.DestroyDeferredOperationKHR(device.handle, VK_NULL_HANDLE, nullptr);
    CHECK(destroy, allocator.live == 2);
    device.DestroyDeferredOperationKHR(device.handle, operations[1], &allocator.callbacks);
    CHECK(destroy, allocator.live == 1);
    CHECK(result, device.GetDeferredOperationResultKHR(device.handle, operations[0]) ==
        VK_SUCCESS);
    device.DestroyDeferredOperationKHR(device.handle, operations[0], &allocator.callbacks);
    CHECK(destroy, allocator.live == 0);
}

// Names that must not resolve. "extension" is null for core Vulkan 1.1-1.3
// names, which a 1.0 device does not dispatch. Otherwise the name belongs to an
// extension the driver does not advertise. "rejects" says that every
// dependency of that extension can be enabled, so that refusing to enable it
// can only be about the extension itself.
struct Absent {
    const char *name;
    const char *extension;
    bool instance_extension;
    bool rejects;
};
const Absent absent[] = {
    {"vkGetPhysicalDeviceFeatures2", nullptr, false, false},
    {"vkGetPhysicalDeviceProperties2", nullptr, false, false},
    {"vkGetPhysicalDeviceQueueFamilyProperties2", nullptr, false, false},
    {"vkEnumeratePhysicalDeviceGroups", nullptr, false, false},
    {"vkGetPhysicalDeviceExternalFenceProperties", nullptr, false, false},
    {"vkGetPhysicalDeviceExternalSemaphoreProperties", nullptr, false, false},
    {"vkGetPhysicalDeviceToolProperties", nullptr, false, false},
    {"vkTrimCommandPool", nullptr, false, false},
    {"vkGetDeviceQueue2", nullptr, false, false},
    {"vkCmdSetDeviceMask", nullptr, false, false},
    {"vkResetQueryPool", nullptr, false, false},
    {"vkGetSemaphoreCounterValue", nullptr, false, false},
    {"vkWaitSemaphores", nullptr, false, false},
    {"vkSignalSemaphore", nullptr, false, false},
    {"vkCreatePrivateDataSlot", nullptr, false, false},
    {"vkDestroyPrivateDataSlot", nullptr, false, false},
    {"vkSetPrivateData", nullptr, false, false},
    {"vkGetPrivateData", nullptr, false, false},
    {"vkCmdWriteTimestamp2", nullptr, false, false},
    {"vkQueueSubmit2", nullptr, false, false},
    {"vkCmdSetEvent2", nullptr, false, false},
    {"vkCmdResetEvent2", nullptr, false, false},
    {"vkCmdWaitEvents2", nullptr, false, false},
    {"vkGetPhysicalDeviceExternalFencePropertiesKHR",
        "VK_KHR_external_fence_capabilities", true, true},
    {"vkGetPhysicalDeviceExternalSemaphorePropertiesKHR",
        "VK_KHR_external_semaphore_capabilities", true, true},
    {"vkImportSemaphoreFdKHR", "VK_KHR_external_semaphore_fd", false, false},
    {"vkGetSemaphoreFdKHR", "VK_KHR_external_semaphore_fd", false, false},
    {"vkImportFenceFdKHR", "VK_KHR_external_fence_fd", false, false},
    {"vkGetFenceFdKHR", "VK_KHR_external_fence_fd", false, false},
    {"vkResetQueryPoolEXT", "VK_EXT_host_query_reset", false, true},
    {"vkCmdBeginQueryIndexedEXT", "VK_EXT_transform_feedback", false, true},
    {"vkCmdEndQueryIndexedEXT", "VK_EXT_transform_feedback", false, true},
    {"vkCmdSetEvent2KHR", "VK_KHR_synchronization2", false, true},
    {"vkCmdResetEvent2KHR", "VK_KHR_synchronization2", false, true},
    {"vkCmdWaitEvents2KHR", "VK_KHR_synchronization2", false, true},
    {"vkCmdWriteTimestamp2KHR", "VK_KHR_synchronization2", false, true},
    {"vkQueueSubmit2KHR", "VK_KHR_synchronization2", false, true},
    {"vkCmdSetDeviceMaskKHR", "VK_KHR_device_group", false, true},
};

// The lookups on the ICD's own entry points, with everything it advertises
// enabled on the instance and the device.
void absent_name_checks()
{
    section("absent-names-direct");
    IGET((Instance{icd_gipa, VK_NULL_HANDLE, VK_NULL_HANDLE}),
        EnumerateInstanceExtensionProperties);
    uint32_t count = 0;
    NEED("setup", EnumerateInstanceExtensionProperties(nullptr, &count, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> instance_list(count);
    NEED("setup", EnumerateInstanceExtensionProperties(nullptr, &count,
        instance_list.data()) == VK_SUCCESS);
    Names instance_names;
    for (const auto &item : instance_list) {
        say("instance-extension %s %u\n", item.extensionName, item.specVersion);
        instance_names.push_back(item.extensionName);
    }
    Instance instance = open_instance(true, instance_names);
    // The premise of the lookups below, and of which objects may be created.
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
        CHECK("setup", properties.apiVersion == VK_API_VERSION_1_0);
        // One family: transfer only (released miniport), or graphics with
        // transfer and optionally compute (internal SPIR-V submit miniports).
        CHECK("setup", families == 1 &&
            (family[0].queueFlags == VK_QUEUE_TRANSFER_BIT ||
             (family[0].queueFlags & ~static_cast<VkQueueFlags>(VK_QUEUE_COMPUTE_BIT)) ==
                 (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_TRANSFER_BIT)));
    }
    const auto list = device_extensions(instance);
    Names names;
    for (const auto &item : list) names.push_back(item.extensionName);
    say("direct instance-extensions=%u device-extensions=%u all enabled\n",
        static_cast<unsigned>(instance_names.size()), static_cast<unsigned>(names.size()));
    VkDevice device = VK_NULL_HANDLE;
    NEED("setup", try_create_device(instance, names, nullptr, nullptr, &device) == VK_SUCCESS);
    IGET(instance, GetDeviceProcAddr);

    // Controls: the same three lookups do resolve what is available.
    CHECK("setup", GetDeviceProcAddr(device, "vkQueueSubmit"));
    CHECK("setup", GetDeviceProcAddr(device, "vkCreatePrivateDataSlotEXT"));
    CHECK("setup", GetDeviceProcAddr(device, "vkDeferredOperationJoinKHR"));
    CHECK("setup", GetDeviceProcAddr(device, "vkTrimCommandPoolKHR"));
    CHECK("setup", icd_gipa(instance.handle, "vkEnumeratePhysicalDeviceGroupsKHR"));
    CHECK("setup", icd_physical_proc(instance.handle, "vkGetPhysicalDeviceFeatures2KHR"));

    for (const Absent &command : absent) {
        CHECK(command.name, GetDeviceProcAddr(device, command.name) == nullptr);
        CHECK(command.name, icd_gipa(instance.handle, command.name) == nullptr);
        CHECK(command.name, icd_gipa(VK_NULL_HANDLE, command.name) == nullptr);
        CHECK(command.name, icd_physical_proc(instance.handle, command.name) == nullptr);
        if (command.extension) {
            CHECK(command.name, spec_version(list, command.extension) == 0 &&
                spec_version(instance_list, command.extension) == 0);
        }
        if (command.rejects && command.instance_extension) {
            VkInstance refused = VK_NULL_HANDLE;
            const char *base = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
            CHECK(command.name, try_create_instance(true, {base, command.extension},
                &refused) == VK_ERROR_EXTENSION_NOT_PRESENT && !refused);
        } else if (command.rejects) {
            VkDevice refused = VK_NULL_HANDLE;
            CHECK(command.name, try_create_device(instance, {command.extension}, nullptr,
                nullptr, &refused) == VK_ERROR_EXTENSION_NOT_PRESENT && !refused);
        }
    }
    cast<PFN_vkDestroyDevice>(GetDeviceProcAddr(device, "vkDestroyDevice"))(device, nullptr);
    close_instance(instance);
}

// What an application sees through the loader's vkGetDeviceProcAddr, which takes
// its answer from the driver for every name here but one: for vkGetDeviceQueue2
// loader 1.3.300 returns its own function whatever the driver says, so that
// result is only reported. vkGetInstanceProcAddr results are the loader's own
// too, and are only reported.
void loader_lookup_report(const Instance &instance)
{
    section("absent-names-loader");
    const auto list = device_extensions(instance);
    Names names;
    for (const auto &item : list)
        if (std::strncmp(item.extensionName, "VK_LUNARG", 9))
            names.push_back(item.extensionName);
    VkDevice device = VK_NULL_HANDLE;
    NEED("setup", try_create_device(instance, names, nullptr, nullptr, &device) == VK_SUCCESS);
    IGET(instance, GetDeviceProcAddr);
    CHECK("setup", GetDeviceProcAddr(device, "vkCreatePrivateDataSlotEXT"));
    unsigned null_device = 0;
    for (const Absent &command : absent) {
        const bool device_null = GetDeviceProcAddr(device, command.name) == nullptr;
        null_device += device_null;
        say("loader-lookup name=%s device=%s instance=%s\n", command.name,
            device_null ? "null" : "resolved",
            instance.gipa(instance.handle, command.name) ? "resolved" : "null");
        if (std::strcmp(command.name, "vkGetDeviceQueue2"))
            CHECK(command.name, device_null);
        if (command.extension) {
            CHECK(command.name, spec_version(list, command.extension) == 0);
        }
    }
    say("loader-lookup device-null=%u of %u\n", null_device,
        static_cast<unsigned>(sizeof(absent) / sizeof(absent[0])));
    cast<PFN_vkDestroyDevice>(GetDeviceProcAddr(device, "vkDestroyDevice"))(device, nullptr);
}

#ifdef OSVGPU_WDDM_FIXTURE
void shader_module_chain_checks(const Instance &instance)
{
    section("shader-module-layer-pnext");
    const char *row = "shader-module-validation-layer";
    VkDevice device = VK_NULL_HANDLE;
    NEED(row, try_create_device(instance, {}, nullptr, nullptr, &device) == VK_SUCCESS);
    IGET(instance, GetDeviceProcAddr);
    const auto create = cast<PFN_vkCreateShaderModule>(
        GetDeviceProcAddr(device, "vkCreateShaderModule"));
    const auto destroy = cast<PFN_vkDestroyShaderModule>(
        GetDeviceProcAddr(device, "vkDestroyShaderModule"));
    const auto destroy_device = cast<PFN_vkDestroyDevice>(
        GetDeviceProcAddr(device, "vkDestroyDevice"));
    // SPIR-V 1.0, an empty vertex entry point named main.
    const uint32_t code[] = {
        0x07230203, 0x00010000, 0, 5, 0,
        0x00020011, 1,
        0x0003000e, 0, 1,
        0x0005000f, 0, 3, 0x6e69616d, 0,
        0x00020013, 1,
        0x00030021, 2, 1,
        0x00050036, 1, 3, 0, 2,
        0x000200f8, 4,
        0x000100fd,
        0x00010038,
    };
    // An upstream layer owns this extension and consumes the structure.
    VkValidationFeaturesEXT validation{VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT};
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = sizeof(code);
    info.pCode = code;
    for (const void *chain : {static_cast<const void *>(nullptr),
            static_cast<const void *>(&validation)}) {
        info.pNext = chain;
        VkShaderModule module = VK_NULL_HANDLE;
        const VkResult result = create(device, &info, nullptr, &module);
        say("%s chained=%d result=%d\n", row, chain != nullptr, result);
        CHECK(row, result == VK_SUCCESS && module != VK_NULL_HANDLE);
        if (module) destroy(device, module, nullptr);
    }
    const char *cycle_row = "shader-module-chain-cycle";
    validation.pNext = &validation;
    info.pNext = &validation;
    Allocator allocator;
    VkShaderModule module = reinterpret_cast<VkShaderModule>(uintptr_t{1});
    const VkResult result = create(device, &info, &allocator.callbacks, &module);
    say("%s result=%d live=%d allocations=%ld\n",
        cycle_row, result, module != VK_NULL_HANDLE, allocator.requests.load());
    CHECK(cycle_row, result == VK_ERROR_INITIALIZATION_FAILED && module == VK_NULL_HANDLE);
    CHECK(cycle_row, allocator.requests == 0 && allocator.live == 0);
    if (result == VK_SUCCESS && module) destroy(device, module, &allocator.callbacks);
    destroy_device(device, nullptr);
}
#endif

void run()
{
    absent_name_checks();
    device_chain_checks();

    Instance instance = open_instance(false,
        {VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME});
    feature_and_extension_checks(instance);
#ifdef OSVGPU_WDDM_FIXTURE
    layer_device_chain_checks(instance);
    reservation_memory_checks(instance);
#endif
    {
        // The image the object tests create has to be a reported combination.
        IGET(instance, GetPhysicalDeviceImageFormatProperties);
        VkImageFormatProperties image{};
        NEED("setup", GetPhysicalDeviceImageFormatProperties(instance.physical,
            VK_FORMAT_R8_UNORM, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR,
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0, &image) == VK_SUCCESS &&
            image.maxExtent.width >= 16 && image.maxExtent.height >= 16);
    }
    {
        Allocator device_allocator;
        Device device = open_device(instance, &device_allocator.callbacks);
        slot_lifecycle_checks(device, device_allocator);
#ifdef OSVGPU_WDDM_FIXTURE
        layer_chain_checks(device);
#endif
        value_checks(device);
        handle_reuse_checks(device);
        allocation_failure_checks(device);
        thread_checks(device);
        deferred_operation_checks(device, device_allocator);
        device.DestroyDevice(device.handle, &device_allocator.callbacks);
        CHECK("vkDestroyPrivateDataSlotEXT", device_allocator.live == 0);
    }
    reservation_checks(instance);
#ifdef OSVGPU_WDDM_FIXTURE
    // Last: a walk that never ends takes the run with it.
    shader_module_chain_checks(instance);
    looping_device_chain_checks(instance);
#endif
    if (through_loader) loader_lookup_report(instance);
    close_instance(instance);
}

} // namespace

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    char trace_path[MAX_PATH];
    const DWORD trace_length = GetEnvironmentVariableA("OSVGPU_TEST_TRACE", trace_path, MAX_PATH);
    if (trace_length && trace_length < MAX_PATH)
        trace_file = CreateFileA(trace_path, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
#ifdef OSVGPU_WDDM_FIXTURE
    (void)argc; (void)argv;
    say("mode=offline-fixture\n");
    icd_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(vk_icdGetInstanceProcAddr);
    icd_physical_proc = vk_icdGetPhysicalDeviceProcAddr;
    app_gipa = icd_gipa;
#else
    if (argc != 4 || std::strcmp(argv[1], "native")) {
        std::fprintf(stderr, "usage: %s native <vulkan-1.dll> <icd.dll>\n", argv[0]);
        return 2;
    }
    say("mode=native\n");
    through_loader = true;
    HMODULE icd = LoadLibraryA(argv[3]);
    HMODULE loader = LoadLibraryA(argv[2]);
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
    app_gipa = cast<PFN_vkGetInstanceProcAddr>(export_of(loader, "vkGetInstanceProcAddr"));
    if (!icd_gipa || !icd_physical_proc || !app_gipa) { say("missing exports\n"); return 2; }
#endif
    run();
    finish();
}
