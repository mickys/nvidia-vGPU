// SPDX-License-Identifier: MIT
// VK_EXT_headless_surface.
//
//   test_vulkan_headless_surface.exe <vulkan-1.dll> <icd.dll>
//     runs through the Vulkan loader (VK_LUNARG_direct_driver_loading,
//     exclusive) and then on the ICD's own entry points, on a real adapter.
//   test_vulkan_headless_surface_fixture.exe [<vulkan-1.dll>]
//     links the ICD with controlled WDDM callbacks. Pass the loader DLL to run
//     through the loader with the same callbacks.
//
// A headless surface has no window and no queue family can present to it. What
// the driver does is observed through the surface support query, which succeeds
// only for a surface the driver created and still holds, and through the
// application's allocation callbacks. A driver that hands out a handle without
// creating anything fails both.
//
// All judged calls are valid usage. A structure of an unknown type and a looping
// chain are not, so those are counted separately as robustness checks.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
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

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance, const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(VkInstance,
    const osvgpu_vulkan_discovery_backend *);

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
    for (UINT i = 0; i < args->NumAllocations; ++i)
        args->pAllocationInfo2[i].hAllocation = next++;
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

// Install discovery on the ICD handle before the loader wraps the instance.
static VkResult VKAPI_CALL create_instance(const VkInstanceCreateInfo *info,
    const VkAllocationCallbacks *allocator, VkInstance *instance)
{
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(
        vk_icdGetInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
    const VkResult result = create(info, allocator, instance);
    if (result == VK_SUCCESS) {
        static const osvgpu_vulkan_discovery_backend backend{nullptr, adapter_at, probe};
        osvgpu_vulkan_set_discovery_backend(*instance, &backend);
    }
    return result;
}

static PFN_vkVoidFunction VKAPI_CALL gipa(VkInstance instance, const char *name)
{
    if (name && !std::strcmp(name, "vkCreateInstance"))
        return reinterpret_cast<PFN_vkVoidFunction>(create_instance);
    return vk_icdGetInstanceProcAddr(instance, name);
}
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

static const char *current_path = "-";
static const char *current_section = "-";
static unsigned checks, failures, robustness_checks, robustness_failures;

static bool expect_at(bool ok, const char *expression, int line, bool robustness)
{
    ++(robustness ? robustness_checks : checks);
    if (!ok) {
        ++(robustness ? robustness_failures : failures);
        std::printf("FAIL path=%s section=%s line %d: %s\n", current_path, current_section,
            line, expression);
    }
    return ok;
}
#define EXPECT(expression) expect_at((expression), #expression, __LINE__, false)
#define ROBUST(expression) expect_at((expression), #expression, __LINE__, true)
// A failed prerequisite ends the run: later checks would crash.
#define NEED(expression) do { \
    if (!expect_at((expression), #expression, __LINE__, false)) { \
        std::puts("RESULT FAIL"); \
        std::fflush(stdout); \
        std::exit(1); \
    } \
} while (0)

// Application allocation callbacks that count what is live and can refuse.
struct Ledger {
    std::map<void *, size_t> live;
    int allowed = -1; // allocations still allowed; -1 never fails
    unsigned allocations = 0, refused = 0;
    VkAllocationCallbacks callbacks{};

    Ledger()
    {
        callbacks.pUserData = this;
        callbacks.pfnAllocation = allocate;
        callbacks.pfnReallocation = reallocate;
        callbacks.pfnFree = release;
    }
    static void *VKAPI_PTR allocate(void *user, size_t size, size_t alignment,
        VkSystemAllocationScope)
    {
        auto *self = static_cast<Ledger *>(user);
        if (self->allowed == 0) { ++self->refused; return nullptr; }
        if (self->allowed > 0) --self->allowed;
        void *memory = _aligned_malloc(size ? size : 1, alignment < 16 ? 16 : alignment);
        if (memory) { self->live[memory] = size; ++self->allocations; }
        return memory;
    }
    static void *VKAPI_PTR reallocate(void *user, void *original, size_t size,
        size_t alignment, VkSystemAllocationScope scope)
    {
        auto *self = static_cast<Ledger *>(user);
        if (!original) return allocate(user, size, alignment, scope);
        if (!size) { release(user, original); return nullptr; }
        void *memory = allocate(user, size, alignment, scope);
        if (!memory) return nullptr;
        const size_t old = self->live[original];
        std::memcpy(memory, original, old < size ? old : size);
        release(user, original);
        return memory;
    }
    static void VKAPI_PTR release(void *user, void *memory)
    {
        if (!memory) return;
        auto *self = static_cast<Ledger *>(user);
        const auto found = self->live.find(memory);
        if (!EXPECT(found != self->live.end())) return;
        self->live.erase(found);
        _aligned_free(memory);
    }
};

struct Path {
    const char *label;
    PFN_vkGetInstanceProcAddr gipa;
    bool direct;
    const void *instance_chain;
    const char *instance_chain_extension;
};

struct Instance {
    VkInstance handle = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    PFN_vkDestroyInstance destroy = nullptr;
    PFN_vkCreateHeadlessSurfaceEXT create_headless = nullptr;
    PFN_vkCreateWin32SurfaceKHR create_win32 = nullptr;
    PFN_vkDestroySurfaceKHR destroy_surface = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceSupportKHR support = nullptr;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties families = nullptr;
};

static Instance open_instance(const Path &path, bool headless,
    const VkAllocationCallbacks *allocator)
{
    std::vector<const char *> names{VK_KHR_SURFACE_EXTENSION_NAME,
        VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
    if (headless) names.push_back(VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME);
    if (path.instance_chain_extension) names.push_back(path.instance_chain_extension);
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pNext = path.instance_chain;
    info.pApplicationInfo = &application;
    info.enabledExtensionCount = static_cast<uint32_t>(names.size());
    info.ppEnabledExtensionNames = names.data();
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(
        path.gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    NEED(create);
    Instance out;
    NEED(create(&info, allocator, &out.handle) == VK_SUCCESS && out.handle);
#define LOAD(field, name) out.field = reinterpret_cast<PFN_##name>(path.gipa(out.handle, #name));
    LOAD(destroy, vkDestroyInstance)
    LOAD(create_headless, vkCreateHeadlessSurfaceEXT)
    LOAD(create_win32, vkCreateWin32SurfaceKHR)
    LOAD(destroy_surface, vkDestroySurfaceKHR)
    LOAD(support, vkGetPhysicalDeviceSurfaceSupportKHR)
    LOAD(families, vkGetPhysicalDeviceQueueFamilyProperties)
#undef LOAD
    const auto devices = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        path.gipa(out.handle, "vkEnumeratePhysicalDevices"));
    NEED(devices);
    uint32_t count = 0;
    const VkResult result = devices(out.handle, &count, nullptr);
    if (result != VK_SUCCESS || count != 1) {
        std::fprintf(stderr, "path=%s physical-device enumeration result=%d count=%u\n",
            path.label, int(result), count);
    }
    NEED(result == VK_SUCCESS && count == 1);
    NEED(devices(out.handle, &count, &out.physical) == VK_SUCCESS &&
        count == 1 && out.physical);
    NEED(out.destroy && out.create_win32 && out.destroy_surface && out.support &&
        out.families);
    return out;
}

// The ICD's own list: on the loader path the instance-less enumeration
// describes the installed driver, not the one loaded directly.
static void check_advertised(const Path &path)
{
    current_section = "advertised";
    const auto enumerate = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
        path.gipa(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties"));
    NEED(enumerate);
    uint32_t total = 0;
    NEED(enumerate(nullptr, &total, nullptr) == VK_SUCCESS && total);
    std::vector<VkExtensionProperties> list(total);
    uint32_t count = total;
    NEED(enumerate(nullptr, &count, list.data()) == VK_SUCCESS && count == total);
    unsigned found = 0, surface = 0;
    for (const auto &extension : list) {
        if (!std::strcmp(extension.extensionName, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME)) {
            ++found;
            EXPECT(extension.specVersion == VK_EXT_HEADLESS_SURFACE_SPEC_VERSION);
        }
        surface += !std::strcmp(extension.extensionName, VK_KHR_SURFACE_EXTENSION_NAME);
    }
    EXPECT(found == 1);
    EXPECT(surface == 1);
    for (uint32_t capacity = 0; capacity < total; ++capacity) {
        std::vector<VkExtensionProperties> part(total + 1);
        std::memset(part.data(), 0x5a, part.size() * sizeof(part[0]));
        uint32_t written = capacity;
        EXPECT(enumerate(nullptr, &written, part.data()) == VK_INCOMPLETE);
        EXPECT(written == capacity);
        for (uint32_t i = 0; i < capacity; ++i)
            EXPECT(!std::strcmp(part[i].extensionName, list[i].extensionName));
        EXPECT(static_cast<unsigned char>(part[capacity].extensionName[0]) == 0x5a);
    }
    std::printf("path=%s instance extensions=%u headless listed=%u\n", path.label, total,
        found);
}

static void check_dispatch(const Path &path)
{
    current_section = "dispatch";
    Instance without = open_instance(path, false, nullptr);
    // A loader may answer for a name itself; the ICD's entry points may not.
    if (path.direct) {
        EXPECT(without.create_headless == nullptr);
        EXPECT(path.gipa(VK_NULL_HANDLE, "vkCreateHeadlessSurfaceEXT") == nullptr);
    }
    without.destroy(without.handle, nullptr);
    Instance with = open_instance(path, true, nullptr);
    EXPECT(with.create_headless != nullptr);
    with.destroy(with.handle, nullptr);
}

// Every queue family: success and "cannot present", written over poison.
static void check_unpresentable(const Instance &instance, VkSurfaceKHR surface)
{
    uint32_t count = 0;
    instance.families(instance.physical, &count, nullptr);
    NEED(count >= 1);
    for (uint32_t family = 0; family < count; ++family) {
        VkBool32 supported = 0x5a5a5a5a;
        EXPECT(instance.support(instance.physical, family, surface, &supported) == VK_SUCCESS);
        EXPECT(supported == VK_FALSE);
    }
}

static VkSurfaceKHR make_headless(const Instance &instance,
    const VkAllocationCallbacks *allocator)
{
    VkHeadlessSurfaceCreateInfoEXT info{VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT};
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    NEED(instance.create_headless(instance.handle, &info, allocator, &surface) ==
        VK_SUCCESS && surface);
    return surface;
}

static void check_lifetime(const Path &path)
{
    current_section = "lifetime";
    Ledger own_instance, per_surface;
    Instance instance = open_instance(path, true, &own_instance.callbacks);
    NEED(instance.create_headless);
    const size_t idle = own_instance.live.size();
    // With a surface allocator: its ledger holds the surface until destruction.
    const VkSurfaceKHR first = make_headless(instance, &per_surface.callbacks);
    // The loader can defer ICD surface creation to the first support query.
    check_unpresentable(instance, first);
    EXPECT(per_surface.live.size() >= 1);
    const size_t one = per_surface.live.size();
    const VkSurfaceKHR second = make_headless(instance, &per_surface.callbacks);
    EXPECT(first != second);
    check_unpresentable(instance, second);
    EXPECT(per_surface.live.size() == 2 * one);
    // Destroying one leaves the other.
    instance.destroy_surface(instance.handle, first, &per_surface.callbacks);
    EXPECT(per_surface.live.size() == one);
    check_unpresentable(instance, second);
    instance.destroy_surface(instance.handle, second, &per_surface.callbacks);
    EXPECT(per_surface.live.empty());
    // Without one: the instance's allocator.
    const VkSurfaceKHR third = make_headless(instance, nullptr);
    check_unpresentable(instance, third);
    EXPECT(own_instance.live.size() > idle);
    instance.destroy_surface(instance.handle, third, nullptr);
    // A loader may keep bookkeeping of its own; the driver's part is released.
    if (path.direct) EXPECT(own_instance.live.size() == idle);
    instance.destroy_surface(instance.handle, VK_NULL_HANDLE, nullptr);
    std::printf("path=%s surfaces: %zu allocation(s) each through the surface allocator\n",
        path.label, one);
    instance.destroy(instance.handle, &own_instance.callbacks);
    EXPECT(own_instance.live.empty());
}

static void check_out_of_memory(const Path &path)
{
    current_section = "out-of-memory";
    Instance instance = open_instance(path, true, nullptr);
    NEED(instance.create_headless);
    VkHeadlessSurfaceCreateInfoEXT info{VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT};
    int points = 0;
    for (;; ++points) {
        NEED(points < 16);
        Ledger ledger;
        ledger.allowed = points;
        VkSurfaceKHR surface = reinterpret_cast<VkSurfaceKHR>(uintptr_t{0x5a5a5a58});
        const VkResult result = instance.create_headless(instance.handle, &info,
            &ledger.callbacks, &surface);
        if (result == VK_SUCCESS) {
            EXPECT(ledger.refused == 0 && surface);
            instance.destroy_surface(instance.handle, surface, &ledger.callbacks);
            EXPECT(ledger.live.empty());
            break;
        }
        EXPECT(result == VK_ERROR_OUT_OF_HOST_MEMORY);
        EXPECT(ledger.refused >= 1);
        EXPECT(ledger.live.empty());
    }
    EXPECT(points >= 1);
    std::printf("path=%s failed and recovered at %d allocation point(s)\n", path.label, points);
    instance.destroy(instance.handle, nullptr);
}

// Headless and Win32 surfaces of one instance do not disturb each other.
static void check_with_window_surface(const Path &path)
{
    current_section = "with-window-surface";
    Instance instance = open_instance(path, true, nullptr);
    NEED(instance.create_headless);
    const HWND window = CreateWindowExA(0, "STATIC", "headless-surface-test", WS_POPUP,
        0, 0, 64, 64, nullptr, nullptr, GetModuleHandleA(nullptr), nullptr);
    NEED(window);
    VkWin32SurfaceCreateInfoKHR info{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    info.hinstance = GetModuleHandleA(nullptr);
    info.hwnd = window;
    const VkSurfaceKHR before = make_headless(instance, nullptr);
    VkSurfaceKHR windowed = VK_NULL_HANDLE;
    NEED(instance.create_win32(instance.handle, &info, nullptr, &windowed) == VK_SUCCESS);
    const VkSurfaceKHR after = make_headless(instance, nullptr);
    EXPECT(windowed != before && windowed != after);
    check_unpresentable(instance, before);
    check_unpresentable(instance, windowed);
    check_unpresentable(instance, after);
    instance.destroy_surface(instance.handle, windowed, nullptr);
    DestroyWindow(window);
    // No window to lose: both stay valid.
    check_unpresentable(instance, before);
    check_unpresentable(instance, after);
    instance.destroy_surface(instance.handle, before, nullptr);
    check_unpresentable(instance, after);
    instance.destroy_surface(instance.handle, after, nullptr);
    instance.destroy(instance.handle, nullptr);
}

#ifdef OSVGPU_WDDM_FIXTURE
// No application may chain these: the driver skips the unknown structure and
// refuses the loop.
static void check_chains(const Path &path)
{
    current_section = "chain-robustness";
    Instance instance = open_instance(path, true, nullptr);
    NEED(instance.create_headless);
    VkBaseInStructure second{static_cast<VkStructureType>(0x7f000002), nullptr};
    VkBaseInStructure first{static_cast<VkStructureType>(0x7f000001), &second};
    VkHeadlessSurfaceCreateInfoEXT info{VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT,
        &first};
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    ROBUST(instance.create_headless(instance.handle, &info, nullptr, &surface) == VK_SUCCESS &&
        surface);
    instance.destroy_surface(instance.handle, surface, nullptr);
    second.pNext = &first;
    surface = reinterpret_cast<VkSurfaceKHR>(uintptr_t{0x5a5a5a58});
    ROBUST(instance.create_headless(instance.handle, &info, nullptr, &surface) ==
        VK_ERROR_VALIDATION_FAILED_EXT);
    ROBUST(surface == VK_NULL_HANDLE);
    instance.destroy(instance.handle, nullptr);
}
#endif

static void run_path(const Path &path)
{
    current_path = path.label;
    if (path.direct) check_advertised(path);
    check_dispatch(path);
    check_lifetime(path);
    // The loader may create the ICD surface during the support query, where
    // its own error handling determines what the application sees.
    if (path.direct) check_out_of_memory(path);
    check_with_window_surface(path);
#ifdef OSVGPU_WDDM_FIXTURE
    if (path.direct) check_chains(path);
#endif
    std::printf("path=%s done checks=%u failures=%u\n", path.label, checks, failures);
}

static PFN_vkGetInstanceProcAddr export_of(HMODULE module, const char *name)
{
    const FARPROC raw = GetProcAddress(module, name);
    PFN_vkGetInstanceProcAddr function = nullptr;
    std::memcpy(&function, &raw, sizeof(raw));
    NEED(function);
    return function;
}

static void run_loader(HMODULE loader, PFN_vkGetInstanceProcAddr icd_gipa,
    const char *label)
{
    current_path = label;
    VkDirectDriverLoadingInfoLUNARG driver{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    std::memcpy(&driver.pfnGetInstanceProcAddr, &icd_gipa, sizeof(icd_gipa));
    VkDirectDriverLoadingListLUNARG list{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
    list.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
    list.driverCount = 1;
    list.pDrivers = &driver;
    const Path through_loader{label, export_of(loader, "vkGetInstanceProcAddr"), false,
        &list, VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME};
    run_path(through_loader);
}

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#ifdef OSVGPU_WDDM_FIXTURE
    if (argc > 2) {
        std::fprintf(stderr, "usage: %s [<vulkan-1.dll>]\n", argv[0]);
        return 2;
    }
    if (argc == 2) {
        const HMODULE loader = LoadLibraryA(argv[1]);
        NEED(loader);
        run_loader(loader, fixture::gipa, "loader-fixture");
    } else {
        const Path direct{"icd-fixture", fixture::gipa, true, nullptr, nullptr};
        run_path(direct);
    }
#else
    if (argc != 3) {
        std::fprintf(stderr, "usage: %s <vulkan-1.dll> <icd.dll>\n", argv[0]);
        return 2;
    }
    const HMODULE loader = LoadLibraryA(argv[1]);
    const HMODULE icd = LoadLibraryA(argv[2]);
    if (!loader || !icd) {
        std::fprintf(stderr, "cannot load the loader or the ICD\n");
        return 2;
    }
    const auto icd_gipa = export_of(icd, "vk_icdGetInstanceProcAddr");
    run_loader(loader, icd_gipa, "loader");
    const Path direct{"icd", icd_gipa, true, nullptr, nullptr};
    run_path(direct);
#endif
    std::printf("checks=%u failures=%u\n", checks, failures);
    std::printf("robustness (not application-valid usage) checks=%u failures=%u\n",
        robustness_checks, robustness_failures);
    const bool failed = failures || robustness_failures;
    std::puts(failed ? "RESULT FAIL" : "RESULT PASS");
    return failed ? 1 : 0;
}
