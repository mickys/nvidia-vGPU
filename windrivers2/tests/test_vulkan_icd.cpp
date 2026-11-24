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

#define CHECK(expr) do { \
    if (!(expr)) { std::fprintf(stderr, "%d: %s\n", __LINE__, #expr); std::abort(); } \
} while (0)

struct Allocation {
    unsigned allocated;
    unsigned freed;
    bool fail;
};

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
        CHECK(!gipa(nullptr, "vkGetInstanceProcAddr"));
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
        CHECK(extensions(nullptr, &value, nullptr) == VK_SUCCESS && value == 0);
        CHECK(extensions("missing", &value, nullptr) == VK_ERROR_LAYER_NOT_PRESENT);
        value = 1;
        CHECK(layers(&value, nullptr) == VK_SUCCESS && value == 0);
        for (uint32_t version_request : {
                 VK_API_VERSION_1_1, VK_MAKE_API_VERSION(1, 1, 0, 0),
                 VK_MAKE_API_VERSION(0, 0, 1, 0), VK_MAKE_API_VERSION(0, 2, 0, 0)}) {
            app.apiVersion = version_request;
            CHECK(create(&info, nullptr, &instance) == VK_ERROR_INCOMPATIBLE_DRIVER && !instance);
        }
        app.apiVersion = VK_MAKE_API_VERSION(0, 1, 0, 99);
        const char *unsupported = "VK_KHR_surface";
        info.enabledExtensionCount = 1;
        info.ppEnabledExtensionNames = &unsupported;
        CHECK(create(&info, nullptr, &instance) == VK_ERROR_EXTENSION_NOT_PRESENT && !instance);
        info.enabledExtensionCount = 0;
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
        const auto pdpa = GET(vk_icdGetPhysicalDeviceProcAddr, nullptr,
                              "vk_icdGetPhysicalDeviceProcAddr");
        CHECK(pdpa && !pdpa(instance, "vkGetPhysicalDeviceProperties2"));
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
        info.pApplicationInfo = nullptr;
        CHECK(create(&info, nullptr, &instance) == VK_SUCCESS && instance);
        destroy(instance, nullptr);
        destroy(nullptr, nullptr);
    }
    std::printf("%s Vulkan instance/dispatch replay passed\n", argv[1]);
}
