// SPDX-License-Identifier: MIT
//
// Instance, physical-device, device, queue, command-buffer and
// synchronization basics, driven through a Vulkan loader.
//
//   test_vulkan_core_basics native <vulkan-1.dll> <icd.dll> [discovery]
//   test_vulkan_core_basics offline <icd.dll>
//
// "native" needs a real OSVGPU adapter. By default the loader is given the ICD
// with VK_LUNARG_direct_driver_loading in exclusive mode. With "discovery"
// the loader finds the driver itself (registry or VK_DRIVER_FILES) and the
// ICD path is only used for the direct entry-point checks. "offline" calls the
// ICD without a loader and covers what needs no physical device.
//
// Every assertion names the command it exercises. The final table lists the
// assertion and failure counts per command. A passing row is not by itself a
// qualification: the driver's robustBufferAccess value is not asserted (see
// check_features), a no-op vkTrimCommandPoolKHR passes, and the wait-idle
// calls here follow synchronous submission. Pending work for the idle calls is
// covered by test_vulkan_core_lifetime.cpp.
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include "vulkan_native_probe.hpp"
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>
#include <windows.h>

#include "vulkan_pool_lifetime.hpp"

#include <atomic>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace {

// Output goes to stdout and, when OSVGPU_TEST_TRACE names a file, to that file
// with write-through, so the last step survives a guest crash.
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

bool check(const char *command, bool ok, const char *what, int line)
{
    Tally &t = tallies[command];
    ++t.checks;
    if (!ok) {
        ++t.failed;
        ++total_failures;
        say("FAIL command=%s line=%d: %s\n", command, line, what);
        std::fflush(stdout);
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
    say("summary commands=%u failures=%u result=%s\n",
        static_cast<unsigned>(tallies.size()), total_failures,
        total_failures ? "FAIL" : "pass");
    std::fflush(stdout);
    // Skip DLL unload: a failed run can leave driver objects live.
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(
        vulkan_probe::finish("vulkan checks", total_failures ? 1 : 0)));
    std::abort();
}

void section(const char *name)
{
    say("section=%s\n", name);
    std::fflush(stdout);
}

// Thread-safe allocation callbacks that count live blocks and can fail the
// n-th following allocation.
struct Allocator {
    std::atomic<long> live{0}, total{0}, fail_after{-1};
    VkAllocationCallbacks callbacks{};
    Allocator()
    {
        callbacks.pUserData = this;
        callbacks.pfnAllocation = allocate;
        callbacks.pfnReallocation = reallocate;
        callbacks.pfnFree = release;
    }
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
        if (self->should_fail()) return nullptr;
        void *p = _aligned_malloc(size, alignment < 16 ? 16 : alignment);
        if (p) { ++self->live; ++self->total; }
        return p;
    }
    static void *VKAPI_CALL reallocate(void *user, void *original, size_t size,
        size_t alignment, VkSystemAllocationScope scope)
    {
        auto *self = static_cast<Allocator *>(user);
        if (!original) return allocate(user, size, alignment, scope);
        if (!size) { release(user, original); return nullptr; }
        if (self->should_fail()) return nullptr;
        return _aligned_realloc(original, size, alignment < 16 ? 16 : alignment);
    }
    static void VKAPI_CALL release(void *user, void *p)
    {
        if (!p) return;
        --static_cast<Allocator *>(user)->live;
        _aligned_free(p);
    }
};

PFN_vkGetInstanceProcAddr loader_gipa;
PFN_vkGetInstanceProcAddr icd_gipa;

template <class T> T proc(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, const char *name)
{
    PFN_vkVoidFunction raw = gipa(instance, name);
    T typed = nullptr;
    static_assert(sizeof(typed) == sizeof(raw), "function pointer size");
    std::memcpy(&typed, &raw, sizeof(typed));
    return typed;
}

template <class T> T export_of(HMODULE module, const char *name)
{
    FARPROC raw = GetProcAddress(module, name);
    T typed = nullptr;
    static_assert(sizeof(typed) == sizeof(raw), "function pointer size");
    std::memcpy(&typed, &raw, sizeof(typed));
    return typed;
}

bool has_extension(const std::vector<VkExtensionProperties> &list, const char *name)
{
    for (const auto &item : list)
        if (!std::strcmp(item.extensionName, name)) return true;
    return false;
}

using Names = std::vector<const char *>;

// The returned structure points into "extensions", which must outlive it; the
// deleted overload rejects temporaries.
VkInstanceCreateInfo instance_info(const VkApplicationInfo *, Names &&, const void *) = delete;
VkInstanceCreateInfo instance_info(const VkApplicationInfo *app,
    const Names &extensions, const void *next)
{
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pNext = next;
    info.pApplicationInfo = app;
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    return info;
}

// Entry points of the ICD itself. The loader implements or filters most of
// these, so the driver's own behaviour is only visible without it.
// The loader-driver interface version exchange, on the driver DLL itself.
void negotiation_checks(HMODULE icd)
{
    section("icd-negotiation");
    const char *name = "vk_icdNegotiateLoaderICDInterfaceVersion";
    auto negotiate = export_of<PFN_vkNegotiateLoaderICDInterfaceVersion>(icd, name);
    NEED(name, negotiate);
    CHECK(name, negotiate(nullptr) == VK_ERROR_INCOMPATIBLE_DRIVER);
    uint32_t value = 5;
    CHECK(name, negotiate(&value) == VK_ERROR_INCOMPATIBLE_DRIVER && value == 5);
    for (uint32_t offer : {6u, 7u, 100u}) {
        value = offer;
        CHECK(name, negotiate(&value) == VK_SUCCESS && value == (offer > 7 ? 7 : offer));
    }
}

void direct_global_checks()
{
    section("icd-global");
    const char *self = "vkGetInstanceProcAddr";
    CHECK(self, icd_gipa(VK_NULL_HANDLE, "vkGetInstanceProcAddr") ==
        reinterpret_cast<PFN_vkVoidFunction>(icd_gipa));
    for (const char *name : {"vkCreateInstance", "vkEnumerateInstanceVersion",
            "vkEnumerateInstanceExtensionProperties", "vkEnumerateInstanceLayerProperties"})
        CHECK(self, icd_gipa(VK_NULL_HANDLE, name) != nullptr);
    for (const char *name : {"vkCreateDevice", "vkDestroyInstance",
            "vkEnumeratePhysicalDevices", "vkQueueSubmit", "vkNotACommand"})
        CHECK(self, icd_gipa(VK_NULL_HANDLE, name) == nullptr);

    auto version = proc<PFN_vkEnumerateInstanceVersion>(icd_gipa, nullptr, "vkEnumerateInstanceVersion");
    NEED("vkEnumerateInstanceVersion", version);
    uint32_t api = 0;
    CHECK("vkEnumerateInstanceVersion", version(&api) == VK_SUCCESS && api == VK_API_VERSION_1_0);

    const char *ext = "vkEnumerateInstanceExtensionProperties";
    auto extensions = proc<PFN_vkEnumerateInstanceExtensionProperties>(icd_gipa, nullptr, ext);
    NEED(ext, extensions);
    uint32_t count = 0;
    CHECK(ext, extensions(nullptr, &count, nullptr) == VK_SUCCESS && count >= 2);
    std::vector<VkExtensionProperties> list(count);
    CHECK(ext, extensions(nullptr, &count, list.data()) == VK_SUCCESS && count == list.size());
    CHECK(ext, has_extension(list, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME));
    CHECK(ext, has_extension(list, VK_KHR_DEVICE_GROUP_CREATION_EXTENSION_NAME));
    uint32_t one = 1;
    VkExtensionProperties first{};
    CHECK(ext, extensions(nullptr, &one, &first) == VK_INCOMPLETE && one == 1 &&
        first.extensionName[0] && first.specVersion);
    uint32_t none = 0;
    CHECK(ext, extensions(nullptr, &none, &first) == VK_INCOMPLETE && none == 0);
    CHECK(ext, extensions("VK_LAYER_missing", &count, nullptr) == VK_ERROR_LAYER_NOT_PRESENT);

    const char *layers_name = "vkEnumerateInstanceLayerProperties";
    auto layers = proc<PFN_vkEnumerateInstanceLayerProperties>(icd_gipa, nullptr, layers_name);
    NEED(layers_name, layers);
    uint32_t layer_count = 7;
    CHECK(layers_name, layers(&layer_count, nullptr) == VK_SUCCESS && layer_count == 0);

    const char *create_name = "vkCreateInstance";
    auto create = proc<PFN_vkCreateInstance>(icd_gipa, nullptr, create_name);
    NEED(create_name, create);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstance instance = VK_NULL_HANDLE;
    const Names no_extensions, unknown_extension{"VK_KHR_not_an_extension"};
    auto info = instance_info(&app, no_extensions, nullptr);
    CHECK(create_name, create(&info, nullptr, &instance) == VK_ERROR_INCOMPATIBLE_DRIVER && !instance);
    app.apiVersion = VK_API_VERSION_1_0;
    info = instance_info(&app, unknown_extension, nullptr);
    CHECK(create_name, create(&info, nullptr, &instance) == VK_ERROR_EXTENSION_NOT_PRESENT && !instance);
    info = instance_info(&app, no_extensions, nullptr);
    const char *layer = "VK_LAYER_missing";
    info.enabledLayerCount = 1;
    info.ppEnabledLayerNames = &layer;
    CHECK(create_name, create(&info, nullptr, &instance) == VK_ERROR_LAYER_NOT_PRESENT && !instance);

    Allocator allocator;
    info = instance_info(&app, no_extensions, nullptr);
    allocator.fail_after = 0;
    CHECK(create_name, create(&info, &allocator.callbacks, &instance) ==
        VK_ERROR_OUT_OF_HOST_MEMORY && !instance && allocator.live == 0);
    allocator.fail_after = -1;
    NEED(create_name, create(&info, &allocator.callbacks, &instance) == VK_SUCCESS && instance);
    CHECK(create_name, allocator.live > 0);
    // Without enabled instance extensions their commands stay unavailable.
    for (const char *name : {"vkGetPhysicalDeviceFeatures2KHR",
            "vkGetPhysicalDeviceProperties2KHR", "vkGetPhysicalDeviceQueueFamilyProperties2KHR",
            "vkEnumeratePhysicalDeviceGroupsKHR"})
        CHECK(self, icd_gipa(instance, name) == nullptr);
    auto destroy = proc<PFN_vkDestroyInstance>(icd_gipa, instance, "vkDestroyInstance");
    NEED("vkDestroyInstance", destroy);
    destroy(VK_NULL_HANDLE, nullptr);
    destroy(instance, &allocator.callbacks);
    CHECK("vkDestroyInstance", allocator.live == 0);
}

struct Instance {
    VkInstance handle = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkQueueFlags queue_flags = 0;
};

// Vulkan requires robustBufferAccess to be VK_TRUE. This driver reports
// VK_FALSE and has no shader path that bounds-checks buffer accesses, so this
// is a recorded defect: neither value is asserted. Every other feature is
// optional. A transfer-only device supports none of them; a device with a
// graphics queue may offer the two its draw commands implement,
// multiDrawIndirect and fillModeNonSolid, which depend on the miniport.
void check_features(const char *command, const VkPhysicalDeviceFeatures &features,
    VkQueueFlags queue_flags)
{
    constexpr size_t count = sizeof(features) / sizeof(VkBool32);
    static_assert(offsetof(VkPhysicalDeviceFeatures, robustBufferAccess) == 0, "first member");
    VkBool32 values[count];
    std::memcpy(values, &features, sizeof(features));
    unsigned unwritten = 0, unsupported = 0;
    for (size_t i = 0; i < count; ++i) {
        if (values[i] != VK_TRUE && values[i] != VK_FALSE) ++unwritten;
        const size_t at = i * sizeof(VkBool32);
        const bool graphics_feature = (queue_flags & VK_QUEUE_GRAPHICS_BIT) &&
            (at == offsetof(VkPhysicalDeviceFeatures, multiDrawIndirect) ||
             at == offsetof(VkPhysicalDeviceFeatures, fillModeNonSolid));
        if (i && values[i] != VK_FALSE && !graphics_feature) ++unsupported;
    }
    check(command, !unwritten, "every feature written", __LINE__);
    check(command, !unsupported, "optional features reported unsupported", __LINE__);
    say("defect command=%s robustBufferAccess=%u required=1 (not asserted)\n", command,
        features.robustBufferAccess);
}

bool use_discovery = false;

Instance create_loader_instance(uint32_t api, const std::vector<const char *> &requested,
    const VkAllocationCallbacks *allocator)
{
    VkDirectDriverLoadingInfoLUNARG driver{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    driver.pfnGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddrLUNARG>(
        reinterpret_cast<void *>(icd_gipa));
    VkDirectDriverLoadingListLUNARG list{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
    list.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
    list.driverCount = 1;
    list.pDrivers = &driver;
    std::vector<const char *> extensions = requested;
    if (!use_discovery) extensions.push_back(VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "osvgpu-core-basics";
    app.apiVersion = api;
    const auto info = instance_info(&app, extensions, use_discovery ? nullptr : &list);
    Instance out;
    auto create = proc<PFN_vkCreateInstance>(loader_gipa, nullptr, "vkCreateInstance");
    NEED("vkCreateInstance", create);
    const VkResult result = create(&info, allocator, &out.handle);
    if (result != VK_SUCCESS) say("vkCreateInstance returned %d\n", result);
    NEED("vkCreateInstance", result == VK_SUCCESS && out.handle);
    return out;
}

#define INST(name) auto name = proc<PFN_vk##name>(loader_gipa, instance.handle, "vk" #name)

void instance_and_physical_checks(Instance &instance)
{
    section("physical-device");
    INST(EnumeratePhysicalDevices);
    NEED("vkEnumeratePhysicalDevices", EnumeratePhysicalDevices);
    uint32_t count = 0;
    NEED("vkEnumeratePhysicalDevices",
        EnumeratePhysicalDevices(instance.handle, &count, nullptr) == VK_SUCCESS && count >= 1);
    std::vector<VkPhysicalDevice> devices(count);
    CHECK("vkEnumeratePhysicalDevices",
        EnumeratePhysicalDevices(instance.handle, &count, devices.data()) == VK_SUCCESS);
    uint32_t zero = 0;
    VkPhysicalDevice untouched = VK_NULL_HANDLE;
    CHECK("vkEnumeratePhysicalDevices",
        EnumeratePhysicalDevices(instance.handle, &zero, &untouched) == VK_INCOMPLETE &&
        zero == 0 && !untouched);
    std::vector<VkPhysicalDevice> again(count);
    CHECK("vkEnumeratePhysicalDevices",
        EnumeratePhysicalDevices(instance.handle, &count, again.data()) == VK_SUCCESS &&
        again == devices);

    INST(GetPhysicalDeviceProperties);
    NEED("vkGetPhysicalDeviceProperties", GetPhysicalDeviceProperties);
    unsigned matches = 0;
    VkPhysicalDeviceProperties properties{};
    for (VkPhysicalDevice candidate : devices) {
        VkPhysicalDeviceProperties p{};
        GetPhysicalDeviceProperties(candidate, &p);
        say("physical name=\"%s\" vendor=0x%04x device=0x%04x type=%d api=0x%x\n",
            p.deviceName, p.vendorID, p.deviceID, p.deviceType, p.apiVersion);
        if (p.vendorID == 0x10de && std::strstr(p.deviceName, "Open Source vGPU")) {
            instance.physical = candidate;
            properties = p;
            ++matches;
        }
    }
    NEED("vkGetPhysicalDeviceProperties", matches == 1);
    CHECK("vkGetPhysicalDeviceProperties", properties.deviceID == 0x26b1 &&
        properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU &&
        VK_API_VERSION_MAJOR(properties.apiVersion) == 1 &&
        VK_API_VERSION_MINOR(properties.apiVersion) == 0);
    CHECK("vkGetPhysicalDeviceProperties", properties.limits.maxMemoryAllocationCount > 0 &&
        properties.limits.nonCoherentAtomSize > 0 && properties.limits.minMemoryMapAlignment >= 64);

    INST(GetPhysicalDeviceFeatures);
    NEED("vkGetPhysicalDeviceFeatures", GetPhysicalDeviceFeatures);
    VkPhysicalDeviceFeatures features;
    std::memset(&features, 0xa5, sizeof(features));
    GetPhysicalDeviceFeatures(instance.physical, &features);

    const char *queues_name = "vkGetPhysicalDeviceQueueFamilyProperties";
    INST(GetPhysicalDeviceQueueFamilyProperties);
    NEED(queues_name, GetPhysicalDeviceQueueFamilyProperties);
    uint32_t families = 0;
    GetPhysicalDeviceQueueFamilyProperties(instance.physical, &families, nullptr);
    NEED(queues_name, families >= 1);
    std::vector<VkQueueFamilyProperties> queue_families(families);
    uint32_t written = families;
    GetPhysicalDeviceQueueFamilyProperties(instance.physical, &written, queue_families.data());
    CHECK(queues_name, written == families);
    CHECK(queues_name, (queue_families[0].queueFlags & VK_QUEUE_TRANSFER_BIT) &&
        queue_families[0].queueCount >= 1);
    for (const auto &family : queue_families) instance.queue_flags |= family.queueFlags;
    say("queue-family families=%u flags=0x%x count=%u\n", families,
        queue_families[0].queueFlags, queue_families[0].queueCount);
    check_features("vkGetPhysicalDeviceFeatures", features, instance.queue_flags);
    uint32_t no_capacity = 0;
    VkQueueFamilyProperties guard{};
    GetPhysicalDeviceQueueFamilyProperties(instance.physical, &no_capacity, &guard);
    CHECK(queues_name, no_capacity == 0 && !guard.queueFlags);

    const char *ext_name = "vkEnumerateDeviceExtensionProperties";
    INST(EnumerateDeviceExtensionProperties);
    NEED(ext_name, EnumerateDeviceExtensionProperties);
    uint32_t extension_count = 0;
    NEED(ext_name, EnumerateDeviceExtensionProperties(instance.physical, nullptr,
        &extension_count, nullptr) == VK_SUCCESS && extension_count >= 2);
    std::vector<VkExtensionProperties> extensions(extension_count);
    CHECK(ext_name, EnumerateDeviceExtensionProperties(instance.physical, nullptr,
        &extension_count, extensions.data()) == VK_SUCCESS);
    for (const auto &item : extensions)
        say("device-extension %s %u\n", item.extensionName, item.specVersion);
    CHECK(ext_name, has_extension(extensions, VK_KHR_MAINTENANCE1_EXTENSION_NAME));
    CHECK(ext_name, has_extension(extensions, VK_EXT_TOOLING_INFO_EXTENSION_NAME));
    uint32_t partial = 1;
    VkExtensionProperties single{};
    CHECK(ext_name, EnumerateDeviceExtensionProperties(instance.physical, nullptr,
        &partial, &single) == VK_INCOMPLETE && partial == 1 && single.extensionName[0]);

    const char *layer_name = "vkEnumerateDeviceLayerProperties";
    INST(EnumerateDeviceLayerProperties);
    NEED(layer_name, EnumerateDeviceLayerProperties);
    uint32_t layers = 99;
    CHECK(layer_name, EnumerateDeviceLayerProperties(instance.physical, &layers, nullptr) == VK_SUCCESS);
    // The loader reports the application's active layers here; none are enabled.
    CHECK(layer_name, layers == 0);

    section("properties2-khr");
    INST(GetPhysicalDeviceFeatures2KHR);
    NEED("vkGetPhysicalDeviceFeatures2KHR", GetPhysicalDeviceFeatures2KHR);
    VkPhysicalDeviceFeatures2 features2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    std::memset(&features2.features, 0xa5, sizeof(features2.features));
    GetPhysicalDeviceFeatures2KHR(instance.physical, &features2);
    CHECK("vkGetPhysicalDeviceFeatures2KHR",
        features2.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 && !features2.pNext &&
        !std::memcmp(&features2.features, &features, sizeof(features)));
    check_features("vkGetPhysicalDeviceFeatures2KHR", features2.features, instance.queue_flags);

    INST(GetPhysicalDeviceProperties2KHR);
    NEED("vkGetPhysicalDeviceProperties2KHR", GetPhysicalDeviceProperties2KHR);
    VkPhysicalDeviceProperties2 properties2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    GetPhysicalDeviceProperties2KHR(instance.physical, &properties2);
    CHECK("vkGetPhysicalDeviceProperties2KHR",
        properties2.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 &&
        !std::strcmp(properties2.properties.deviceName, properties.deviceName) &&
        properties2.properties.vendorID == properties.vendorID &&
        properties2.properties.deviceID == properties.deviceID &&
        properties2.properties.apiVersion == properties.apiVersion &&
        !std::memcmp(&properties2.properties.limits, &properties.limits, sizeof(properties.limits)));

    const char *q2 = "vkGetPhysicalDeviceQueueFamilyProperties2KHR";
    INST(GetPhysicalDeviceQueueFamilyProperties2KHR);
    NEED(q2, GetPhysicalDeviceQueueFamilyProperties2KHR);
    uint32_t families2 = 0;
    GetPhysicalDeviceQueueFamilyProperties2KHR(instance.physical, &families2, nullptr);
    NEED(q2, families2 == families);
    std::vector<VkQueueFamilyProperties2> list2(families2,
        VkQueueFamilyProperties2{VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2, nullptr, {}});
    GetPhysicalDeviceQueueFamilyProperties2KHR(instance.physical, &families2, list2.data());
    CHECK(q2, families2 == families &&
        list2[0].sType == VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2 &&
        !std::memcmp(&list2[0].queueFamilyProperties, &queue_families[0], sizeof(queue_families[0])));

    const char *groups_name = "vkEnumeratePhysicalDeviceGroupsKHR";
    INST(EnumeratePhysicalDeviceGroupsKHR);
    NEED(groups_name, EnumeratePhysicalDeviceGroupsKHR);
    uint32_t group_count = 0;
    NEED(groups_name, EnumeratePhysicalDeviceGroupsKHR(instance.handle, &group_count, nullptr) ==
        VK_SUCCESS && group_count == count);
    std::vector<VkPhysicalDeviceGroupProperties> groups(group_count,
        VkPhysicalDeviceGroupProperties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES,
            nullptr, 0, {}, VK_TRUE});
    CHECK(groups_name, EnumeratePhysicalDeviceGroupsKHR(instance.handle, &group_count,
        groups.data()) == VK_SUCCESS);
    CHECK(groups_name, groups[0].physicalDeviceCount == 1 &&
        groups[0].physicalDevices[0] == devices[0] && !groups[0].subsetAllocation);
    uint32_t no_groups = 0;
    CHECK(groups_name, EnumeratePhysicalDeviceGroupsKHR(instance.handle, &no_groups,
        groups.data()) == VK_INCOMPLETE && no_groups == 0);

    const char *tools_name = "vkGetPhysicalDeviceToolPropertiesEXT";
    INST(GetPhysicalDeviceToolPropertiesEXT);
    NEED(tools_name, GetPhysicalDeviceToolPropertiesEXT);
    uint32_t tools = 5;
    CHECK(tools_name, GetPhysicalDeviceToolPropertiesEXT(instance.physical, &tools, nullptr) ==
        VK_SUCCESS && tools == 0);
}

struct Device {
    VkDevice handle = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    PFN_vkGetDeviceProcAddr gdpa = nullptr;
    template <class T> T load(const char *name) const
    {
        PFN_vkVoidFunction raw = gdpa(handle, name);
        T typed = nullptr;
        std::memcpy(&typed, &raw, sizeof(typed));
        return typed;
    }
};

#define DEVICE_COMMANDS(X) \
    X(DestroyDevice) X(GetDeviceProcAddr) X(GetDeviceQueue) X(QueueSubmit) X(QueueWaitIdle) \
    X(DeviceWaitIdle) X(CreateFence) X(DestroyFence) X(ResetFences) X(GetFenceStatus) \
    X(WaitForFences) X(CreateSemaphore) X(DestroySemaphore) X(CreateCommandPool) \
    X(DestroyCommandPool) X(ResetCommandPool) X(AllocateCommandBuffers) X(FreeCommandBuffers) \
    X(BeginCommandBuffer) X(EndCommandBuffer) X(ResetCommandBuffer) X(CreateEvent) \
    X(DestroyEvent) X(GetEventStatus) X(SetEvent) X(ResetEvent) X(TrimCommandPoolKHR) \
    X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) X(AllocateMemory) \
    X(FreeMemory) X(BindBufferMemory) X(MapMemory) X(UnmapMemory) X(CmdCopyBuffer) \
    X(CmdPipelineBarrier) X(CmdExecuteCommands)

struct Commands {
#define DECLARE(name) PFN_vk##name name = nullptr;
    DEVICE_COMMANDS(DECLARE)
#undef DECLARE
};

PFN_vkCreateDevice create_device_command;

VkDeviceCreateInfo device_info(const VkDeviceQueueCreateInfo *, Names &&,
    const VkPhysicalDeviceFeatures *) = delete;
VkDeviceCreateInfo device_info(const VkDeviceQueueCreateInfo *queue,
    const Names &extensions, const VkPhysicalDeviceFeatures *features)
{
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = queue;
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    info.pEnabledFeatures = features;
    return info;
}

Device device_checks(Instance &instance, Commands &vk, const VkAllocationCallbacks *allocator)
{
    section("device");
    create_device_command = proc<PFN_vkCreateDevice>(loader_gipa, instance.handle, "vkCreateDevice");
    NEED("vkCreateDevice", create_device_command);
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;

    VkDevice rejected = VK_NULL_HANDLE;
    const Names no_extensions, unknown_extension{"VK_KHR_not_an_extension"};
    auto bad = device_info(&queue, unknown_extension, nullptr);
    CHECK("vkCreateDevice", create_device_command(instance.physical, &bad, nullptr, &rejected) ==
        VK_ERROR_EXTENSION_NOT_PRESENT);
    VkPhysicalDeviceFeatures wanted{};
    wanted.geometryShader = VK_TRUE;
    bad = device_info(&queue, no_extensions, &wanted);
    rejected = VK_NULL_HANDLE;
    CHECK("vkCreateDevice", create_device_command(instance.physical, &bad, nullptr, &rejected) ==
        VK_ERROR_FEATURE_NOT_PRESENT);

    const std::vector<const char *> enabled{VK_KHR_MAINTENANCE1_EXTENSION_NAME,
        VK_EXT_TOOLING_INFO_EXTENSION_NAME};
    const auto info = device_info(&queue, enabled, nullptr);
    Device device;
    const VkResult result = create_device_command(instance.physical, &info, allocator, &device.handle);
    if (result != VK_SUCCESS) say("vkCreateDevice returned %d\n", result);
    NEED("vkCreateDevice", result == VK_SUCCESS && device.handle);

    device.gdpa = proc<PFN_vkGetDeviceProcAddr>(loader_gipa, instance.handle, "vkGetDeviceProcAddr");
    NEED("vkGetDeviceProcAddr", device.gdpa);
#define LOAD(name) vk.name = device.load<PFN_vk##name>("vk" #name); \
    CHECK("vkGetDeviceProcAddr", vk.name != nullptr);
    DEVICE_COMMANDS(LOAD)
#undef LOAD
    NEED("vkGetDeviceProcAddr", vk.DestroyDevice && vk.GetDeviceQueue && vk.QueueSubmit &&
        vk.CreateCommandPool && vk.CreateFence && vk.CreateEvent && vk.CreateSemaphore);
    for (const char *name : {"vkNotACommand", "vkCreateInstance",
            "vkEnumeratePhysicalDevices", "vkCreateDevice"})
        CHECK("vkGetDeviceProcAddr", device.gdpa(device.handle, name) == nullptr);

    vk.GetDeviceQueue(device.handle, 0, 0, &device.queue);
    NEED("vkGetDeviceQueue", device.queue);
    VkQueue again = VK_NULL_HANDLE;
    vk.GetDeviceQueue(device.handle, 0, 0, &again);
    CHECK("vkGetDeviceQueue", again == device.queue);
    return device;
}

// The loader can answer or emulate these on its own, so they are also called on
// the driver directly. The instance enables both instance extensions.
void direct_query_checks(VkInstance instance, VkPhysicalDevice physical)
{
    section("icd-queries");
    const char *layer_name = "vkEnumerateDeviceLayerProperties";
    auto layers = proc<PFN_vkEnumerateDeviceLayerProperties>(icd_gipa, instance, layer_name);
    NEED(layer_name, layers);
    uint32_t layer_count = 9;
    CHECK(layer_name, layers(physical, &layer_count, nullptr) == VK_SUCCESS && layer_count == 0);

    auto properties = proc<PFN_vkGetPhysicalDeviceProperties>(icd_gipa, instance,
        "vkGetPhysicalDeviceProperties");
    NEED("vkGetPhysicalDeviceProperties", properties);
    VkPhysicalDeviceProperties base{};
    properties(physical, &base);

    auto core_queues = proc<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(icd_gipa, instance,
        "vkGetPhysicalDeviceQueueFamilyProperties");
    NEED("vkGetPhysicalDeviceQueueFamilyProperties", core_queues);
    uint32_t core_families = 1;
    VkQueueFamilyProperties core_family{};
    core_queues(physical, &core_families, &core_family);
    NEED("vkGetPhysicalDeviceQueueFamilyProperties", core_families == 1 &&
        (core_family.queueFlags & VK_QUEUE_TRANSFER_BIT));

    const char *features_name = "vkGetPhysicalDeviceFeatures2KHR";
    auto features2 = proc<PFN_vkGetPhysicalDeviceFeatures2KHR>(icd_gipa, instance, features_name);
    NEED(features_name, features2);
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    std::memset(&features.features, 0xa5, sizeof(features.features));
    features2(physical, &features);
    CHECK(features_name, features.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 &&
        !features.pNext);
    check_features(features_name, features.features, core_family.queueFlags);

    const char *properties_name = "vkGetPhysicalDeviceProperties2KHR";
    auto properties2 = proc<PFN_vkGetPhysicalDeviceProperties2KHR>(icd_gipa, instance, properties_name);
    NEED(properties_name, properties2);
    VkPhysicalDeviceProperties2 wide{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    properties2(physical, &wide);
    CHECK(properties_name, wide.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 &&
        wide.properties.vendorID == 0x10de && wide.properties.deviceID == base.deviceID &&
        !std::strcmp(wide.properties.deviceName, base.deviceName));

    const char *queues_name = "vkGetPhysicalDeviceQueueFamilyProperties2KHR";
    auto queues2 = proc<PFN_vkGetPhysicalDeviceQueueFamilyProperties2KHR>(icd_gipa, instance, queues_name);
    NEED(queues_name, queues2);
    uint32_t families = 0;
    queues2(physical, &families, nullptr);
    CHECK(queues_name, families == 1);
    VkQueueFamilyProperties2 family{VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2, nullptr, {}};
    families = 1;
    queues2(physical, &families, &family);
    CHECK(queues_name, families == 1 &&
        family.sType == VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2 &&
        family.queueFamilyProperties.queueFlags == core_family.queueFlags &&
        family.queueFamilyProperties.queueCount == 1);

    const char *groups_name = "vkEnumeratePhysicalDeviceGroupsKHR";
    auto groups = proc<PFN_vkEnumeratePhysicalDeviceGroupsKHR>(icd_gipa, instance, groups_name);
    NEED(groups_name, groups);
    uint32_t group_count = 0;
    CHECK(groups_name, groups(instance, &group_count, nullptr) == VK_SUCCESS && group_count == 1);
    VkPhysicalDeviceGroupProperties group{};
    group.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES;
    group.subsetAllocation = VK_TRUE;
    CHECK(groups_name, groups(instance, &group_count, &group) == VK_SUCCESS && group_count == 1 &&
        group.physicalDeviceCount == 1 && group.physicalDevices[0] == physical &&
        !group.subsetAllocation);

    const char *tools_name = "vkGetPhysicalDeviceToolPropertiesEXT";
    auto tools = proc<PFN_vkGetPhysicalDeviceToolPropertiesEXT>(icd_gipa, instance, tools_name);
    NEED(tools_name, tools);
    uint32_t tool_count = 3;
    CHECK(tools_name, tools(physical, &tool_count, nullptr) == VK_SUCCESS && tool_count == 0);
}

// The driver's own vkGetDeviceProcAddr, without the loader in front of it.
void direct_device_checks()
{
    section("icd-device");
    auto create = proc<PFN_vkCreateInstance>(icd_gipa, nullptr, "vkCreateInstance");
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_0;
    const Names both{VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
        VK_KHR_DEVICE_GROUP_CREATION_EXTENSION_NAME};
    const auto info = instance_info(&app, both, nullptr);
    VkInstance instance = VK_NULL_HANDLE;
    NEED("vkCreateInstance", create(&info, nullptr, &instance) == VK_SUCCESS);
    auto enumerate = proc<PFN_vkEnumeratePhysicalDevices>(icd_gipa, instance, "vkEnumeratePhysicalDevices");
    auto create_device = proc<PFN_vkCreateDevice>(icd_gipa, instance, "vkCreateDevice");
    auto gdpa = proc<PFN_vkGetDeviceProcAddr>(icd_gipa, instance, "vkGetDeviceProcAddr");
    auto destroy_instance = proc<PFN_vkDestroyInstance>(icd_gipa, instance, "vkDestroyInstance");
    NEED("vkGetDeviceProcAddr", enumerate && create_device && gdpa && destroy_instance);
    uint32_t count = 1;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    const VkResult enumerated = enumerate(instance, &count, &physical);
    NEED("vkEnumeratePhysicalDevices", (enumerated == VK_SUCCESS || enumerated == VK_INCOMPLETE) &&
        count == 1 && physical);
    direct_query_checks(instance, physical);
    section("icd-device");
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    // The loader validates extension names itself; this is the driver's answer.
    const Names no_extensions, unknown_extension{"VK_KHR_not_an_extension"};
    VkDevice device = VK_NULL_HANDLE;
    const auto unknown = device_info(&queue, unknown_extension, nullptr);
    CHECK("vkCreateDevice", create_device(physical, &unknown, nullptr, &device) ==
        VK_ERROR_EXTENSION_NOT_PRESENT && !device);
    VkPhysicalDeviceFeatures wanted{};
    wanted.geometryShader = VK_TRUE;
    const auto unsupported = device_info(&queue, no_extensions, &wanted);
    CHECK("vkCreateDevice", create_device(physical, &unsupported, nullptr, &device) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !device);
    const auto device_create = device_info(&queue, no_extensions, nullptr);
    NEED("vkCreateDevice", create_device(physical, &device_create, nullptr, &device) == VK_SUCCESS);
    CHECK("vkGetDeviceProcAddr", gdpa(device, "vkGetDeviceProcAddr") ==
        reinterpret_cast<PFN_vkVoidFunction>(gdpa));
    // maintenance1 is not enabled on this device.
    CHECK("vkGetDeviceProcAddr", gdpa(device, "vkTrimCommandPoolKHR") == nullptr);
    CHECK("vkGetDeviceProcAddr", gdpa(device, "vkCreateInstance") == nullptr);
    CHECK("vkGetDeviceProcAddr", gdpa(device, "vkNotACommand") == nullptr);
    PFN_vkVoidFunction raw = gdpa(device, "vkDestroyDevice");
    PFN_vkDestroyDevice destroy_device = nullptr;
    std::memcpy(&destroy_device, &raw, sizeof(destroy_device));
    NEED("vkDestroyDevice", destroy_device);
    destroy_device(device, nullptr);
    destroy_instance(instance, nullptr);
}

void fence_checks(const Device &device, const Commands &vk)
{
    section("fence");
    Allocator allocator;
    VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence unsignaled = VK_NULL_HANDLE, signaled = VK_NULL_HANDLE;
    allocator.fail_after = 0;
    CHECK("vkCreateFence", vk.CreateFence(device.handle, &info, &allocator.callbacks,
        &unsignaled) == VK_ERROR_OUT_OF_HOST_MEMORY && allocator.live == 0);
    allocator.fail_after = -1;
    NEED("vkCreateFence", vk.CreateFence(device.handle, &info, &allocator.callbacks,
        &unsignaled) == VK_SUCCESS && allocator.live == 1);
    info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    NEED("vkCreateFence", vk.CreateFence(device.handle, &info, &allocator.callbacks,
        &signaled) == VK_SUCCESS && allocator.live == 2 && signaled != unsignaled);
    CHECK("vkGetFenceStatus", vk.GetFenceStatus(device.handle, unsignaled) == VK_NOT_READY);
    CHECK("vkGetFenceStatus", vk.GetFenceStatus(device.handle, signaled) == VK_SUCCESS);
    CHECK("vkWaitForFences", vk.WaitForFences(device.handle, 1, &unsignaled, VK_TRUE, 0) == VK_TIMEOUT);
    CHECK("vkWaitForFences", vk.WaitForFences(device.handle, 1, &signaled, VK_TRUE, 0) == VK_SUCCESS);
    const VkFence both[2] = {unsignaled, signaled};
    CHECK("vkWaitForFences", vk.WaitForFences(device.handle, 2, both, VK_FALSE, 0) == VK_SUCCESS);
    CHECK("vkWaitForFences", vk.WaitForFences(device.handle, 2, both, VK_TRUE, 1000000) == VK_TIMEOUT);
    const ULONGLONG before = GetTickCount64();
    CHECK("vkWaitForFences", vk.WaitForFences(device.handle, 1, &unsignaled, VK_TRUE,
        100000000ull) == VK_TIMEOUT);
    const ULONGLONG elapsed = GetTickCount64() - before;
    say("fence-timeout requested_ms=100 elapsed_ms=%llu\n",
        static_cast<unsigned long long>(elapsed));
    CHECK("vkWaitForFences", elapsed >= 80 && elapsed < 2000);
    CHECK("vkResetFences", vk.ResetFences(device.handle, 2, both) == VK_SUCCESS);
    CHECK("vkResetFences", vk.GetFenceStatus(device.handle, signaled) == VK_NOT_READY &&
        vk.GetFenceStatus(device.handle, unsignaled) == VK_NOT_READY);

    // A fence on an empty submission, waited on by another thread.
    struct Waiter {
        const Device *device;
        const Commands *vk;
        VkFence fence;
        VkResult result;
    } waiter{&device, &vk, unsignaled, VK_ERROR_UNKNOWN};
    HANDLE thread = CreateThread(nullptr, 0, [](void *argument) -> DWORD {
        auto *w = static_cast<Waiter *>(argument);
        w->result = w->vk->WaitForFences(w->device->handle, 1, &w->fence, VK_TRUE, 5000000000ull);
        return 0;
    }, &waiter, 0, nullptr);
    NEED("vkWaitForFences", thread);
    Sleep(100);
    CHECK("vkWaitForFences", WaitForSingleObject(thread, 0) == WAIT_TIMEOUT);
    CHECK("vkQueueSubmit", vk.QueueSubmit(device.queue, 0, nullptr, unsignaled) == VK_SUCCESS);
    CHECK("vkWaitForFences", WaitForSingleObject(thread, 6000) == WAIT_OBJECT_0 &&
        waiter.result == VK_SUCCESS);
    CloseHandle(thread);
    CHECK("vkGetFenceStatus", vk.GetFenceStatus(device.handle, unsignaled) == VK_SUCCESS);

    vk.DestroyFence(device.handle, VK_NULL_HANDLE, nullptr);
    vk.DestroyFence(device.handle, unsignaled, &allocator.callbacks);
    vk.DestroyFence(device.handle, signaled, &allocator.callbacks);
    CHECK("vkDestroyFence", allocator.live == 0);
}

void event_checks(const Device &device, const Commands &vk)
{
    section("event");
    Allocator allocator;
    VkEventCreateInfo info{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
    VkEvent event = VK_NULL_HANDLE;
    allocator.fail_after = 0;
    CHECK("vkCreateEvent", vk.CreateEvent(device.handle, &info, &allocator.callbacks, &event) ==
        VK_ERROR_OUT_OF_HOST_MEMORY && allocator.live == 0);
    allocator.fail_after = -1;
    std::vector<VkEvent> events(64);
    for (auto &item : events)
        NEED("vkCreateEvent", vk.CreateEvent(device.handle, &info, &allocator.callbacks, &item) ==
            VK_SUCCESS && item);
    CHECK("vkCreateEvent", allocator.live == 64);
    for (auto item : events)
        CHECK("vkGetEventStatus", vk.GetEventStatus(device.handle, item) == VK_EVENT_RESET);
    for (size_t i = 0; i < events.size(); i += 2)
        CHECK("vkSetEvent", vk.SetEvent(device.handle, events[i]) == VK_SUCCESS);
    for (size_t i = 0; i < events.size(); ++i)
        CHECK("vkGetEventStatus", vk.GetEventStatus(device.handle, events[i]) ==
            (i % 2 ? VK_EVENT_RESET : VK_EVENT_SET));
    CHECK("vkSetEvent", vk.SetEvent(device.handle, events[0]) == VK_SUCCESS &&
        vk.GetEventStatus(device.handle, events[0]) == VK_EVENT_SET);
    CHECK("vkResetEvent", vk.ResetEvent(device.handle, events[0]) == VK_SUCCESS &&
        vk.GetEventStatus(device.handle, events[0]) == VK_EVENT_RESET);
    CHECK("vkResetEvent", vk.ResetEvent(device.handle, events[0]) == VK_SUCCESS &&
        vk.GetEventStatus(device.handle, events[2]) == VK_EVENT_SET);
    vk.DestroyEvent(device.handle, VK_NULL_HANDLE, nullptr);
    for (auto item : events) vk.DestroyEvent(device.handle, item, &allocator.callbacks);
    CHECK("vkDestroyEvent", allocator.live == 0);
}

void command_pool_checks(const Device &device, const Commands &vk)
{
    section("command-pool");
    Allocator allocator;
    VkCommandPoolCreateInfo info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    info.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT |
        VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VkCommandPool pool = VK_NULL_HANDLE;
    allocator.fail_after = 0;
    CHECK("vkCreateCommandPool", vk.CreateCommandPool(device.handle, &info, &allocator.callbacks,
        &pool) == VK_ERROR_OUT_OF_HOST_MEMORY && allocator.live == 0);
    allocator.fail_after = -1;
    NEED("vkCreateCommandPool", vk.CreateCommandPool(device.handle, &info, &allocator.callbacks,
        &pool) == VK_SUCCESS && pool && allocator.live == 1);

    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = pool;
    allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate.commandBufferCount = 4;
    VkCommandBuffer buffers[4]{};
    // The third of four allocations fails: every output must be null.
    allocator.fail_after = 2;
    std::memset(buffers, 0xa5, sizeof(buffers));
    CHECK("vkAllocateCommandBuffers", vk.AllocateCommandBuffers(device.handle, &allocate,
        buffers) == VK_ERROR_OUT_OF_HOST_MEMORY);
    allocator.fail_after = -1;
    CHECK("vkAllocateCommandBuffers", !buffers[0] && !buffers[1] && !buffers[2] && !buffers[3] &&
        allocator.live == 1);
    NEED("vkAllocateCommandBuffers", vk.AllocateCommandBuffers(device.handle, &allocate,
        buffers) == VK_SUCCESS && allocator.live == 5);
    CHECK("vkAllocateCommandBuffers", buffers[0] && buffers[1] && buffers[2] && buffers[3] &&
        buffers[0] != buffers[1] && buffers[1] != buffers[2] && buffers[2] != buffers[3]);

    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    for (VkCommandBuffer buffer : buffers) {
        CHECK("vkBeginCommandBuffer", vk.BeginCommandBuffer(buffer, &begin) == VK_SUCCESS);
        CHECK("vkEndCommandBuffer", vk.EndCommandBuffer(buffer) == VK_SUCCESS);
    }
    // RENDER_PASS_CONTINUE has no meaning on a primary and must be ignored.
    begin.flags = VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;
    CHECK("vkBeginCommandBuffer", vk.BeginCommandBuffer(buffers[0], &begin) == VK_SUCCESS);
    CHECK("vkEndCommandBuffer", vk.EndCommandBuffer(buffers[0]) == VK_SUCCESS);
    // Implicit reset: begin an executable buffer from a resettable pool.
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    CHECK("vkBeginCommandBuffer", vk.BeginCommandBuffer(buffers[2], &begin) == VK_SUCCESS);
    CHECK("vkEndCommandBuffer", vk.EndCommandBuffer(buffers[2]) == VK_SUCCESS);

    begin.flags = 0;
    VkCommandBufferInheritanceInfo inheritance{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
    allocate.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    allocate.commandBufferCount = 1;
    VkCommandBuffer secondary = VK_NULL_HANDLE;
    NEED("vkAllocateCommandBuffers", vk.AllocateCommandBuffers(device.handle, &allocate,
        &secondary) == VK_SUCCESS && secondary);
    begin.pInheritanceInfo = &inheritance;
    CHECK("vkBeginCommandBuffer", vk.BeginCommandBuffer(secondary, &begin) == VK_SUCCESS);
    CHECK("vkEndCommandBuffer", vk.EndCommandBuffer(secondary) == VK_SUCCESS);

    const VkCommandBuffer freed[3] = {buffers[1], VK_NULL_HANDLE, buffers[2]};
    vk.FreeCommandBuffers(device.handle, pool, 3, freed);
    CHECK("vkFreeCommandBuffers", allocator.live == 4);
    // Destroying the pool releases the buffers that were not freed.
    vk.DestroyCommandPool(device.handle, VK_NULL_HANDLE, nullptr);
    vk.DestroyCommandPool(device.handle, pool, &allocator.callbacks);
    CHECK("vkDestroyCommandPool", allocator.live == 0);

    info.flags = 0;
    NEED("vkCreateCommandPool", vk.CreateCommandPool(device.handle, &info, nullptr, &pool) == VK_SUCCESS);
    vk.DestroyCommandPool(device.handle, pool, nullptr);
}

// vkCreateCommandPool and vkDestroyCommandPool do not require the device to be
// externally synchronized. Every pool and buffer must come back to its
// allocator when several threads use their own pools on one device.
void command_pool_thread_checks(const Device &device, const Commands &vk)
{
    section("command-pool-threads");
    Allocator allocator;
    struct Worker {
        const Device *device;
        const Commands *vk;
        Allocator *allocator;
        std::atomic<unsigned> errors{0};
    } worker{&device, &vk, &allocator};
    constexpr unsigned thread_count = 8, rounds = 4000;
    HANDLE threads[thread_count]{};
    for (unsigned i = 0; i < thread_count; ++i) {
        threads[i] = CreateThread(nullptr, 0, [](void *argument) -> DWORD {
            auto *w = static_cast<Worker *>(argument);
            VkCommandPoolCreateInfo info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
            VkCommandPool held[3]{};
            for (unsigned round = 0; round < rounds; ++round) {
                VkCommandPool &slot = held[round % 3];
                if (slot) w->vk->DestroyCommandPool(w->device->handle, slot, &w->allocator->callbacks);
                slot = VK_NULL_HANDLE;
                if (w->vk->CreateCommandPool(w->device->handle, &info, &w->allocator->callbacks,
                        &slot) != VK_SUCCESS) { ++w->errors; continue; }
                VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
                allocate.commandPool = slot;
                allocate.commandBufferCount = 1;
                VkCommandBuffer buffer = VK_NULL_HANDLE;
                if (w->vk->AllocateCommandBuffers(w->device->handle, &allocate, &buffer) != VK_SUCCESS)
                    ++w->errors;
            }
            for (VkCommandPool pool : held)
                if (pool) w->vk->DestroyCommandPool(w->device->handle, pool, &w->allocator->callbacks);
            return 0;
        }, &worker, 0, nullptr);
        NEED("vkCreateCommandPool", threads[i]);
    }
    NEED("vkCreateCommandPool", WaitForMultipleObjects(thread_count, threads, TRUE, 120000) <
        WAIT_OBJECT_0 + thread_count);
    for (HANDLE thread : threads) CloseHandle(thread);
    say("pool-threads threads=%u rounds=%u errors=%u allocations=%ld live_after=%ld\n",
        thread_count, rounds, worker.errors.load(), allocator.total.load(), allocator.live.load());
    CHECK("vkCreateCommandPool", worker.errors == 0);
    CHECK("vkDestroyCommandPool", allocator.live == 0);
}

// Resetting, freeing and destroying secondaries while primaries of other pools
// are being reset and recorded, on this or other threads. The guard allocator
// makes freed command memory inaccessible and counts every later driver access.
void command_pool_lifetime_checks(const Device &device, const Commands &vk)
{
    section("command-pool-lifetimes");
    const pool_lifetime::Table table{device.handle, vk.CreateCommandPool,
        vk.DestroyCommandPool, vk.ResetCommandPool, vk.AllocateCommandBuffers,
        vk.FreeCommandBuffers, vk.BeginCommandBuffer, vk.EndCommandBuffer,
        vk.ResetCommandBuffer, vk.CmdPipelineBarrier, vk.CmdExecuteCommands};
    NEED("vkResetCommandBuffer", table.complete());
    const auto elsewhere = pool_lifetime::reset_while_recording_elsewhere(table);
    say("reset-while-recording-elsewhere handoffs=%u timeouts=%u errors=%u "
        "freed_memory_reads=%ld live_after=%ld\n", elsewhere.handoffs, elsewhere.timeouts,
        elsewhere.errors, elsewhere.violations, elsewhere.live_after);
    CHECK("vkResetCommandBuffer", elsewhere.setup && elsewhere.handoffs >= 3 &&
        !elsewhere.timeouts && !elsewhere.errors);
    CHECK("vkResetCommandBuffer", elsewhere.violations == 0);
    CHECK("vkResetCommandBuffer", elsewhere.live_after == 0);
    const auto stress = pool_lifetime::cross_pool_stress(table, 400);
    say("cross-pool-stress threads=%u rounds=%u errors=%u unrelated_ended=%u "
        "dependent_ended=%u secondary_resets=%u freed_memory_reads=%ld allocations=%ld "
        "live_after=%ld\n", stress.threads, stress.rounds, stress.errors, stress.unrelated_ended,
        stress.dependent_ended, stress.secondary_resets, stress.violations, stress.allocations,
        stress.live_after);
    CHECK("vkResetCommandPool", !stress.errors);
    CHECK("vkEndCommandBuffer", stress.unrelated_ended == stress.threads * stress.rounds &&
        stress.dependent_ended == stress.threads * stress.rounds);
    CHECK("vkFreeCommandBuffers", stress.violations == 0);
    CHECK("vkDestroyCommandPool", stress.live_after == 0);
}

struct Buffer {
    VkBuffer handle = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint8_t *data = nullptr;
};

// One page, copied from offset zero. These checks qualify queue ordering and
// completion; larger and offset copies belong to the copy-command tests.
constexpr VkDeviceSize buffer_bytes = 4096;

// The host-visible, coherent type of "memory" that "requirements" admits, or
// UINT32_MAX.
uint32_t host_buffer_type(const VkPhysicalDeviceMemoryProperties &memory,
    const VkMemoryRequirements &requirements)
{
    const VkMemoryPropertyFlags flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
        if ((requirements.memoryTypeBits & (1u << i)) &&
            (memory.memoryTypes[i].propertyFlags & flags) == flags) return i;
    return UINT32_MAX;
}

VkBufferCreateInfo buffer_info()
{
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = buffer_bytes;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    return info;
}

Buffer make_buffer(const Instance &instance, const Device &device, const Commands &vk)
{
    INST(GetPhysicalDeviceMemoryProperties);
    VkPhysicalDeviceMemoryProperties memory{};
    GetPhysicalDeviceMemoryProperties(instance.physical, &memory);
    Buffer out;
    const VkBufferCreateInfo info = buffer_info();
    NEED("vkQueueSubmit", vk.CreateBuffer(device.handle, &info, nullptr, &out.handle) == VK_SUCCESS);
    VkMemoryRequirements requirements{};
    vk.GetBufferMemoryRequirements(device.handle, out.handle, &requirements);
    const uint32_t type = host_buffer_type(memory, requirements);
    NEED("vkQueueSubmit", type != UINT32_MAX);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex = type;
    NEED("vkQueueSubmit", vk.AllocateMemory(device.handle, &allocate, nullptr, &out.memory) == VK_SUCCESS);
    NEED("vkQueueSubmit", vk.BindBufferMemory(device.handle, out.handle, out.memory, 0) == VK_SUCCESS);
    void *mapped = nullptr;
    NEED("vkQueueSubmit", vk.MapMemory(device.handle, out.memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    out.data = static_cast<uint8_t *>(mapped);
    return out;
}

void destroy_buffer(const Device &device, const Commands &vk, Buffer &buffer)
{
    vk.UnmapMemory(device.handle, buffer.memory);
    vk.DestroyBuffer(device.handle, buffer.handle, nullptr);
    vk.FreeMemory(device.handle, buffer.memory, nullptr);
}

void fill_pattern(uint8_t *data, uint32_t seed)
{
    uint32_t value = seed * 2654435761u + 1u;
    for (VkDeviceSize i = 0; i < buffer_bytes; ++i) {
        value = value * 1664525u + 1013904223u;
        data[i] = static_cast<uint8_t>(value >> 24);
    }
}

// Makes the transfer writes before it visible to host reads after the fence.
void host_barrier(const Commands &vk, VkCommandBuffer buffer)
{
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vk.CmdPipelineBarrier(buffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
}

// Every copy of an earlier command, in this or an earlier command buffer or
// batch, finishes and is visible before the transfers that follow. Submission
// order alone gives no such memory dependency, so each command buffer that
// copies starts with this barrier.
void transfer_barrier(const Commands &vk, VkCommandBuffer buffer)
{
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    vk.CmdPipelineBarrier(buffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
}

void record_copy(const Commands &vk, VkCommandBuffer buffer, const Buffer &source,
    const Buffer &destination)
{
    const VkBufferCopy whole{0, 0, buffer_bytes};
    transfer_barrier(vk, buffer);
    vk.CmdCopyBuffer(buffer, source.handle, destination.handle, 1, &whole);
    host_barrier(vk, buffer);
}

bool untouched_bytes(const Buffer &buffer, uint8_t value)
{
    for (VkDeviceSize i = 0; i < buffer_bytes; ++i)
        if (buffer.data[i] != value) return false;
    return true;
}

bool submit_and_wait(const Device &device, const Commands &vk, VkFence fence,
    uint32_t count, const VkCommandBuffer *commands)
{
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = count;
    submit.pCommandBuffers = commands;
    return vk.ResetFences(device.handle, 1, &fence) == VK_SUCCESS &&
        vk.QueueSubmit(device.queue, 1, &submit, fence) == VK_SUCCESS &&
        vk.WaitForFences(device.handle, 1, &fence, VK_TRUE, 10000000000ull) == VK_SUCCESS;
}

// Reset, observed so that a command returning VK_SUCCESS without resetting
// fails: through what may be done with the buffer afterwards, through the pool
// allocator before any other call, and through what the GPU then executes.
void command_reset_checks(const Instance &instance, const Device &device, const Commands &vk)
{
    section("command-reset");
    Buffer a = make_buffer(instance, device, vk), b = make_buffer(instance, device, vk),
        c = make_buffer(instance, device, vk);
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    NEED("vkCreateFence", vk.CreateFence(device.handle, &fence_info, nullptr, &fence) == VK_SUCCESS);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkCommandBufferBeginInfo once = begin;
    once.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    const auto prepare = [&](uint32_t seed) {
        fill_pattern(a.data, seed);
        std::memset(b.data, 0, buffer_bytes);
        std::memset(c.data, 0x5a, buffer_bytes);
    };
    // A pool without VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT. Its
    // buffers cannot be reset one by one, and vkBeginCommandBuffer is valid
    // only in the initial state, so only vkResetCommandPool can get them there.
    const char *pool_reset = "vkResetCommandPool";
    for (VkCommandPoolResetFlags flags : {VkCommandPoolResetFlags(0),
            VkCommandPoolResetFlags(VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT)}) {
        Allocator allocator;
        VkCommandPoolCreateInfo info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        VkCommandPool pool = VK_NULL_HANDLE;
        NEED("vkCreateCommandPool", vk.CreateCommandPool(device.handle, &info,
            &allocator.callbacks, &pool) == VK_SUCCESS);
        VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        allocate.commandPool = pool;
        allocate.commandBufferCount = 3;
        VkCommandBuffer commands[3]{};
        NEED("vkAllocateCommandBuffers",
            vk.AllocateCommandBuffers(device.handle, &allocate, commands) == VK_SUCCESS);
        const long baseline = allocator.live;
        prepare(2000);
        // Executable, still recording, and invalid after a one-time submit.
        // The copies into c must be discarded by the reset.
        NEED("vkBeginCommandBuffer", vk.BeginCommandBuffer(commands[0], &begin) == VK_SUCCESS);
        record_copy(vk, commands[0], a, c);
        NEED("vkEndCommandBuffer", vk.EndCommandBuffer(commands[0]) == VK_SUCCESS);
        NEED("vkBeginCommandBuffer", vk.BeginCommandBuffer(commands[1], &begin) == VK_SUCCESS);
        record_copy(vk, commands[1], a, c);
        NEED("vkBeginCommandBuffer", vk.BeginCommandBuffer(commands[2], &once) == VK_SUCCESS);
        record_copy(vk, commands[2], a, b);
        NEED("vkEndCommandBuffer", vk.EndCommandBuffer(commands[2]) == VK_SUCCESS);
        NEED("vkQueueSubmit", submit_and_wait(device, vk, fence, 1, &commands[2]));
        NEED("vkQueueSubmit", !std::memcmp(b.data, a.data, buffer_bytes) &&
            untouched_bytes(c, 0x5a) && allocator.live > baseline);
        CHECK(pool_reset, vk.ResetCommandPool(device.handle, pool, flags) == VK_SUCCESS);
        say("pool-reset flags=%u recorded_blocks_left=%ld\n", flags,
            allocator.live - baseline);
        // This driver returns recorded storage at every reset.
        if (flags) CHECK(pool_reset, allocator.live == baseline);
        for (VkCommandBuffer command : commands)
            CHECK(pool_reset, vk.BeginCommandBuffer(command, &begin) == VK_SUCCESS);
        prepare(2001);
        record_copy(vk, commands[0], a, b);
        for (VkCommandBuffer command : commands)
            CHECK(pool_reset, vk.EndCommandBuffer(command) == VK_SUCCESS);
        CHECK(pool_reset, submit_and_wait(device, vk, fence, 3, commands));
        CHECK(pool_reset, !std::memcmp(b.data, a.data, buffer_bytes));
        CHECK(pool_reset, untouched_bytes(c, 0x5a));
        vk.DestroyCommandPool(device.handle, pool, &allocator.callbacks);
        CHECK("vkDestroyCommandPool", allocator.live == 0);
    }

    // vkResetCommandBuffer needs a pool with the individually resettable flag.
    // There vkBeginCommandBuffer resets an executable or invalid buffer by
    // itself, so the telling case is a buffer that is still recording: it can
    // be begun again only if the explicit reset really reset it.
    const char *single = "vkResetCommandBuffer";
    Allocator allocator;
    VkCommandPoolCreateInfo info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VkCommandPool pool = VK_NULL_HANDLE;
    NEED("vkCreateCommandPool", vk.CreateCommandPool(device.handle, &info, &allocator.callbacks,
        &pool) == VK_SUCCESS);
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = pool;
    allocate.commandBufferCount = 1;
    VkCommandBuffer command = VK_NULL_HANDLE;
    NEED("vkAllocateCommandBuffers",
        vk.AllocateCommandBuffers(device.handle, &allocate, &command) == VK_SUCCESS);
    const long baseline = allocator.live;
    const char *const states[] = {"recording", "executable", "invalid"};
    for (unsigned state = 0; state < 3; ++state) {
        for (VkCommandBufferResetFlags flags : {VkCommandBufferResetFlags(0),
                VkCommandBufferResetFlags(VK_COMMAND_BUFFER_RESET_RELEASE_RESOURCES_BIT)}) {
            prepare(3000 + state * 2 + flags);
            CHECK(single, vk.BeginCommandBuffer(command, state == 2 ? &once : &begin) == VK_SUCCESS);
            record_copy(vk, command, a, state == 2 ? b : c);
            if (state >= 1) CHECK(single, vk.EndCommandBuffer(command) == VK_SUCCESS);
            if (state == 2) CHECK(single, submit_and_wait(device, vk, fence, 1, &command));
            CHECK(single, allocator.live > baseline);
            CHECK(single, vk.ResetCommandBuffer(command, flags) == VK_SUCCESS);
            say("buffer-reset from=%s flags=%u recorded_blocks_left=%ld\n", states[state],
                flags, allocator.live - baseline);
            if (flags) CHECK(single, allocator.live == baseline);
            CHECK(single, vk.BeginCommandBuffer(command, &begin) == VK_SUCCESS);
            prepare(3100 + state * 2 + flags);
            record_copy(vk, command, a, b);
            CHECK(single, vk.EndCommandBuffer(command) == VK_SUCCESS);
            CHECK(single, submit_and_wait(device, vk, fence, 1, &command));
            CHECK(single, !std::memcmp(b.data, a.data, buffer_bytes));
            CHECK(single, untouched_bytes(c, 0x5a));
        }
    }
    vk.DestroyCommandPool(device.handle, pool, &allocator.callbacks);
    CHECK("vkDestroyCommandPool", allocator.live == 0);

    // vkTrimCommandPoolKHR must leave command buffers alone: one executable
    // before the trim, and one recorded partly before and partly after it. A
    // trim that does nothing satisfies this too.
    const char *trim = "vkTrimCommandPoolKHR";
    info.flags = 0;
    NEED("vkCreateCommandPool", vk.CreateCommandPool(device.handle, &info, &allocator.callbacks,
        &pool) == VK_SUCCESS);
    allocate.commandPool = pool;
    allocate.commandBufferCount = 2;
    VkCommandBuffer pair[2]{};
    NEED("vkAllocateCommandBuffers",
        vk.AllocateCommandBuffers(device.handle, &allocate, pair) == VK_SUCCESS);
    prepare(4000);
    NEED("vkBeginCommandBuffer", vk.BeginCommandBuffer(pair[0], &begin) == VK_SUCCESS);
    record_copy(vk, pair[0], a, b);
    NEED("vkEndCommandBuffer", vk.EndCommandBuffer(pair[0]) == VK_SUCCESS);
    NEED("vkBeginCommandBuffer", vk.BeginCommandBuffer(pair[1], &begin) == VK_SUCCESS);
    VkMemoryBarrier chain{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    chain.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    chain.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vk.CmdPipelineBarrier(pair[1], VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &chain, 0, nullptr, 0, nullptr);
    vk.TrimCommandPoolKHR(device.handle, pool, 0);
    record_copy(vk, pair[1], b, c);
    CHECK(trim, vk.EndCommandBuffer(pair[1]) == VK_SUCCESS);
    vk.TrimCommandPoolKHR(device.handle, pool, 0);
    CHECK(trim, submit_and_wait(device, vk, fence, 2, pair));
    CHECK(trim, !std::memcmp(b.data, a.data, buffer_bytes));
    CHECK(trim, !std::memcmp(c.data, a.data, buffer_bytes));
    vk.DestroyCommandPool(device.handle, pool, &allocator.callbacks);
    CHECK("vkDestroyCommandPool", allocator.live == 0);

    vk.DestroyFence(device.handle, fence, nullptr);
    destroy_buffer(device, vk, a);
    destroy_buffer(device, vk, b);
    destroy_buffer(device, vk, c);
}

// Real GPU work: copies between buffers, ordered by fences and binary
// semaphores. The idle calls follow synchronous submissions, so here they only
// show that the commands dispatch and succeed on an idle queue.
void submit_checks(const Instance &instance, const Device &device, const Commands &vk)
{
    section("submit");
    Buffer a = make_buffer(instance, device, vk), b = make_buffer(instance, device, vk),
        c = make_buffer(instance, device, vk);
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VkCommandPool pool = VK_NULL_HANDLE;
    NEED("vkCreateCommandPool", vk.CreateCommandPool(device.handle, &pool_info, nullptr, &pool) == VK_SUCCESS);
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = pool;
    allocate.commandBufferCount = 2;
    VkCommandBuffer commands[2]{};
    NEED("vkAllocateCommandBuffers",
        vk.AllocateCommandBuffers(device.handle, &allocate, commands) == VK_SUCCESS);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    const VkBufferCopy whole{0, 0, buffer_bytes};
    NEED("vkBeginCommandBuffer", vk.BeginCommandBuffer(commands[0], &begin) == VK_SUCCESS);
    transfer_barrier(vk, commands[0]);
    vk.CmdCopyBuffer(commands[0], a.handle, b.handle, 1, &whole);
    host_barrier(vk, commands[0]);
    NEED("vkEndCommandBuffer", vk.EndCommandBuffer(commands[0]) == VK_SUCCESS);
    NEED("vkBeginCommandBuffer", vk.BeginCommandBuffer(commands[1], &begin) == VK_SUCCESS);
    transfer_barrier(vk, commands[1]);
    vk.CmdCopyBuffer(commands[1], b.handle, c.handle, 1, &whole);
    host_barrier(vk, commands[1]);
    NEED("vkEndCommandBuffer", vk.EndCommandBuffer(commands[1]) == VK_SUCCESS);

    Allocator allocator;
    VkSemaphoreCreateInfo semaphore_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore first = VK_NULL_HANDLE, second = VK_NULL_HANDLE;
    allocator.fail_after = 0;
    CHECK("vkCreateSemaphore", vk.CreateSemaphore(device.handle, &semaphore_info,
        &allocator.callbacks, &first) == VK_ERROR_OUT_OF_HOST_MEMORY && allocator.live == 0);
    allocator.fail_after = -1;
    NEED("vkCreateSemaphore", vk.CreateSemaphore(device.handle, &semaphore_info,
        &allocator.callbacks, &first) == VK_SUCCESS && first);
    NEED("vkCreateSemaphore", vk.CreateSemaphore(device.handle, &semaphore_info,
        &allocator.callbacks, &second) == VK_SUCCESS && second != first && allocator.live == 2);
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    NEED("vkCreateFence", vk.CreateFence(device.handle, &fence_info, nullptr, &fence) == VK_SUCCESS);

    // Two batches in one call, chained by a semaphore.
    fill_pattern(a.data, 1);
    std::memset(b.data, 0, buffer_bytes);
    std::memset(c.data, 0, buffer_bytes);
    const VkPipelineStageFlags transfer = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo batches[2]{{VK_STRUCTURE_TYPE_SUBMIT_INFO}, {VK_STRUCTURE_TYPE_SUBMIT_INFO}};
    batches[0].commandBufferCount = 1;
    batches[0].pCommandBuffers = &commands[0];
    batches[0].signalSemaphoreCount = 1;
    batches[0].pSignalSemaphores = &first;
    batches[1].waitSemaphoreCount = 1;
    batches[1].pWaitSemaphores = &first;
    batches[1].pWaitDstStageMask = &transfer;
    batches[1].commandBufferCount = 1;
    batches[1].pCommandBuffers = &commands[1];
    say("step=first-chained-submit\n");
    VkResult result = vk.QueueSubmit(device.queue, 2, batches, fence);
    say("step=first-chained-submit-returned %d\n", result);
    if (result != VK_SUCCESS) say("vkQueueSubmit returned %d\n", result);
    NEED("vkQueueSubmit", result == VK_SUCCESS);
    NEED("vkWaitForFences", vk.WaitForFences(device.handle, 1, &fence, VK_TRUE, 10000000000ull) == VK_SUCCESS);
    CHECK("vkQueueSubmit", !std::memcmp(b.data, a.data, buffer_bytes));
    CHECK("vkQueueSubmit", !std::memcmp(c.data, a.data, buffer_bytes));
    CHECK("vkGetFenceStatus", vk.GetFenceStatus(device.handle, fence) == VK_SUCCESS);

    // The same chain split across calls, with a semaphore-only batch relaying
    // one semaphore into the other, repeated with fresh data.
    unsigned good_rounds = 0;
    constexpr unsigned rounds = 128;
    for (unsigned round = 0; round < rounds; ++round) {
        if (vk.ResetFences(device.handle, 1, &fence) != VK_SUCCESS) break;
        fill_pattern(a.data, round + 2);
        if (vk.QueueSubmit(device.queue, 1, &batches[0], VK_NULL_HANDLE) != VK_SUCCESS) break;
        VkSubmitInfo relay{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        relay.waitSemaphoreCount = 1;
        relay.pWaitSemaphores = &first;
        relay.pWaitDstStageMask = &transfer;
        relay.signalSemaphoreCount = 1;
        relay.pSignalSemaphores = &second;
        if (vk.QueueSubmit(device.queue, 1, &relay, VK_NULL_HANDLE) != VK_SUCCESS) break;
        VkSubmitInfo tail = batches[1];
        tail.pWaitSemaphores = &second;
        if (vk.QueueSubmit(device.queue, 1, &tail, fence) != VK_SUCCESS) break;
        if (vk.WaitForFences(device.handle, 1, &fence, VK_TRUE, 10000000000ull) != VK_SUCCESS) break;
        if (!std::memcmp(c.data, a.data, buffer_bytes)) ++good_rounds;
        if (round % 16 == 0) say("step=submit-round %u verified=%u\n", round, good_rounds);
    }
    say("submit-rounds expected=%u verified=%u bytes_per_round=%llu\n", rounds, good_rounds,
        static_cast<unsigned long long>(2 * buffer_bytes));
    CHECK("vkQueueSubmit", good_rounds == rounds);

    fill_pattern(a.data, 1000);
    CHECK("vkQueueSubmit", vk.QueueSubmit(device.queue, 2, batches, VK_NULL_HANDLE) == VK_SUCCESS);
    CHECK("vkQueueWaitIdle", vk.QueueWaitIdle(device.queue) == VK_SUCCESS);
    CHECK("vkQueueWaitIdle", !std::memcmp(c.data, a.data, buffer_bytes));
    fill_pattern(a.data, 1001);
    CHECK("vkQueueSubmit", vk.QueueSubmit(device.queue, 2, batches, VK_NULL_HANDLE) == VK_SUCCESS);
    CHECK("vkDeviceWaitIdle", vk.DeviceWaitIdle(device.handle) == VK_SUCCESS);
    CHECK("vkDeviceWaitIdle", !std::memcmp(c.data, a.data, buffer_bytes));

    vk.DestroySemaphore(device.handle, VK_NULL_HANDLE, nullptr);
    vk.DestroySemaphore(device.handle, first, &allocator.callbacks);
    vk.DestroySemaphore(device.handle, second, &allocator.callbacks);
    CHECK("vkDestroySemaphore", allocator.live == 0);
    vk.DestroyFence(device.handle, fence, nullptr);
    vk.DestroyCommandPool(device.handle, pool, nullptr);
    destroy_buffer(device, vk, a);
    destroy_buffer(device, vk, b);
    destroy_buffer(device, vk, c);
}

// Empty command buffers, empty batches, and vkFreeCommandBuffers arrays with
// null elements, each followed by a byte check of what the queue did.
void empty_work_and_free_array_checks(const Instance &instance, const Device &device,
    const Commands &vk)
{
    section("empty-work-free-array");
    Buffer a = make_buffer(instance, device, vk), b = make_buffer(instance, device, vk),
        c = make_buffer(instance, device, vk);
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    NEED("vkCreateFence", vk.CreateFence(device.handle, &fence_info, nullptr, &fence) == VK_SUCCESS);
    Allocator allocator;
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool pool = VK_NULL_HANDLE;
    NEED("vkCreateCommandPool", vk.CreateCommandPool(device.handle, &pool_info,
        &allocator.callbacks, &pool) == VK_SUCCESS);
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = pool;
    allocate.commandBufferCount = 3;
    VkCommandBuffer commands[3]{};
    NEED("vkAllocateCommandBuffers",
        vk.AllocateCommandBuffers(device.handle, &allocate, commands) == VK_SUCCESS);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    const VkBufferCopy whole{0, 0, buffer_bytes};
    const auto record = [&](VkCommandBuffer command, const Buffer *from, const Buffer *to) {
        CHECK("vkBeginCommandBuffer", vk.BeginCommandBuffer(command, &begin) == VK_SUCCESS);
        if (from) {
            transfer_barrier(vk, command);
            vk.CmdCopyBuffer(command, from->handle, to->handle, 1, &whole);
            host_barrier(vk, command);
        }
        CHECK("vkEndCommandBuffer", vk.EndCommandBuffer(command) == VK_SUCCESS);
    };
    const auto prepare = [&](uint32_t seed) {
        fill_pattern(a.data, seed);
        std::memset(b.data, 0, buffer_bytes);
        std::memset(c.data, 0x5a, buffer_bytes);
    };

    // A recording with no command is valid and does nothing when submitted.
    record(commands[0], nullptr, nullptr);
    record(commands[1], &a, &b);
    record(commands[2], &b, &c);
    prepare(3000);
    VkSubmitInfo empty[2]{{VK_STRUCTURE_TYPE_SUBMIT_INFO}, {VK_STRUCTURE_TYPE_SUBMIT_INFO}};
    empty[1].commandBufferCount = 1;
    empty[1].pCommandBuffers = &commands[0];
    CHECK("vkQueueSubmit", vk.QueueSubmit(device.queue, 2, empty, fence) == VK_SUCCESS &&
        vk.WaitForFences(device.handle, 1, &fence, VK_TRUE, 10000000000ull) == VK_SUCCESS &&
        vk.ResetFences(device.handle, 1, &fence) == VK_SUCCESS);
    CHECK("vkQueueSubmit", untouched_bytes(c, 0x5a) && !b.data[0] &&
        !std::memcmp(b.data, b.data + 1, buffer_bytes - 1));
    // Two chained copies with empty batches and the empty buffer around them.
    VkSubmitInfo around[5]{};
    for (auto &batch : around) batch.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    for (uint32_t i : {1u, 2u, 3u}) around[i].commandBufferCount = 1;
    around[1].pCommandBuffers = &commands[1];
    around[2].pCommandBuffers = &commands[0];
    around[3].pCommandBuffers = &commands[2];
    CHECK("vkQueueSubmit", vk.QueueSubmit(device.queue, 5, around, fence) == VK_SUCCESS &&
        vk.WaitForFences(device.handle, 1, &fence, VK_TRUE, 10000000000ull) == VK_SUCCESS &&
        vk.ResetFences(device.handle, 1, &fence) == VK_SUCCESS);
    CHECK("vkQueueSubmit", !std::memcmp(b.data, a.data, buffer_bytes) &&
        !std::memcmp(c.data, a.data, buffer_bytes));
    // After a reset, an empty recording replays nothing of the old one.
    CHECK("vkResetCommandPool", vk.ResetCommandPool(device.handle, pool, 0) == VK_SUCCESS);
    record(commands[2], nullptr, nullptr);
    prepare(3001);
    CHECK("vkQueueSubmit", submit_and_wait(device, vk, fence, 1, &commands[2]));
    CHECK("vkQueueSubmit", untouched_bytes(c, 0x5a));

    // An array of null handles frees nothing: a recording stays open.
    CHECK("vkResetCommandPool", vk.ResetCommandPool(device.handle, pool, 0) == VK_SUCCESS);
    prepare(3002);
    CHECK("vkBeginCommandBuffer", vk.BeginCommandBuffer(commands[0], &begin) == VK_SUCCESS);
    transfer_barrier(vk, commands[0]);
    vk.CmdCopyBuffer(commands[0], a.handle, b.handle, 1, &whole);
    const VkCommandBuffer nulls[3]{};
    const long before = allocator.live;
    vk.FreeCommandBuffers(device.handle, pool, 3, nulls);
    CHECK("vkFreeCommandBuffers", allocator.live == before);
    vk.CmdCopyBuffer(commands[0], a.handle, c.handle, 1, &whole);
    host_barrier(vk, commands[0]);
    CHECK("vkEndCommandBuffer", vk.EndCommandBuffer(commands[0]) == VK_SUCCESS);
    CHECK("vkFreeCommandBuffers", submit_and_wait(device, vk, fence, 1, &commands[0]));
    CHECK("vkFreeCommandBuffers", !std::memcmp(b.data, a.data, buffer_bytes) &&
        !std::memcmp(c.data, a.data, buffer_bytes));
    // The live handle at each position; a new buffer then records and runs.
    allocate.commandBufferCount = 1;
    for (uint32_t position = 0; position < 3; ++position) {
        VkCommandBuffer freed[3]{};
        freed[position] = commands[position];
        const long held = allocator.live;
        vk.FreeCommandBuffers(device.handle, pool, 3, freed);
        CHECK("vkFreeCommandBuffers", allocator.live < held);
        VkCommandBuffer fresh = VK_NULL_HANDLE;
        NEED("vkAllocateCommandBuffers",
            vk.AllocateCommandBuffers(device.handle, &allocate, &fresh) == VK_SUCCESS && fresh);
        record(fresh, &a, &c);
        prepare(3010 + position);
        CHECK("vkFreeCommandBuffers", submit_and_wait(device, vk, fence, 1, &fresh));
        CHECK("vkFreeCommandBuffers", !std::memcmp(c.data, a.data, buffer_bytes) &&
            !std::memcmp(b.data, b.data + 1, buffer_bytes - 1) && !b.data[0]);
        commands[position] = fresh;
    }
    vk.DestroyCommandPool(device.handle, pool, &allocator.callbacks);
    CHECK("vkDestroyCommandPool", allocator.live == 0);
    vk.DestroyFence(device.handle, fence, nullptr);
    destroy_buffer(device, vk, a);
    destroy_buffer(device, vk, b);
    destroy_buffer(device, vk, c);
}

bool global_priority_gate_reported = false;

// VK_EXT_global_priority, VK_KHR_global_priority and
// VK_EXT_global_priority_query: the driver grants low and medium, refuses high
// and realtime with VK_ERROR_NOT_PERMITTED_KHR, and reports the two it grants.
void global_priority_copy(const Instance &instance, VkDevice handle, PFN_vkGetDeviceProcAddr gdpa)
{
    Device device{handle, VK_NULL_HANDLE, gdpa};
    Commands vk;
    // Some listed commands need extensions this device does not enable.
#define LOAD(name) vk.name = device.load<PFN_vk##name>("vk" #name);
    DEVICE_COMMANDS(LOAD)
#undef LOAD
    NEED("vkGetDeviceProcAddr", vk.GetDeviceQueue && vk.DestroyDevice && vk.QueueSubmit &&
        vk.CmdCopyBuffer && vk.CmdPipelineBarrier && vk.CreateBuffer && vk.AllocateMemory);
    vk.GetDeviceQueue(handle, 0, 0, &device.queue);
    NEED("vkGetDeviceQueue", device.queue);
    // The two buffers' allocations are live together: within the allocation
    // count, and both within the heap of the type they use.
    {
        INST(GetPhysicalDeviceProperties);
        INST(GetPhysicalDeviceMemoryProperties);
        VkPhysicalDeviceProperties properties{};
        GetPhysicalDeviceProperties(instance.physical, &properties);
        VkPhysicalDeviceMemoryProperties memory{};
        GetPhysicalDeviceMemoryProperties(instance.physical, &memory);
        const VkBufferCreateInfo info = buffer_info();
        VkBuffer probe = VK_NULL_HANDLE;
        NEED("vkCreateBuffer", vk.CreateBuffer(handle, &info, nullptr, &probe) == VK_SUCCESS);
        VkMemoryRequirements requirements{};
        vk.GetBufferMemoryRequirements(handle, probe, &requirements);
        vk.DestroyBuffer(handle, probe, nullptr);
        const uint32_t type = host_buffer_type(memory, requirements);
        NEED("vkAllocateMemory", type != UINT32_MAX);
        NEED("vkAllocateMemory", properties.limits.maxMemoryAllocationCount >= 2);
        const VkDeviceSize heap = memory.memoryHeaps[memory.memoryTypes[type].heapIndex].size;
        NEED("vkAllocateMemory", 2 * requirements.size <= heap);
        if (!global_priority_gate_reported) {
            say("global-priority limits: allocations 2 of %u, bytes %llu of heap %llu\n",
                properties.limits.maxMemoryAllocationCount,
                static_cast<unsigned long long>(2 * requirements.size),
                static_cast<unsigned long long>(heap));
            global_priority_gate_reported = true;
        }
    }
    Buffer a = make_buffer(instance, device, vk), b = make_buffer(instance, device, vk);
    fill_pattern(a.data, 7);
    std::memset(b.data, 0, buffer_bytes);
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool pool = VK_NULL_HANDLE;
    NEED("vkCreateCommandPool", vk.CreateCommandPool(handle, &pool_info, nullptr, &pool) == VK_SUCCESS);
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = pool;
    allocate.commandBufferCount = 1;
    VkCommandBuffer command = VK_NULL_HANDLE;
    NEED("vkAllocateCommandBuffers", vk.AllocateCommandBuffers(handle, &allocate, &command) == VK_SUCCESS);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    NEED("vkBeginCommandBuffer", vk.BeginCommandBuffer(command, &begin) == VK_SUCCESS);
    const VkBufferCopy whole{0, 0, buffer_bytes};
    vk.CmdCopyBuffer(command, a.handle, b.handle, 1, &whole);
    host_barrier(vk, command);
    NEED("vkEndCommandBuffer", vk.EndCommandBuffer(command) == VK_SUCCESS);
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    NEED("vkCreateFence", vk.CreateFence(handle, &fence_info, nullptr, &fence) == VK_SUCCESS);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command;
    NEED("vkQueueSubmit", vk.QueueSubmit(device.queue, 1, &submit, fence) == VK_SUCCESS);
    NEED("vkWaitForFences", vk.WaitForFences(handle, 1, &fence, VK_TRUE, 10000000000ull) == VK_SUCCESS);
    CHECK("vkQueueSubmit", !std::memcmp(a.data, b.data, buffer_bytes));
    vk.DestroyFence(handle, fence, nullptr);
    vk.DestroyCommandPool(handle, pool, nullptr);
    destroy_buffer(device, vk, a);
    destroy_buffer(device, vk, b);
    vk.DestroyDevice(handle, nullptr);
}

void global_priority_checks(const Instance &instance)
{
    section("global-priority");
    const char *command = "VK_KHR_global_priority";
    INST(EnumerateDeviceExtensionProperties);
    uint32_t count = 0;
    NEED(command, EnumerateDeviceExtensionProperties(instance.physical, nullptr, &count, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> list(count);
    NEED(command, EnumerateDeviceExtensionProperties(instance.physical, nullptr, &count, list.data()) == VK_SUCCESS);
    const struct { const char *name; uint32_t version; } offered[] = {
        {VK_EXT_GLOBAL_PRIORITY_EXTENSION_NAME, VK_EXT_GLOBAL_PRIORITY_SPEC_VERSION},
        {VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME, VK_KHR_GLOBAL_PRIORITY_SPEC_VERSION},
        {VK_EXT_GLOBAL_PRIORITY_QUERY_EXTENSION_NAME, VK_EXT_GLOBAL_PRIORITY_QUERY_SPEC_VERSION}};
    for (const auto &item : offered) {
        unsigned found = 0;
        for (const auto &entry : list)
            found += !std::strcmp(entry.extensionName, item.name) && entry.specVersion == item.version;
        CHECK(command, found == 1);
    }
    INST(GetPhysicalDeviceFeatures2KHR);
    VkPhysicalDeviceGlobalPriorityQueryFeaturesKHR query_feature{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GLOBAL_PRIORITY_QUERY_FEATURES_KHR};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &query_feature};
    GetPhysicalDeviceFeatures2KHR(instance.physical, &features);
    CHECK(command, query_feature.globalPriorityQuery == VK_TRUE);
    INST(GetPhysicalDeviceQueueFamilyProperties2KHR);
    VkQueueFamilyGlobalPriorityPropertiesKHR priorities{
        VK_STRUCTURE_TYPE_QUEUE_FAMILY_GLOBAL_PRIORITY_PROPERTIES_KHR};
    VkQueueFamilyProperties2 family{VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2, &priorities};
    uint32_t families = 1;
    GetPhysicalDeviceQueueFamilyProperties2KHR(instance.physical, &families, &family);
    CHECK(command, families == 1 && priorities.priorityCount == 2 &&
        priorities.priorities[0] == VK_QUEUE_GLOBAL_PRIORITY_LOW_KHR &&
        priorities.priorities[1] == VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR);

    auto gdpa = proc<PFN_vkGetDeviceProcAddr>(loader_gipa, instance.handle, "vkGetDeviceProcAddr");
    NEED("vkGetDeviceProcAddr", gdpa);
    // The three ways to ask: each extension alone, and the EXT pair with the
    // query. A requested priority must be a reported one once the query feature
    // is enabled, so high and realtime are asked without it.
    const struct { Names extensions; bool feature; } ways[] = {
        {{VK_EXT_GLOBAL_PRIORITY_EXTENSION_NAME}, false},
        {{VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME}, false},
        {{VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME}, true},
        {{VK_EXT_GLOBAL_PRIORITY_EXTENSION_NAME, VK_EXT_GLOBAL_PRIORITY_QUERY_EXTENSION_NAME}, true}};
    unsigned granted = 0, refused = 0;
    for (const auto &way : ways)
        for (const VkQueueGlobalPriorityKHR wanted : {VK_QUEUE_GLOBAL_PRIORITY_LOW_KHR,
                 VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR, VK_QUEUE_GLOBAL_PRIORITY_HIGH_KHR,
                 VK_QUEUE_GLOBAL_PRIORITY_REALTIME_KHR}) {
            const bool permitted = wanted <= VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR;
            if (way.feature && !permitted) continue;
            VkDeviceQueueGlobalPriorityCreateInfoKHR request{
                VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR};
            request.globalPriority = wanted;
            const float priority = 1.0f;
            VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, &request};
            queue.queueCount = 1;
            queue.pQueuePriorities = &priority;
            auto info = device_info(&queue, way.extensions, nullptr);
            VkPhysicalDeviceGlobalPriorityQueryFeaturesKHR enable{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GLOBAL_PRIORITY_QUERY_FEATURES_KHR, nullptr, VK_TRUE};
            if (way.feature) info.pNext = &enable;
            VkDevice handle = VK_NULL_HANDLE;
            const VkResult result = create_device_command(instance.physical, &info, nullptr, &handle);
            if (permitted) {
                NEED(command, result == VK_SUCCESS && handle);
                global_priority_copy(instance, handle, gdpa);
                ++granted;
            } else {
                CHECK(command, result == VK_ERROR_NOT_PERMITTED_KHR && !handle);
                ++refused;
            }
        }
    say("global-priority granted=%u refused=%u\n", granted, refused);
    CHECK(command, granted == 8 && refused == 4);
}

void run_native()
{
    direct_global_checks();
    direct_device_checks();

    section("loader-global");
    auto version = proc<PFN_vkEnumerateInstanceVersion>(loader_gipa, nullptr, "vkEnumerateInstanceVersion");
    uint32_t loader_api = 0;
    NEED("vkEnumerateInstanceVersion", version && version(&loader_api) == VK_SUCCESS &&
        loader_api >= VK_API_VERSION_1_0);
    say("loader-api=%u.%u.%u mode=%s\n", VK_API_VERSION_MAJOR(loader_api),
        VK_API_VERSION_MINOR(loader_api), VK_API_VERSION_PATCH(loader_api),
        use_discovery ? "discovery" : "direct-driver");
    auto instance_extensions = proc<PFN_vkEnumerateInstanceExtensionProperties>(loader_gipa, nullptr,
        "vkEnumerateInstanceExtensionProperties");
    NEED("vkEnumerateInstanceExtensionProperties", instance_extensions);
    uint32_t count = 0;
    NEED("vkEnumerateInstanceExtensionProperties",
        instance_extensions(nullptr, &count, nullptr) == VK_SUCCESS && count);
    std::vector<VkExtensionProperties> extensions(count);
    CHECK("vkEnumerateInstanceExtensionProperties",
        instance_extensions(nullptr, &count, extensions.data()) == VK_SUCCESS);
    CHECK("vkEnumerateInstanceExtensionProperties",
        has_extension(extensions, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME));
    auto instance_layers = proc<PFN_vkEnumerateInstanceLayerProperties>(loader_gipa, nullptr,
        "vkEnumerateInstanceLayerProperties");
    uint32_t layer_count = 0;
    CHECK("vkEnumerateInstanceLayerProperties",
        instance_layers && instance_layers(&layer_count, nullptr) == VK_SUCCESS);

    // A Vulkan 1.3 application and a Vulkan 1.0 application, each repeatedly.
    section("instance");
    for (unsigned i = 0; i < 4; ++i) {
        Allocator allocator;
        Instance temporary = create_loader_instance(i % 2 ? VK_API_VERSION_1_3 : VK_API_VERSION_1_0,
            {}, &allocator.callbacks);
        CHECK("vkGetInstanceProcAddr",
            loader_gipa(temporary.handle, "vkGetPhysicalDeviceFeatures2KHR") == nullptr);
        auto destroy = proc<PFN_vkDestroyInstance>(loader_gipa, temporary.handle, "vkDestroyInstance");
        NEED("vkDestroyInstance", destroy);
        destroy(temporary.handle, &allocator.callbacks);
        CHECK("vkDestroyInstance", allocator.live == 0 && allocator.total > 0);
    }

    Allocator instance_allocator;
    Instance instance = create_loader_instance(VK_API_VERSION_1_0,
        {VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
         VK_KHR_DEVICE_GROUP_CREATION_EXTENSION_NAME}, &instance_allocator.callbacks);
    for (const char *name : {"vkDestroyInstance", "vkEnumeratePhysicalDevices",
            "vkGetPhysicalDeviceProperties", "vkCreateDevice", "vkGetDeviceProcAddr",
            "vkDestroyDevice", "vkGetDeviceQueue", "vkQueueSubmit", "vkCreateEvent",
            "vkResetCommandBuffer", "vkGetPhysicalDeviceFeatures2KHR"})
        CHECK("vkGetInstanceProcAddr", loader_gipa(instance.handle, name) != nullptr);
    CHECK("vkGetInstanceProcAddr", loader_gipa(instance.handle, "vkNotACommand") == nullptr);
    instance_and_physical_checks(instance);

    Allocator device_allocator;
    Commands vk;
    Device device = device_checks(instance, vk, &device_allocator.callbacks);
    CHECK("vkCreateDevice", device_allocator.live > 0);
    fence_checks(device, vk);
    // VUID-vkCreateEvent-device-09672: events need a device with a graphics,
    // compute or video queue family.
    if (instance.queue_flags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT))
        event_checks(device, vk);
    else
        say("blocked section=event reason=no graphics or compute queue family "
            "queue_flags=0x%x\n", instance.queue_flags);
    command_pool_checks(device, vk);
    command_reset_checks(instance, device, vk);
    submit_checks(instance, device, vk);
    empty_work_and_free_array_checks(instance, device, vk);
    command_pool_thread_checks(device, vk);
    command_pool_lifetime_checks(device, vk);
    global_priority_checks(instance);
    CHECK("vkDeviceWaitIdle", vk.DeviceWaitIdle(device.handle) == VK_SUCCESS);
    vk.DestroyDevice(device.handle, &device_allocator.callbacks);
    CHECK("vkDestroyDevice", device_allocator.live == 0);

    section("device-cycles");
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    const Names no_extensions;
    const auto info = device_info(&queue, no_extensions, nullptr);
    unsigned cycles = 0;
    for (; cycles < 24; ++cycles) {
        // Two live devices at a time, each used and emptied before it is destroyed.
        Allocator allocator;
        VkDevice pair[2]{};
        bool ok = true;
        for (auto &item : pair)
            ok = ok && create_device_command(instance.physical, &info, &allocator.callbacks,
                &item) == VK_SUCCESS;
        if (!ok) break;
        if (cycles % 8 == 0) say("step=device-cycle %u created\n", cycles);
        for (auto item : pair) {
            Device temporary{item, VK_NULL_HANDLE, device.gdpa};
            auto create_fence = temporary.load<PFN_vkCreateFence>("vkCreateFence");
            auto destroy_fence = temporary.load<PFN_vkDestroyFence>("vkDestroyFence");
            auto wait = temporary.load<PFN_vkWaitForFences>("vkWaitForFences");
            auto create_pool = temporary.load<PFN_vkCreateCommandPool>("vkCreateCommandPool");
            auto destroy_pool = temporary.load<PFN_vkDestroyCommandPool>("vkDestroyCommandPool");
            auto submit = temporary.load<PFN_vkQueueSubmit>("vkQueueSubmit");
            auto get_queue = temporary.load<PFN_vkGetDeviceQueue>("vkGetDeviceQueue");
            auto destroy = temporary.load<PFN_vkDestroyDevice>("vkDestroyDevice");
            VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
            VkFence fence = VK_NULL_HANDLE;
            VkCommandPool pool = VK_NULL_HANDLE;
            VkQueue q = VK_NULL_HANDLE;
            get_queue(item, 0, 0, &q);
            CHECK("vkCreateDevice",
                create_fence(item, &fence_info, &allocator.callbacks, &fence) == VK_SUCCESS &&
                create_pool(item, &pool_info, &allocator.callbacks, &pool) == VK_SUCCESS &&
                submit(q, 0, nullptr, fence) == VK_SUCCESS &&
                wait(item, 1, &fence, VK_TRUE, 10000000000ull) == VK_SUCCESS);
            destroy_pool(item, pool, &allocator.callbacks);
            destroy_fence(item, fence, &allocator.callbacks);
            destroy(item, &allocator.callbacks);
        }
        CHECK("vkDestroyDevice", allocator.live == 0);
    }
    say("device-cycles completed=%u of 24 (two devices each)\n", cycles);
    CHECK("vkCreateDevice", cycles == 24);
    auto destroy = proc<PFN_vkDestroyInstance>(loader_gipa, instance.handle, "vkDestroyInstance");
    destroy(instance.handle, &instance_allocator.callbacks);
    CHECK("vkDestroyInstance", instance_allocator.live == 0);
}

} // namespace

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    vulkan_probe::Arguments args;
    if (!vulkan_probe::parse_core(argc, argv, args))
        return vulkan_probe::finish("arguments", 2);
    const bool native = !std::strcmp(args.positional[0], "native");
    if (native && probe_running_under_wine())
        return vulkan_probe::finish("native Vulkan on Wine", 2);
    use_discovery = args.count == 4;
    char trace_path[MAX_PATH];
    const DWORD trace_length = GetEnvironmentVariableA("OSVGPU_TEST_TRACE", trace_path, MAX_PATH);
    if (trace_length && trace_length < MAX_PATH)
        trace_file = CreateFileA(trace_path, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
    HMODULE icd = LoadLibraryA(args.positional[native ? 2 : 1]);
    if (!icd) { say("cannot load the ICD: %lu\n", GetLastError()); return vulkan_probe::finish("vulkan setup", 2); }
    icd_gipa = export_of<PFN_vkGetInstanceProcAddr>(icd, "vk_icdGetInstanceProcAddr");
    if (!icd_gipa) { std::puts("the ICD has no vk_icdGetInstanceProcAddr"); return vulkan_probe::finish("vulkan setup", 2); }
    negotiation_checks(icd);
    if (!native) {
        direct_global_checks();
        finish();
    }
    HMODULE loader = LoadLibraryA(args.positional[1]);
    if (!loader) { say("cannot load the loader: %lu\n", GetLastError()); return vulkan_probe::finish("vulkan setup", 2); }
    loader_gipa = export_of<PFN_vkGetInstanceProcAddr>(loader, "vkGetInstanceProcAddr");
    if (!loader_gipa) { std::puts("the loader has no vkGetInstanceProcAddr"); return vulkan_probe::finish("vulkan setup", 2); }
    run_native();
    finish();
}
