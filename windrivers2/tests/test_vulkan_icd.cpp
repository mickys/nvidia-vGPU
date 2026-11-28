// SPDX-License-Identifier: MIT
#define VK_NO_PROTOTYPES
#ifdef _WIN32
#define VK_USE_PLATFORM_WIN32_KHR
#else
#include <dlfcn.h>
#endif
#include <vulkan/vk_icd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#if defined(OSVGPU_DEBUG_REPORT_FIXTURE) && !defined(_WIN32)
#include <condition_variable>
#include <chrono>
#include <mutex>
#include <thread>
#endif

#define CHECK(expr) do { \
    if (!(expr)) { std::fprintf(stderr, "%d: %s\n", __LINE__, #expr); std::abort(); } \
} while (0)

struct Allocation {
    unsigned allocated;
    unsigned freed;
    bool fail;
};

struct DebugReportTrace {
    unsigned calls;
    VkDebugReportFlagsEXT flags;
    VkDebugReportObjectTypeEXT type;
    uint64_t object;
    size_t location;
    int32_t code;
    const char *layer;
    const char *message;
    void *user;
    unsigned allocated;
    unsigned freed;
    VkSystemAllocationScope scope;
    bool fail;
#if defined(OSVGPU_DEBUG_REPORT_FIXTURE) && !defined(_WIN32)
    std::thread::id callback_thread;
#endif
};

static VKAPI_ATTR VkBool32 VKAPI_CALL trace_debug_report(VkDebugReportFlagsEXT flags,
    VkDebugReportObjectTypeEXT type, uint64_t object, size_t location, int32_t code,
    const char *layer, const char *message, void *user)
{
    auto &trace = *static_cast<DebugReportTrace *>(user);
    ++trace.calls;
    trace.flags = flags; trace.type = type; trace.object = object;
    trace.location = location; trace.code = code; trace.layer = layer;
    trace.message = message; trace.user = user;
#if defined(OSVGPU_DEBUG_REPORT_FIXTURE) && !defined(_WIN32)
    trace.callback_thread = std::this_thread::get_id();
#endif
    return VK_FALSE;
}

static VKAPI_ATTR void *VKAPI_CALL allocate_debug(void *context, size_t size,
    size_t alignment, VkSystemAllocationScope scope)
{
    auto &trace = *static_cast<DebugReportTrace *>(context);
    CHECK(alignment <= alignof(max_align_t));
    trace.scope = scope;
    if (trace.fail) return nullptr;
    ++trace.allocated;
    return std::malloc(size);
}

static VKAPI_ATTR void *VKAPI_CALL reallocate_debug(void *, void *original, size_t size,
    size_t alignment, VkSystemAllocationScope)
{
    CHECK(alignment <= alignof(max_align_t));
    if (!original) return std::malloc(size);
    return std::realloc(original, size);
}

static VKAPI_ATTR void VKAPI_CALL free_debug(void *context, void *memory)
{
    ++static_cast<DebugReportTrace *>(context)->freed;
    std::free(memory);
}

#if defined(OSVGPU_DEBUG_REPORT_FIXTURE) && !defined(_WIN32)
struct ConcurrentDebugTrace {
    std::mutex mutex;
    std::condition_variable changed;
    unsigned entered = 0;
    bool overlap = false;
    bool timed_out = false;
    std::thread::id submit_threads[2];
    std::thread::id callback_threads[2];
};
static VKAPI_ATTR VkBool32 VKAPI_CALL overlap_debug_report(VkDebugReportFlagsEXT,
    VkDebugReportObjectTypeEXT, uint64_t, size_t, int32_t,
    const char *, const char *, void *user)
{
    auto &trace = *static_cast<ConcurrentDebugTrace *>(user);
    std::unique_lock<std::mutex> lock(trace.mutex);
    const unsigned index = trace.entered++;
    trace.callback_threads[index] = std::this_thread::get_id();
    if (trace.entered == 2) { trace.overlap = true; trace.changed.notify_all(); }
    else if (!trace.changed.wait_for(lock, std::chrono::seconds(2), [&] {
                 return trace.entered == 2;
             })) trace.timed_out = true;
    return VK_FALSE;
}
using PFN_osvgpu_fixture_debug_report = void (VKAPI_PTR *)(VkInstance,
    VkDebugReportFlagsEXT, VkDebugReportObjectTypeEXT, uint64_t, size_t, int32_t,
    const char *, const char *);
struct DebugReportSubmit {
    PFN_osvgpu_fixture_debug_report dispatch;
    VkInstance instance;
    ConcurrentDebugTrace *trace;
    unsigned slot;
};
static void submit_debug_report(DebugReportSubmit *submit)
{
    submit->trace->submit_threads[submit->slot] = std::this_thread::get_id();
    submit->dispatch(submit->instance, VK_DEBUG_REPORT_DEBUG_BIT_EXT,
        VK_DEBUG_REPORT_OBJECT_TYPE_INSTANCE_EXT, 0, 0, 0, "threads", "overlap");
}
#endif

static VKAPI_ATTR void *VKAPI_CALL allocate(
    void *context, size_t size, size_t alignment, VkSystemAllocationScope scope)
{
    auto &state = *static_cast<Allocation *>(context);
    CHECK(scope == VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE);
    CHECK(alignment <= alignof(void *));
    if (state.fail)
        return nullptr;
    ++state.allocated;
    return std::malloc(size);
}

static VKAPI_ATTR void *VKAPI_CALL reallocate(
    void *, void *, size_t, size_t, VkSystemAllocationScope)
{
    std::abort();
}

static VKAPI_ATTR void VKAPI_CALL free_instance(void *context, void *memory)
{
    ++static_cast<Allocation *>(context)->freed;
    std::free(memory);
}

int main(int argc, char **argv)
{
    CHECK(argc >= 2);
    const bool direct = std::strcmp(argv[1], "direct") == 0;
    const bool missing = std::strcmp(argv[1], "missing") == 0;
    const bool loader_direct = std::strcmp(argv[1], "loader-direct") == 0;
    CHECK(direct || missing || loader_direct || std::strcmp(argv[1], "loader") == 0);
    CHECK(argc == (loader_direct ? 4 : 3));
#ifdef _WIN32
    const HMODULE module = LoadLibraryA(argv[2]);
    if (!module)
        std::fprintf(stderr, "LoadLibraryA(%s) failed: %lu\n", argv[2], GetLastError());
    CHECK(module);
    const auto symbol = [module](const char *name) {
        return reinterpret_cast<PFN_vkVoidFunction>(GetProcAddress(module, name));
    };
#else
    void *module = dlopen(argv[2], RTLD_NOW | RTLD_LOCAL);
    if (!module)
        std::fprintf(stderr, "%s\n", dlerror());
    CHECK(module);
    const auto symbol = [module](const char *name) {
        return reinterpret_cast<PFN_vkVoidFunction>(dlsym(module, name));
    };
#endif
    const auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        symbol(direct ? "vk_icdGetInstanceProcAddr" : "vkGetInstanceProcAddr"));
    CHECK(gipa);
    CHECK(!gipa(nullptr, "vkDestroyInstance"));
    CHECK(!gipa(nullptr, "vkEnumeratePhysicalDevices"));

#define GET(type, instance, name) reinterpret_cast<PFN_##type>(gipa(instance, name))
    const auto create = GET(vkCreateInstance, nullptr, "vkCreateInstance");
    CHECK(create);
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.pApplicationInfo = &app;
    VkInstance instance = nullptr;
    if (missing) {
        CHECK(create(&info, nullptr, &instance) == VK_ERROR_INCOMPATIBLE_DRIVER);
        CHECK(!instance);
        std::puts("Loader negative discovery control passed");
        return 0;
    }

    const char *direct_extension = VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME;
    VkDirectDriverLoadingInfoLUNARG driver{};
    VkDirectDriverLoadingListLUNARG drivers{};
    if (loader_direct) {
#ifdef _WIN32
        const HMODULE icd = LoadLibraryA(argv[3]);
        CHECK(icd);
        const auto proc = reinterpret_cast<PFN_vkVoidFunction>(
            GetProcAddress(icd, "vk_icdGetInstanceProcAddr"));
#else
        void *icd = dlopen(argv[3], RTLD_NOW | RTLD_LOCAL);
        CHECK(icd);
        const auto proc = reinterpret_cast<PFN_vkVoidFunction>(dlsym(icd, "vk_icdGetInstanceProcAddr"));
#endif
        CHECK(proc);
        driver.sType = VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG;
        driver.pfnGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddrLUNARG>(proc);
        drivers.sType = VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG;
        drivers.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
        drivers.driverCount = 1;
        drivers.pDrivers = &driver;
        info.pNext = &drivers;
        info.enabledExtensionCount = 1;
        info.ppEnabledExtensionNames = &direct_extension;
    }

    Allocation state{};
    VkAllocationCallbacks callbacks{};
    callbacks.pUserData = &state;
    callbacks.pfnAllocation = allocate;
    callbacks.pfnReallocation = reallocate;
    callbacks.pfnFree = free_instance;
    if (direct) {
#ifdef _WIN32
        constexpr uint32_t minimum = 6;
#else
        constexpr uint32_t minimum = 5;
#endif
        CHECK(!symbol("vkCreateInstance") && !symbol("vkGetInstanceProcAddr"));
        CHECK(!gipa(nullptr, nullptr));
        CHECK(gipa(nullptr, "vkGetInstanceProcAddr") ==
              reinterpret_cast<PFN_vkVoidFunction>(gipa));
        const auto negotiate = GET(vk_icdNegotiateLoaderICDInterfaceVersion, nullptr,
                                   "vk_icdNegotiateLoaderICDInterfaceVersion");
        CHECK(negotiate);
        CHECK(reinterpret_cast<PFN_vkVoidFunction>(negotiate) ==
              symbol("vk_icdNegotiateLoaderICDInterfaceVersion"));
        CHECK(negotiate(nullptr) == VK_ERROR_INCOMPATIBLE_DRIVER);
        uint32_t value = minimum - 1;
        CHECK(negotiate(&value) == VK_ERROR_INCOMPATIBLE_DRIVER && value == minimum - 1);
        for (uint32_t offer : {minimum, 7u, 100u}) {
            value = offer;
            CHECK(negotiate(&value) == VK_SUCCESS && value == (offer > 7 ? 7 : offer));
        }
        const auto version = GET(vkEnumerateInstanceVersion, nullptr, "vkEnumerateInstanceVersion");
        const auto extensions = GET(vkEnumerateInstanceExtensionProperties, nullptr,
                                    "vkEnumerateInstanceExtensionProperties");
        const auto layers = GET(vkEnumerateInstanceLayerProperties, nullptr,
                                "vkEnumerateInstanceLayerProperties");
        CHECK(version && extensions && layers);
        CHECK(version(&value) == VK_SUCCESS && value == VK_API_VERSION_1_0);
        constexpr uint32_t expected_extensions = 8;
        CHECK(extensions(nullptr, &value, nullptr) == VK_SUCCESS && value == expected_extensions);
        CHECK(extensions("missing", &value, nullptr) == VK_ERROR_LAYER_NOT_PRESENT);
        VkExtensionProperties extension{};
        value = 0;
        CHECK(extensions(nullptr, &value, &extension) == VK_INCOMPLETE && value == 0);
        value = 1;
        CHECK(extensions(nullptr, &value, &extension) == VK_INCOMPLETE && value == 1);
        CHECK(std::strcmp(extension.extensionName,
                          VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME) == 0);
        VkExtensionProperties extension_list[expected_extensions]{};
        value = expected_extensions;
        CHECK(extensions(nullptr, &value, extension_list) == VK_SUCCESS &&
              value == expected_extensions);
        CHECK(std::strcmp(extension_list[0].extensionName,
                          VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME) == 0);
        CHECK(extension_list[0].specVersion == VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_SPEC_VERSION);
        CHECK(std::strcmp(extension_list[1].extensionName,
                          VK_KHR_DEVICE_GROUP_CREATION_EXTENSION_NAME) == 0);
        CHECK(std::strcmp(extension_list[2].extensionName,
                          VK_NV_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME) == 0);
        CHECK(extension_list[2].specVersion == VK_NV_EXTERNAL_MEMORY_CAPABILITIES_SPEC_VERSION);
        CHECK(std::strcmp(extension_list[3].extensionName, VK_EXT_DEBUG_REPORT_EXTENSION_NAME) == 0);
        CHECK(extension_list[3].specVersion == VK_EXT_DEBUG_REPORT_SPEC_VERSION);
        unsigned headless_extensions = 0;
        for (const auto &property : extension_list) {
            if (std::strcmp(property.extensionName, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME) == 0) {
                CHECK(property.specVersion == VK_EXT_HEADLESS_SURFACE_SPEC_VERSION);
                ++headless_extensions;
            }
        }
        CHECK(headless_extensions == 1);
        value = 1;
        CHECK(extensions(nullptr, &value, extension_list) == VK_INCOMPLETE && value == 1);
        CHECK(std::strcmp(extension_list[0].extensionName,
            VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME) == 0);
        value = 1;
        CHECK(layers(&value, nullptr) == VK_SUCCESS && value == 0);
        for (uint32_t version_request : {
                 VK_API_VERSION_1_1, VK_MAKE_API_VERSION(1, 1, 0, 0),
                 VK_MAKE_API_VERSION(0, 0, 1, 0), VK_MAKE_API_VERSION(0, 2, 0, 0)}) {
            app.apiVersion = version_request;
            CHECK(create(&info, nullptr, &instance) == VK_ERROR_INCOMPATIBLE_DRIVER && !instance);
        }
        app.apiVersion = VK_MAKE_API_VERSION(0, 1, 0, 99);
        const char *unsupported = "VK_KHR_display";
        info.enabledExtensionCount = 1;
        info.ppEnabledExtensionNames = &unsupported;
        CHECK(create(&info, nullptr, &instance) == VK_ERROR_EXTENSION_NOT_PRESENT && !instance);
        const char *device_extension_as_instance = VK_EXT_TOOLING_INFO_EXTENSION_NAME;
        info.ppEnabledExtensionNames = &device_extension_as_instance;
        CHECK(create(&info, nullptr, &instance) == VK_ERROR_EXTENSION_NOT_PRESENT && !instance);
        info.enabledExtensionCount = 0;
        info.ppEnabledExtensionNames = nullptr;
        const char *unsupported_layer = "VK_LAYER_missing";
        info.enabledLayerCount = 1;
        info.ppEnabledLayerNames = &unsupported_layer;
        CHECK(create(&info, nullptr, &instance) == VK_ERROR_LAYER_NOT_PRESENT && !instance);
        info.enabledLayerCount = 0;
        state.fail = true;
        CHECK(create(&info, &callbacks, &instance) == VK_ERROR_OUT_OF_HOST_MEMORY && !instance);
        state.fail = false;
    }

    CHECK(create(&info, direct ? &callbacks : nullptr, &instance) == VK_SUCCESS && instance);
    if (direct)
        CHECK(valid_loader_magic_value(instance));
    const auto enumerate = GET(vkEnumeratePhysicalDevices, instance, "vkEnumeratePhysicalDevices");
    const auto destroy = GET(vkDestroyInstance, instance, "vkDestroyInstance");
    CHECK(enumerate && destroy);
    CHECK(!gipa(instance, "vkNonexistentOSVGPU"));
    if (direct) {
        CHECK(!gipa(instance, "vkCreateWin32SurfaceKHR"));
        CHECK(!gipa(instance, "vkGetPhysicalDeviceProperties2"));
        CHECK(!gipa(instance, "vkGetPhysicalDeviceProperties2KHR"));
        CHECK(!gipa(instance, "vkEnumeratePhysicalDeviceGroupsKHR"));
        CHECK(!gipa(instance, "vkGetPhysicalDeviceToolPropertiesEXT"));
        CHECK(!gipa(instance, "vkGetPhysicalDeviceExternalBufferPropertiesKHR"));
        CHECK(!gipa(instance, "vkGetPhysicalDeviceExternalFencePropertiesKHR"));
        CHECK(!gipa(instance, "vkGetPhysicalDeviceExternalSemaphorePropertiesKHR"));
        const auto pdpa = GET(vk_icdGetPhysicalDeviceProcAddr, nullptr,
                              "vk_icdGetPhysicalDeviceProcAddr");
        CHECK(pdpa && !pdpa(instance, "vkGetPhysicalDeviceProperties2"));
        for (const char *name : {"vkGetPhysicalDeviceCalibrateableTimeDomainsKHR",
                "vkGetPhysicalDeviceCalibrateableTimeDomainsEXT",
                "vkGetCalibratedTimestampsKHR", "vkGetCalibratedTimestampsEXT"}) {
            CHECK(!gipa(instance, name));
            CHECK(!pdpa(instance, name));
        }
        CHECK(!pdpa(instance, "vkGetPhysicalDeviceProperties2KHR"));
        CHECK(!pdpa(instance, "vkGetPhysicalDeviceExternalBufferPropertiesKHR"));
        CHECK(!pdpa(instance, "vkGetPhysicalDeviceExternalFencePropertiesKHR"));
        CHECK(!pdpa(instance, "vkGetPhysicalDeviceExternalSemaphorePropertiesKHR"));
#ifdef _WIN32
        const auto enumerate_adapter = GET(vk_icdEnumerateAdapterPhysicalDevices, nullptr,
                                           "vk_icdEnumerateAdapterPhysicalDevices");
        CHECK(enumerate_adapter);
        CHECK(reinterpret_cast<PFN_vkVoidFunction>(enumerate_adapter) ==
              symbol("vk_icdEnumerateAdapterPhysicalDevices"));
        uint32_t adapter_count = 1;
        VkPhysicalDevice adapter_device = reinterpret_cast<VkPhysicalDevice>(1);
        CHECK(enumerate_adapter(instance, LUID{}, &adapter_count, &adapter_device) == VK_SUCCESS);
        const auto probe_wddm = reinterpret_cast<LONG (WINAPI *)(VkInstance, LUID)>(
            symbol("osvgpu_vulkan_probe_wddm"));
        CHECK(probe_wddm);
        CHECK(!gipa(instance, "osvgpu_vulkan_probe_wddm"));
        CHECK(probe_wddm(VK_NULL_HANDLE, LUID{}) == static_cast<LONG>(0xc000000du));
        CHECK(probe_wddm(instance, LUID{}) == static_cast<LONG>(0xc00000bbu));
        CHECK(adapter_count == 0 && adapter_device == reinterpret_cast<VkPhysicalDevice>(1));
#endif
    }
    uint32_t count = 123;
    const VkResult enumerate_result = enumerate(instance, &count, nullptr);
    if (!direct && enumerate_result == VK_ERROR_INITIALIZATION_FAILED) {
        // Some loaders report initialization failure when no ICD has a GPU.
        std::puts("Loader found no physical devices (VK_ERROR_INITIALIZATION_FAILED)");
    } else {
        CHECK(enumerate_result == VK_SUCCESS && count == 0);
        VkPhysicalDevice device = reinterpret_cast<VkPhysicalDevice>(1);
        count = 1;
        CHECK(enumerate(instance, &count, &device) == VK_SUCCESS);
        CHECK(count == 0 && device == reinterpret_cast<VkPhysicalDevice>(1));
    }
    destroy(instance, direct ? &callbacks : nullptr);
    if (direct) {
        CHECK(state.allocated == 1 && state.freed == 1);
        const char *properties2 = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
        info.enabledExtensionCount = 1;
        info.ppEnabledExtensionNames = &properties2;
        CHECK(create(&info, nullptr, &instance) == VK_SUCCESS && instance);
        const auto pdpa = GET(vk_icdGetPhysicalDeviceProcAddr, nullptr,
                              "vk_icdGetPhysicalDeviceProcAddr");
        CHECK(pdpa);
#define KHR_GET(type) CHECK(GET(type, instance, #type) && \
    reinterpret_cast<PFN_vkVoidFunction>(GET(type, instance, #type)) == pdpa(instance, #type))
        KHR_GET(vkGetPhysicalDeviceFeatures2KHR);
        KHR_GET(vkGetPhysicalDeviceProperties2KHR);
        KHR_GET(vkGetPhysicalDeviceFormatProperties2KHR);
        KHR_GET(vkGetPhysicalDeviceImageFormatProperties2KHR);
        KHR_GET(vkGetPhysicalDeviceQueueFamilyProperties2KHR);
        KHR_GET(vkGetPhysicalDeviceMemoryProperties2KHR);
        KHR_GET(vkGetPhysicalDeviceSparseImageFormatProperties2KHR);
        CHECK(!GET(vkGetPhysicalDeviceExternalBufferPropertiesKHR, instance,
                   "vkGetPhysicalDeviceExternalBufferPropertiesKHR"));
        CHECK(!GET(vkGetPhysicalDeviceExternalFencePropertiesKHR, instance,
                   "vkGetPhysicalDeviceExternalFencePropertiesKHR"));
        CHECK(!GET(vkGetPhysicalDeviceExternalSemaphorePropertiesKHR, instance,
                   "vkGetPhysicalDeviceExternalSemaphorePropertiesKHR"));
        CHECK(!GET(vkGetPhysicalDeviceFeatures2, instance, "vkGetPhysicalDeviceFeatures2"));
        CHECK(!GET(vkGetPhysicalDeviceProperties2, instance, "vkGetPhysicalDeviceProperties2"));
#undef KHR_GET
        VkBaseOutStructure tail{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr};
        VkPhysicalDeviceFeatures2 features{};
        features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        features.pNext = &tail;
        GET(vkGetPhysicalDeviceFeatures2KHR, instance, "vkGetPhysicalDeviceFeatures2KHR")(
            VK_NULL_HANDLE, &features);
        CHECK(features.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 &&
              features.pNext == &tail && tail.sType == VK_STRUCTURE_TYPE_APPLICATION_INFO);
        VkPhysicalDeviceProperties2 properties{};
        properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        properties.pNext = &tail;
        GET(vkGetPhysicalDeviceProperties2KHR, instance, "vkGetPhysicalDeviceProperties2KHR")(
            VK_NULL_HANDLE, &properties);
        CHECK(properties.pNext == &tail && properties.properties.apiVersion == 0);
        VkFormatProperties2 format{};
        format.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2;
        format.pNext = &tail;
        GET(vkGetPhysicalDeviceFormatProperties2KHR, instance,
            "vkGetPhysicalDeviceFormatProperties2KHR")(VK_NULL_HANDLE,
            VK_FORMAT_R8G8B8A8_UNORM, &format);
        CHECK(format.pNext == &tail && format.formatProperties.linearTilingFeatures == 0);
        VkPhysicalDeviceMemoryProperties2 memory{};
        memory.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
        memory.pNext = &tail;
        GET(vkGetPhysicalDeviceMemoryProperties2KHR, instance,
            "vkGetPhysicalDeviceMemoryProperties2KHR")(VK_NULL_HANDLE, &memory);
        CHECK(memory.pNext == &tail && memory.memoryProperties.memoryTypeCount == 0);
        VkPhysicalDeviceImageFormatInfo2 image_info{};
        image_info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2;
        VkImageFormatProperties2 image{};
        image.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
        image.pNext = &tail;
        CHECK(GET(vkGetPhysicalDeviceImageFormatProperties2KHR, instance,
                  "vkGetPhysicalDeviceImageFormatProperties2KHR")(
            VK_NULL_HANDLE, &image_info, &image) == VK_ERROR_FORMAT_NOT_SUPPORTED);
        CHECK(image.pNext == &tail);
        uint32_t zero = 7;
        GET(vkGetPhysicalDeviceQueueFamilyProperties2KHR, instance,
            "vkGetPhysicalDeviceQueueFamilyProperties2KHR")(VK_NULL_HANDLE, &zero, nullptr);
        CHECK(zero == 0);
        VkQueueFamilyProperties2 family{};
        family.sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2;
        family.pNext = &tail;
        zero = 1;
        GET(vkGetPhysicalDeviceQueueFamilyProperties2KHR, instance,
            "vkGetPhysicalDeviceQueueFamilyProperties2KHR")(VK_NULL_HANDLE, &zero, &family);
        CHECK(zero == 0 && family.pNext == &tail);
        VkPhysicalDeviceSparseImageFormatInfo2 sparse_info{};
        sparse_info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SPARSE_IMAGE_FORMAT_INFO_2;
        sparse_info.format = VK_FORMAT_R8G8B8A8_UNORM;
        sparse_info.type = VK_IMAGE_TYPE_2D;
        sparse_info.samples = VK_SAMPLE_COUNT_1_BIT;
        VkSparseImageFormatProperties2 sparse{};
        sparse.sType = VK_STRUCTURE_TYPE_SPARSE_IMAGE_FORMAT_PROPERTIES_2;
        sparse.pNext = &tail;
        zero = 3;
        GET(vkGetPhysicalDeviceSparseImageFormatProperties2KHR, instance,
            "vkGetPhysicalDeviceSparseImageFormatProperties2KHR")(
            VK_NULL_HANDLE, &sparse_info, &zero, nullptr);
        CHECK(zero == 0);
        zero = 1;
        GET(vkGetPhysicalDeviceSparseImageFormatProperties2KHR, instance,
            "vkGetPhysicalDeviceSparseImageFormatProperties2KHR")(
            VK_NULL_HANDLE, &sparse_info, &zero, &sparse);
        CHECK(zero == 0 && sparse.pNext == &tail);
        destroy(instance, nullptr);
        const char *query_extensions[] = {
            VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
            VK_KHR_DEVICE_GROUP_CREATION_EXTENSION_NAME};
        info.enabledExtensionCount = 2;
        info.ppEnabledExtensionNames = query_extensions;
        CHECK(create(&info, nullptr, &instance) == VK_SUCCESS && instance);
        CHECK(GET(vkEnumeratePhysicalDeviceGroupsKHR, instance,
                  "vkEnumeratePhysicalDeviceGroupsKHR"));
        CHECK(!GET(vkEnumeratePhysicalDeviceGroups, instance,
                   "vkEnumeratePhysicalDeviceGroups"));
        CHECK(!GET(vkGetPhysicalDeviceToolPropertiesEXT, instance,
                   "vkGetPhysicalDeviceToolPropertiesEXT"));
        CHECK(!GET(vkGetPhysicalDeviceToolProperties, instance,
                   "vkGetPhysicalDeviceToolProperties"));
        const auto enumerate_groups = GET(vkEnumeratePhysicalDeviceGroupsKHR, instance,
                                          "vkEnumeratePhysicalDeviceGroupsKHR");
        uint32_t group_count = 9;
        CHECK(enumerate_groups(instance, &group_count, nullptr) == VK_SUCCESS && group_count == 0);
        VkPhysicalDeviceGroupProperties group{};
        group.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES;
        group_count = 1;
        CHECK(enumerate_groups(instance, &group_count, &group) == VK_SUCCESS && group_count == 0);
        CHECK(group.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES);
        destroy(instance, nullptr);
        instance = nullptr;
        const char *capability_names[] = {
            VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME,
            VK_KHR_EXTERNAL_FENCE_CAPABILITIES_EXTENSION_NAME,
            VK_KHR_EXTERNAL_SEMAPHORE_CAPABILITIES_EXTENSION_NAME};
        const char *capability_commands[] = {
            "vkGetPhysicalDeviceExternalBufferPropertiesKHR",
            "vkGetPhysicalDeviceExternalFencePropertiesKHR",
            "vkGetPhysicalDeviceExternalSemaphorePropertiesKHR"};
        const char *core_commands[] = {
            "vkGetPhysicalDeviceExternalBufferProperties",
            "vkGetPhysicalDeviceExternalFenceProperties",
            "vkGetPhysicalDeviceExternalSemaphoreProperties"};
        info.enabledExtensionCount = 1;
        info.ppEnabledExtensionNames = &properties2;
        CHECK(create(&info, nullptr, &instance) == VK_SUCCESS && instance);
        for (uint32_t enabled = 0; enabled < 3; ++enabled) {
            VkInstance rejected{};
            info.enabledExtensionCount = 1;
            info.ppEnabledExtensionNames = &capability_names[enabled];
            CHECK(create(&info, nullptr, &rejected) == VK_ERROR_EXTENSION_NOT_PRESENT && !rejected);
            const char *enabled_extensions[] = {
                VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
                capability_names[enabled]};
            info.enabledExtensionCount = 2;
            info.ppEnabledExtensionNames = enabled_extensions;
            CHECK(create(&info, nullptr, &rejected) == VK_ERROR_EXTENSION_NOT_PRESENT && !rejected);
            for (uint32_t command = 0; command < 3; ++command) {
                const auto from_gipa = gipa(instance, capability_commands[command]);
                const auto from_pdpa = pdpa(instance, capability_commands[command]);
                CHECK(!from_gipa && !from_pdpa);
                CHECK(!gipa(instance, core_commands[command]));
                CHECK(!pdpa(instance, core_commands[command]));
            }
        }
        destroy(instance, nullptr);
        info.enabledExtensionCount = 0;
        info.ppEnabledExtensionNames = nullptr;
        info.pApplicationInfo = nullptr;
        CHECK(create(&info, nullptr, &instance) == VK_SUCCESS && instance);
        destroy(instance, nullptr);
        destroy(nullptr, nullptr);

        DebugReportTrace trace{};
        const char *debug_extension = VK_EXT_DEBUG_REPORT_EXTENSION_NAME;
        info.enabledExtensionCount = 1;
        info.ppEnabledExtensionNames = &debug_extension;
        VkDebugReportCallbackCreateInfoEXT lifecycle{};
        lifecycle.sType = VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT;
        lifecycle.flags = VK_DEBUG_REPORT_INFORMATION_BIT_EXT;
        lifecycle.pfnCallback = trace_debug_report;
        lifecycle.pUserData = &trace;
        info.pNext = &lifecycle;
        CHECK(create(&info, nullptr, &instance) == VK_SUCCESS && instance && trace.calls == 1);
        CHECK(trace.type == VK_DEBUG_REPORT_OBJECT_TYPE_UNKNOWN_EXT && trace.object == 0 &&
              std::strcmp(trace.layer, "OSVGPU") == 0 &&
              std::strcmp(trace.message, "instance created") == 0);
        const auto create_report = GET(vkCreateDebugReportCallbackEXT, instance,
                                       "vkCreateDebugReportCallbackEXT");
        const auto destroy_report = GET(vkDestroyDebugReportCallbackEXT, instance,
                                        "vkDestroyDebugReportCallbackEXT");
        const auto report_message = GET(vkDebugReportMessageEXT, instance,
                                        "vkDebugReportMessageEXT");
        CHECK(create_report && destroy_report && report_message);
        const unsigned lifecycle_calls_after_create = trace.calls;
        report_message(instance, VK_DEBUG_REPORT_INFORMATION_BIT_EXT,
            VK_DEBUG_REPORT_OBJECT_TYPE_UNKNOWN_EXT, 0, 0, 0, "outside-lifecycle",
            "pNext callback is not persistent");
        CHECK(trace.calls == lifecycle_calls_after_create);
        VkDebugReportCallbackCreateInfoEXT callback_info{};
        callback_info.sType = VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT;
        callback_info.flags = VK_DEBUG_REPORT_WARNING_BIT_EXT;
        callback_info.pfnCallback = trace_debug_report;
        callback_info.pUserData = &trace;
        VkDebugReportCallbackEXT callback{};
        CHECK(create_report(instance, nullptr, nullptr, &callback) ==
              VK_ERROR_INITIALIZATION_FAILED && !callback);
        CHECK(create_report(instance, &callback_info, nullptr, nullptr) ==
              VK_ERROR_INITIALIZATION_FAILED);
        callback_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        CHECK(create_report(instance, &callback_info, nullptr, &callback) ==
              VK_ERROR_INITIALIZATION_FAILED && !callback);
        callback_info.sType = VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT;
        callback_info.pfnCallback = nullptr;
        CHECK(create_report(instance, &callback_info, nullptr, &callback) ==
              VK_ERROR_INITIALIZATION_FAILED && !callback);
        callback_info.pfnCallback = trace_debug_report;
        VkAllocationCallbacks debug_allocator{};
        debug_allocator.pUserData = &trace;
        debug_allocator.pfnAllocation = allocate_debug;
        debug_allocator.pfnReallocation = reallocate_debug;
        debug_allocator.pfnFree = free_debug;
        CHECK(create_report(instance, &callback_info, &debug_allocator, &callback) == VK_SUCCESS &&
              callback && trace.allocated == 1 && trace.scope == VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
#if defined(OSVGPU_DEBUG_REPORT_FIXTURE) && !defined(_WIN32)
        const auto dispatch_report = reinterpret_cast<PFN_osvgpu_fixture_debug_report>(
            report_message);
        CHECK(dispatch_report);
        const unsigned before_filtered = trace.calls;
        dispatch_report(instance, VK_DEBUG_REPORT_DEBUG_BIT_EXT,
            VK_DEBUG_REPORT_OBJECT_TYPE_BUFFER_EXT, 0x1234, 0x5678, -9, "layer", "filtered");
        CHECK(trace.calls == before_filtered);
        dispatch_report(instance, VK_DEBUG_REPORT_WARNING_BIT_EXT | VK_DEBUG_REPORT_ERROR_BIT_EXT,
            VK_DEBUG_REPORT_OBJECT_TYPE_BUFFER_EXT, 0x1234, 0x5678, -9, "layer", "forwarded");
        CHECK(trace.calls == before_filtered + 1 &&
#if defined(OSVGPU_DEBUG_REPORT_FIXTURE) && !defined(_WIN32)
              trace.callback_thread == std::this_thread::get_id() &&
#endif
              trace.flags == (VK_DEBUG_REPORT_WARNING_BIT_EXT | VK_DEBUG_REPORT_ERROR_BIT_EXT) &&
              trace.type == VK_DEBUG_REPORT_OBJECT_TYPE_BUFFER_EXT && trace.object == 0x1234 &&
              trace.location == 0x5678 && trace.code == -9 && trace.user == &trace &&
              std::strcmp(trace.layer, "layer") == 0 &&
              std::strcmp(trace.message, "forwarded") == 0);
        ConcurrentDebugTrace concurrent{};
        VkDebugReportCallbackCreateInfoEXT overlap_info{};
        overlap_info.sType = VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT;
        overlap_info.flags = VK_DEBUG_REPORT_DEBUG_BIT_EXT;
        overlap_info.pfnCallback = overlap_debug_report;
        overlap_info.pUserData = &concurrent;
        VkDebugReportCallbackEXT overlap_callback{};
        CHECK(create_report(instance, &overlap_info, nullptr, &overlap_callback) == VK_SUCCESS);
        DebugReportSubmit first{dispatch_report, instance, &concurrent, 0};
        DebugReportSubmit second{dispatch_report, instance, &concurrent, 1};
        std::thread first_submit(submit_debug_report, &first);
        std::thread second_submit(submit_debug_report, &second);
        first_submit.join(); second_submit.join();
        const bool callbacks_match_submit_threads =
            (concurrent.callback_threads[0] == concurrent.submit_threads[0] &&
             concurrent.callback_threads[1] == concurrent.submit_threads[1]) ||
            (concurrent.callback_threads[0] == concurrent.submit_threads[1] &&
             concurrent.callback_threads[1] == concurrent.submit_threads[0]);
        CHECK(concurrent.entered == 2 && concurrent.overlap && !concurrent.timed_out &&
              callbacks_match_submit_threads && trace.calls == before_filtered + 1);
        destroy_report(instance, overlap_callback, nullptr);
#endif
        VkDebugReportCallbackCreateInfoEXT ignored{};
        ignored.sType = VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT;
        ignored.flags = 0;
        ignored.pfnCallback = trace_debug_report;
        ignored.pUserData = &trace;
        VkDebugReportCallbackEXT ignored_callback{};
        CHECK(create_report(instance, &ignored, nullptr, &ignored_callback) == VK_SUCCESS &&
              ignored_callback);
        destroy_report(instance, callback, nullptr);
        CHECK(trace.freed == 1);
        destroy_report(instance, ignored_callback, nullptr);
        callback_info.flags = 0x80000000u;
        CHECK(create_report(instance, &callback_info, nullptr, &callback) ==
              VK_ERROR_INITIALIZATION_FAILED && !callback);
        callback_info.flags = VK_DEBUG_REPORT_WARNING_BIT_EXT;
        debug_allocator.pfnReallocation = nullptr;
        CHECK(create_report(instance, &callback_info, &debug_allocator, &callback) ==
              VK_ERROR_INITIALIZATION_FAILED && !callback);
        debug_allocator.pfnReallocation = reallocate_debug;
        trace.fail = true;
        CHECK(create_report(instance, &callback_info, &debug_allocator, &callback) ==
              VK_ERROR_OUT_OF_HOST_MEMORY && !callback);
        trace.fail = false;
        CHECK(create_report(instance, &callback_info, &debug_allocator, &callback) == VK_SUCCESS &&
              callback);
        const unsigned before_instance_destroy = trace.calls;
        destroy(instance, nullptr);
        CHECK(trace.calls == before_instance_destroy + 1 &&
              std::strcmp(trace.message, "instance destroyed") == 0 &&
              trace.freed == 2);

        info.pNext = &lifecycle;
        info.enabledExtensionCount = 0;
        info.ppEnabledExtensionNames = nullptr;
        CHECK(create(&info, nullptr, &instance) == VK_ERROR_EXTENSION_NOT_PRESENT && !instance);
        info.enabledExtensionCount = 1;
        info.ppEnabledExtensionNames = &debug_extension;
        VkDebugReportCallbackCreateInfoEXT duplicate_lifecycle = lifecycle;
        lifecycle.pNext = &duplicate_lifecycle;
        CHECK(create(&info, nullptr, &instance) == VK_ERROR_INITIALIZATION_FAILED && !instance);
        lifecycle.pNext = nullptr;
        info.pNext = nullptr;
        info.enabledExtensionCount = 0;
        info.ppEnabledExtensionNames = nullptr;
        CHECK(create(&info, nullptr, &instance) == VK_SUCCESS && instance);
        CHECK(!GET(vkCreateDebugReportCallbackEXT, instance, "vkCreateDebugReportCallbackEXT"));
        destroy(instance, nullptr);
    }
    std::printf("%s Vulkan instance/dispatch replay passed\n", argv[1]);
}
