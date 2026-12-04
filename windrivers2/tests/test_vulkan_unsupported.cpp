// SPDX-License-Identifier: MIT
// Commands the shipped ICD (Vulkan 1.0) must not resolve. The commands and the
// extensions that provide them come from vk.xml through
// tools/gen_vulkan_unsupported.py (vulkan_unsupported_table.inc). It extends
// the lookup and refusal checks of test_vulkan_dynamic_state.cpp from three
// hand-listed extensions to a generated table.
//
//   test_vulkan_unsupported.exe <vulkan-1.dll> <icd.dll>
//     runs every check twice: through the Vulkan loader
//     (VK_LUNARG_direct_driver_loading, exclusive) and on the ICD's own
//     entry points with no loader.
//   test_vulkan_unsupported_fixture.exe   (-DOSVGPU_WDDM_FIXTURE)
//     links the ICD with controlled WDDM callbacks; ICD entry points only.
//
// Without a flag this is the check for release driver 357 (transfer only):
// every extension in the table is absent. --attachment-work (as an extra last
// argument) is the profile of an adapter with attachment work, whose driver
// offers VK_EXT_discard_rectangles, VK_EXT_color_write_enable,
// VK_EXT_extended_dynamic_state3, VK_KHR_draw_indirect_count,
// VK_AMD_draw_indirect_count, VK_EXT_multi_draw and
// VK_EXT_conditional_rendering: all seven must then be listed. A command in
// the table is then available if one of these provides it without a further
// condition (or with a condition whose extension is listed too). An available
// command must resolve on a device with the listed extensions enabled and
// through the ICD's instance lookup, and nowhere else. Every other command,
// among them the ones VK_EXT_extended_dynamic_state3 provides only together with
// a further extension, stays unresolved.
//
// For every extension that provides a listed command, and every unadvertised
// extension those depend on:
//   * it is in neither the instance nor the device extension list;
//   * a device that enables its advertised dependencies is created (control);
//   * adding the extension, followed by its unadvertised dependencies, gives
//     VK_ERROR_EXTENSION_NOT_PRESENT. The extension precedes the missing ones,
//     so the refusal is "isolated" to it when nothing else is missing and no
//     core version is needed. It is a "closure" refusal when other unadvertised
//     device extensions are in the request too.
// An instance extension is requested the same way from vkCreateInstance.
// A device extension whose dependencies need a core version above 1.0, or an
// instance extension this driver lacks, cannot be requested validly at all.
// Those requests are still made, but only as robustness checks: they have their
// own counters and never decide a command's result.
// For every listed command, vkGetDeviceProcAddr returns NULL on a plain device,
// on a device with every advertised extension enabled and on each control
// device. On the ICD itself vk_icdGetInstanceProcAddr (with and without an
// instance) and vk_icdGetPhysicalDeviceProcAddr return NULL too. The loader's
// vkGetInstanceProcAddr hands out its own trampolines, so its answers are
// printed and not judged.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#ifdef OSVGPU_VULKAN_CATALOG_SWEEP
#include "vulkan_native_probe.hpp"
#endif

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

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

struct UnsupportedExtension {
    const char *name;
    bool instance;
    bool provides;
    unsigned core_minor;
    unsigned dependency_count;
    unsigned char dependencies[12];
};
struct UnsupportedCommand {
    const char *name;
    bool physical;
    unsigned core_minor;
    unsigned provider_count;
    unsigned char providers[3];
    // Null: the provider has the command by itself. Else the extensions the
    // provider's condition names.
    const char *conditions[3];
};
#include "vulkan_unsupported_table.inc"

static constexpr size_t extension_total =
    sizeof(unsupported_extensions) / sizeof(unsupported_extensions[0]);
static constexpr size_t command_total =
    sizeof(unsupported_commands) / sizeof(unsupported_commands[0]);

#ifdef OSVGPU_VULKAN_CATALOG_SWEEP
static int unsupported_fatal()
{
    return vulkan_probe::finish("vulkan checks", 2);
}
#else
static int unsupported_fatal()
{
    return 2;
}
#endif
#define CHECK(expression) do { \
    if (!(expression)) { \
        std::printf("FATAL line %d: %s\n", __LINE__, #expression); \
        std::fflush(stdout); \
        std::exit(unsupported_fatal()); \
    } \
} while (0)

static unsigned checks, failures;

// The profile under test, and the extensions an adapter with attachment work
// offers beyond the ones the table covers as unsupported.
static bool attachment_work;
static const char *const attachment_work_extensions[] = {"VK_EXT_discard_rectangles",
    "VK_EXT_color_write_enable", "VK_EXT_extended_dynamic_state3",
    "VK_KHR_draw_indirect_count", "VK_AMD_draw_indirect_count", "VK_EXT_multi_draw",
    "VK_EXT_conditional_rendering"};

static bool offered(const char *name)
{
    if (!attachment_work) return false;
    for (const char *other : attachment_work_extensions)
        if (!std::strcmp(name, other)) return true;
    return false;
}
static unsigned robustness_checks, robustness_failures;

// How enabling a providing extension was judged on one path.
enum class Refusal { none, isolated, closure, robustness_only };

static const char *refusal_label(Refusal kind)
{
    switch (kind) {
    case Refusal::isolated: return "isolated";
    case Refusal::closure: return "closure";
    case Refusal::robustness_only: return "no-valid-request";
    default: return "not-requested";
    }
}

// A request that no application can make validly.
static void robustness(bool ok, const char *path, const char *extension, VkResult result)
{
    ++robustness_checks;
    if (ok) return;
    ++robustness_failures;
    std::printf("ROBUSTNESS FAIL path=%s device creation with %s returned %d\n", path,
        extension, result);
}

// One judged assertion. A failure is reported and the run continues, so that
// one wrong name cannot hide another.
static bool expect(bool ok, const char *format, ...)
{
    ++checks;
    if (!ok) {
        ++failures;
        std::va_list arguments;
        va_start(arguments, format);
        std::printf("FAIL ");
        std::vprintf(format, arguments);
        std::printf("\n");
        va_end(arguments);
    }
    return ok;
}

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance, const char *);
extern "C" PFN_vkVoidFunction VKAPI_CALL vk_icdGetPhysicalDeviceProcAddr(
    VkInstance, const char *);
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

// One way to reach the driver: through the loader, or the ICD's entry points.
struct Path {
    const char *label;
    PFN_vkGetInstanceProcAddr gipa;
    bool direct; // no loader in between
    PFN_vkGetInstanceProcAddr physical_lookup; // direct only
    const void *instance_chain;
    const char *instance_chain_extension;
};

struct Driver {
    const Path *path;
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    PFN_vkCreateDevice create_device = nullptr;
    PFN_vkGetDeviceProcAddr gdpa = nullptr;
};

static bool listed(const std::vector<VkExtensionProperties> &list, const char *name)
{
    for (const auto &property : list)
        if (!std::strcmp(property.extensionName, name)) return true;
    return false;
}

// Whether a device with every listed extension enabled has the command: an
// offered provider has it, by itself or with a listed extension its condition
// names. Only offered providers count; a listed provider that is not offered has
// already failed.
static bool available(const UnsupportedCommand &command,
    const std::vector<VkExtensionProperties> &list)
{
    if (command.core_minor) return false;
    for (unsigned p = 0; p < command.provider_count; ++p) {
        const char *provider = unsupported_extensions[command.providers[p]].name;
        if (!offered(provider) || !listed(list, provider)) continue;
        if (!command.conditions[p]) return true;
        std::string names = command.conditions[p];
        for (size_t start = 0; start < names.size();) {
            size_t end = names.find(' ', start);
            if (end == std::string::npos) end = names.size();
            if (listed(list, names.substr(start, end - start).c_str())) return true;
            start = end + 1;
        }
    }
    return false;
}

template <typename Function>
static Function lookup(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, const char *name)
{
    return reinterpret_cast<Function>(gipa(instance, name));
}

static VkResult create_instance(const Path &path, const std::vector<const char *> &names,
    VkInstance *instance)
{
    std::vector<const char *> extensions = names;
    if (path.instance_chain_extension) extensions.push_back(path.instance_chain_extension);
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pNext = path.instance_chain;
    info.pApplicationInfo = &application;
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    const auto create = lookup<PFN_vkCreateInstance>(path.gipa, VK_NULL_HANDLE,
        "vkCreateInstance");
    CHECK(create);
    return create(&info, nullptr, instance);
}

static VkResult create_device(const Driver &driver, const std::vector<const char *> &names,
    VkDevice *device)
{
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = static_cast<uint32_t>(names.size());
    info.ppEnabledExtensionNames = names.data();
    *device = VK_NULL_HANDLE;
    return driver.create_device(driver.physical, &info, nullptr, device);
}

static void destroy_device(const Driver &driver, VkDevice device)
{
    const auto destroy = reinterpret_cast<PFN_vkDestroyDevice>(
        driver.gdpa(device, "vkDestroyDevice"));
    CHECK(destroy);
    destroy(device, nullptr);
}

struct CommandState {
    bool ok = true;
    unsigned lookups = 0;
};

// The command resolves on this device exactly when "wanted" says so.
static void check_device_lookup(const Driver &driver, VkDevice device, const char *device_label,
    size_t command, std::vector<CommandState> &states, bool wanted = false)
{
    const char *name = unsupported_commands[command].name;
    ++states[command].lookups;
    if (!expect((driver.gdpa(device, name) != nullptr) == wanted,
            "path=%s vkGetDeviceProcAddr(%s device, %s) is %sNULL", driver.path->label,
            device_label, name, wanted ? "" : "not "))
        states[command].ok = false;
}

// "enabled": the extensions the device enables, whose available commands resolve.
static void check_device(const Driver &driver, VkDevice device, const char *device_label,
    std::vector<CommandState> &states,
    const std::vector<VkExtensionProperties> &enabled = {})
{
    // The lookup being judged does resolve a command the device has.
    CHECK(driver.gdpa(device, "vkCmdCopyBuffer"));
    for (size_t i = 0; i < command_total; ++i)
        check_device_lookup(driver, device, device_label, i, states,
            available(unsupported_commands[i], enabled));
}

// On the ICD itself no lookup resolves the name, except that the instance
// lookup resolves an available device command (the instance enables the
// dependency of its extension).
static void check_driver_lookups(const Driver &driver, std::vector<CommandState> &states,
    const std::vector<VkExtensionProperties> &device_list)
{
    const Path &path = *driver.path;
    // Positive control for each of the three lookups.
    CHECK(path.gipa(driver.instance, "vkCmdCopyBuffer"));
    CHECK(path.gipa(driver.instance, "vkGetPhysicalDeviceProperties"));
    CHECK(path.gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    CHECK(path.physical_lookup(driver.instance, "vkGetPhysicalDeviceFeatures2KHR"));
    for (size_t i = 0; i < command_total; ++i) {
        const char *name = unsupported_commands[i].name;
        states[i].lookups += 3;
        const bool wanted = available(unsupported_commands[i], device_list);
        bool ok = expect((path.gipa(driver.instance, name) != nullptr) == wanted,
            "path=%s vk_icdGetInstanceProcAddr(instance, %s) is %sNULL", path.label, name,
            wanted ? "" : "not ");
        ok &= expect(!path.gipa(VK_NULL_HANDLE, name),
            "path=%s vk_icdGetInstanceProcAddr(NULL, %s) is not NULL", path.label, name);
        ok &= expect(!path.physical_lookup(driver.instance, name),
            "path=%s vk_icdGetPhysicalDeviceProcAddr(instance, %s) is not NULL", path.label,
            name);
        if (!ok) states[i].ok = false;
    }
}

static std::string joined(const std::vector<const char *> &names)
{
    std::string text;
    for (const char *name : names) {
        if (!text.empty()) text += ',';
        text += name;
    }
    return text.empty() ? "-" : text;
}

[[maybe_unused]] static void run_path(const Path &path)
{
    std::printf("=== path=%s\n", path.label);
    const unsigned failures_before = failures;
    std::vector<CommandState> states(command_total);
    std::vector<bool> extension_ok(extension_total, true);

    // Instance extensions.
    const auto enumerate_instance = lookup<PFN_vkEnumerateInstanceExtensionProperties>(
        path.gipa, VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties");
    CHECK(enumerate_instance);
    uint32_t count = 0;
    CHECK(enumerate_instance(nullptr, &count, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> instance_list(count);
    CHECK(enumerate_instance(nullptr, &count, instance_list.data()) == VK_SUCCESS);
    instance_list.resize(count);
    for (const auto &property : instance_list)
        std::printf("path=%s instance extension listed: %s\n", path.label,
            property.extensionName);
    CHECK(listed(instance_list, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME));

    std::vector<const char *> instance_enabled;
    for (size_t i = 0; i < extension_total; ++i) {
        const UnsupportedExtension &extension = unsupported_extensions[i];
        if (extension.provides && !expect(!listed(instance_list, extension.name),
                "path=%s %s is in the instance extension list", path.label, extension.name))
            extension_ok[i] = false;
        // Only dependencies are enabled. A listed provider has already failed.
        if (extension.instance && !extension.provides && listed(instance_list, extension.name))
            instance_enabled.push_back(extension.name);
    }

    // The advertised device extensions are enabled together below;
    // VK_EXT_debug_marker depends on this instance extension.
    if (listed(instance_list, VK_EXT_DEBUG_REPORT_EXTENSION_NAME))
        instance_enabled.push_back(VK_EXT_DEBUG_REPORT_EXTENSION_NAME);

    // Unadvertised instance extensions, providers included, are refused. A plain
    // instance with the advertised ones is the control, created below.
    std::vector<Refusal> refusals(extension_total, Refusal::none);
    unsigned instance_refused_count = 0;
    for (size_t i = 0; i < extension_total; ++i) {
        const UnsupportedExtension &extension = unsupported_extensions[i];
        if (!extension.instance || listed(instance_list, extension.name)) continue;
        CHECK(!extension.core_minor);
        std::vector<const char *> request = instance_enabled;
        request.push_back(extension.name);
        std::vector<const char *> missing;
        for (unsigned d = 0; d < extension.dependency_count; ++d) {
            const UnsupportedExtension &other =
                unsupported_extensions[extension.dependencies[d]];
            CHECK(other.instance);
            if (!listed(instance_list, other.name)) missing.push_back(other.name);
        }
        request.insert(request.end(), missing.begin(), missing.end());
        VkInstance refused = VK_NULL_HANDLE;
        const VkResult result = create_instance(path, request, &refused);
        if (!expect(result == VK_ERROR_EXTENSION_NOT_PRESENT,
                "path=%s instance creation with %s returned %d", path.label,
                extension.name, result))
            extension_ok[i] = false;
        if (result == VK_SUCCESS && refused)
            lookup<PFN_vkDestroyInstance>(path.gipa, refused, "vkDestroyInstance")(
                refused, nullptr);
        refusals[i] = missing.empty() ? Refusal::isolated : Refusal::closure;
        ++instance_refused_count;
        std::printf("path=%s instance extension %s refused with %d refusal=%s\n",
            path.label, extension.name, result, refusal_label(refusals[i]));
    }

    Driver driver;
    driver.path = &path;
    CHECK(create_instance(path, instance_enabled, &driver.instance) == VK_SUCCESS);
    std::printf("path=%s instance enables %s\n", path.label,
        joined(instance_enabled).c_str());
#ifdef OSVGPU_WDDM_FIXTURE
    const osvgpu_vulkan_discovery_backend backend{nullptr, fixture::adapter_at,
        fixture::probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(driver.instance, &backend);
#endif
    const auto enumerate_physical = lookup<PFN_vkEnumeratePhysicalDevices>(path.gipa,
        driver.instance, "vkEnumeratePhysicalDevices");
    CHECK(enumerate_physical);
    count = 1;
    CHECK(enumerate_physical(driver.instance, &count, &driver.physical) == VK_SUCCESS);
    CHECK(count == 1 && driver.physical);
    driver.create_device = lookup<PFN_vkCreateDevice>(path.gipa, driver.instance,
        "vkCreateDevice");
    driver.gdpa = lookup<PFN_vkGetDeviceProcAddr>(path.gipa, driver.instance,
        "vkGetDeviceProcAddr");
    CHECK(driver.create_device && driver.gdpa);

    const auto get_properties = lookup<PFN_vkGetPhysicalDeviceProperties>(path.gipa,
        driver.instance, "vkGetPhysicalDeviceProperties");
    const auto get_families = lookup<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        path.gipa, driver.instance, "vkGetPhysicalDeviceQueueFamilyProperties");
    CHECK(get_properties && get_families);
    VkPhysicalDeviceProperties properties{};
    get_properties(driver.physical, &properties);
    std::printf("path=%s device=\"%s\" vendor=0x%04x device_id=0x%04x api=%u.%u\n",
        path.label, properties.deviceName, properties.vendorID, properties.deviceID,
        VK_API_VERSION_MAJOR(properties.apiVersion),
        VK_API_VERSION_MINOR(properties.apiVersion));
    // The expectations for the core 1.1-1.4 names rest on this.
    CHECK(VK_API_VERSION_MAJOR(properties.apiVersion) == 1 &&
        VK_API_VERSION_MINOR(properties.apiVersion) == 0);
    VkQueueFamilyProperties families[4]{};
    uint32_t family_count = 4;
    get_families(driver.physical, &family_count, families);
    for (uint32_t i = 0; i < family_count; ++i)
        std::printf("path=%s queue family %u flags=0x%x count=%u\n", path.label, i,
            families[i].queueFlags, families[i].queueCount);
    if (path.direct) {
        const auto version = lookup<PFN_vkEnumerateInstanceVersion>(path.gipa,
            VK_NULL_HANDLE, "vkEnumerateInstanceVersion");
        uint32_t reported = 0;
        CHECK(version && version(&reported) == VK_SUCCESS);
        std::printf("path=%s ICD instance version %u.%u\n", path.label,
            VK_API_VERSION_MAJOR(reported), VK_API_VERSION_MINOR(reported));
        CHECK(VK_API_VERSION_MINOR(reported) == 0);
    }

    // Device extensions.
    const auto enumerate_device = lookup<PFN_vkEnumerateDeviceExtensionProperties>(
        path.gipa, driver.instance, "vkEnumerateDeviceExtensionProperties");
    CHECK(enumerate_device);
    count = 0;
    CHECK(enumerate_device(driver.physical, nullptr, &count, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> device_list(count);
    CHECK(enumerate_device(driver.physical, nullptr, &count, device_list.data()) ==
        VK_SUCCESS);
    device_list.resize(count);
    std::vector<const char *> all_advertised;
    for (const auto &property : device_list) {
        std::printf("path=%s device extension listed: %s\n", path.label,
            property.extensionName);
        all_advertised.push_back(property.extensionName);
    }
    CHECK(listed(device_list, VK_KHR_MAINTENANCE1_EXTENSION_NAME));
    for (const char *name : attachment_work_extensions)
        expect(listed(device_list, name) == attachment_work, "path=%s %s is %slisted",
            path.label, name, attachment_work ? "not " : "");
    for (size_t i = 0; i < extension_total; ++i)
        if (unsupported_extensions[i].provides && !offered(unsupported_extensions[i].name) &&
            !expect(!listed(device_list, unsupported_extensions[i].name),
                "path=%s %s is in the device extension list", path.label,
                unsupported_extensions[i].name))
            extension_ok[i] = false;

    // Lookup on a plain device and with everything advertised enabled.
    VkDevice device = VK_NULL_HANDLE;
    CHECK(create_device(driver, {}, &device) == VK_SUCCESS);
    check_device(driver, device, "plain", states);
    destroy_device(driver, device);
    const VkResult everything = create_device(driver, all_advertised, &device);
    if (expect(everything == VK_SUCCESS,
            "path=%s device with every listed extension returned %d", path.label,
            everything)) {
        check_device(driver, device, "all-advertised", states, device_list);
        destroy_device(driver, device);
    }
    if (path.direct) check_driver_lookups(driver, states, device_list);

    // Enabling each unadvertised device extension is refused.
    unsigned refused_count = 0, isolated_count = 0, no_valid_count = 0;
    for (size_t i = 0; i < extension_total; ++i) {
        const UnsupportedExtension &extension = unsupported_extensions[i];
        if (extension.instance) continue;
        if (listed(device_list, extension.name)) {
            // Only a dependency may be advertised; a provider failed above.
            std::printf("path=%s dependency %s is advertised\n", path.label, extension.name);
            continue;
        }
        std::vector<const char *> advertised, missing, missing_instance;
        for (unsigned d = 0; d < extension.dependency_count; ++d) {
            const UnsupportedExtension &other =
                unsupported_extensions[extension.dependencies[d]];
            if (other.instance) {
                if (!listed(instance_list, other.name))
                    missing_instance.push_back(other.name);
            } else if (listed(device_list, other.name)) {
                advertised.push_back(other.name);
            } else {
                missing.push_back(other.name);
            }
        }
        const VkResult control = create_device(driver, advertised, &device);
        if (!expect(control == VK_SUCCESS,
                "path=%s control device with the advertised dependencies of %s returned %d",
                path.label, extension.name, control)) {
            extension_ok[i] = false;
            continue;
        }
        // Dependencies alone do not unlock the commands.
        for (size_t c = 0; c < command_total; ++c)
            for (unsigned p = 0; p < unsupported_commands[c].provider_count; ++p)
                if (unsupported_commands[c].providers[p] == i)
                    check_device_lookup(driver, device, "dependencies-only", c, states);
        destroy_device(driver, device);

        std::vector<const char *> request = advertised;
        request.push_back(extension.name);
        request.insert(request.end(), missing.begin(), missing.end());
        const VkResult result = create_device(driver, request, &device);
        VkResult wanted = VK_ERROR_EXTENSION_NOT_PRESENT;
#ifdef OSVGPU_WDDM_FIXTURE
        // The WDDM fixture build alone accepts VK_KHR_maintenance3 without
        // listing it. No listed command needs it as a provider; the shipped
        // ICD, tested natively, refuses it.
        if (!extension.provides &&
            !std::strcmp(extension.name, VK_KHR_MAINTENANCE3_EXTENSION_NAME)) {
            wanted = VK_SUCCESS;
            std::printf("NOTE fixture build accepts unlisted %s\n", extension.name);
        }
#endif
        const bool refused_ok = result == wanted && (result == VK_SUCCESS || !device);
        if (!missing_instance.empty() || extension.core_minor) {
            refusals[i] = Refusal::robustness_only;
            robustness(refused_ok, path.label, extension.name, result);
            ++no_valid_count;
        } else {
            refusals[i] = missing.empty() ? Refusal::isolated : Refusal::closure;
            if (!expect(refused_ok, "path=%s device creation with %s returned %d",
                    path.label, extension.name, result))
                extension_ok[i] = false;
            ++refused_count;
            isolated_count += refusals[i] == Refusal::isolated;
        }
        if (result == VK_SUCCESS && device) destroy_device(driver, device);
        std::printf("path=%s extension %s provider=%d control(%s)=%d result=%d "
            "refusal=%s needs_core=%s%u also_missing=%s missing_instance=%s\n",
            path.label, extension.name, extension.provides, joined(advertised).c_str(),
            control, result, refusal_label(refusals[i]), extension.core_minor ? "1." : "",
            extension.core_minor, joined(missing).c_str(),
            joined(missing_instance).c_str());
    }

    unsigned passed = 0;
    for (size_t i = 0; i < command_total; ++i) {
        const UnsupportedCommand &command = unsupported_commands[i];
        std::string providers, how;
        for (unsigned p = 0; p < command.provider_count; ++p) {
            if (p) how += '+';
            how += refusal_label(refusals[command.providers[p]]);
            if (p) providers += '+';
            providers += unsupported_extensions[command.providers[p]].name;
            if (!extension_ok[command.providers[p]]) states[i].ok = false;
        }
        if (available(command, device_list)) how += "(available)";
        if (command.core_minor) {
            const std::string core = "core-1." + std::to_string(command.core_minor);
            providers = providers.empty() ? core : core + '+' + providers;
        }
        const char *loader_answer = "";
        if (!path.direct)
            loader_answer = path.gipa(driver.instance, command.name) ?
                " loader_gipa=trampoline(not judged)" : " loader_gipa=NULL(not judged)";
        std::printf("path=%s command %s level=%s provided_by=%s refusal=%s "
            "lookups=%u%s %s\n",
            path.label, command.name, command.physical ? "physical-device" : "device",
            providers.c_str(), how.empty() ? "-" : how.c_str(), states[i].lookups,
            loader_answer,
            states[i].ok ? "PASS" : "FAIL");
        passed += states[i].ok;
    }
    std::printf("path=%s commands_passed=%u/%zu device_extensions_refused=%u "
        "isolated=%u instance_extensions_refused=%u no_valid_request=%u "
        "new_failures=%u\n", path.label, passed, command_total, refused_count,
        isolated_count, instance_refused_count, no_valid_count,
        failures - failures_before);

    lookup<PFN_vkDestroyInstance>(path.gipa, driver.instance, "vkDestroyInstance")(
        driver.instance, nullptr);
}

#ifdef OSVGPU_VULKAN_CATALOG_SWEEP
#include "vulkan_catalog_sweep.hpp"
#endif

static void run_selected_path(const Path &path)
{
#ifdef OSVGPU_VULKAN_CATALOG_SWEEP
    run_catalog_path(path);
#else
    run_path(path);
#endif
}

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef OSVGPU_VULKAN_CATALOG_SWEEP
    vulkan_probe::Arguments args;
    if (!vulkan_probe::parse(argc, argv, {2, {}, false, true}, args))
        return vulkan_probe::finish("arguments", 2);
    if (probe_running_under_wine())
        return vulkan_probe::finish("native Vulkan on Wine", 2);
    const HMODULE loader = LoadLibraryA(args.positional[0]);
    const HMODULE icd = LoadLibraryA(args.positional[1]);
    if (!loader || !icd)
        return vulkan_probe::finish("vulkan setup", 2);
    attachment_work = args.attachment_work;
#else
    if (argc > 1 && !std::strcmp(argv[argc - 1], "--attachment-work")) {
        attachment_work = true;
        --argc;
    }
#endif
    std::printf("profile=%s\n", attachment_work ? "attachment-work" : "release-357");
    unsigned core_commands = 0, providers = 0;
    for (const auto &command : unsupported_commands) core_commands += command.core_minor != 0;
    for (const auto &extension : unsupported_extensions) providers += extension.provides;
    std::printf("table: commands=%zu core_1.1_to_1.4=%u extension=%zu "
        "provider_extensions=%u extensions_with_dependencies=%zu\n", command_total,
        core_commands, command_total - core_commands, providers, extension_total);
#ifdef OSVGPU_WDDM_FIXTURE
    (void)argv;
    CHECK(argc == 1);
    std::puts("mode=offline-fixture extensions=as-shipped");
    const Path direct{"icd-fixture",
        reinterpret_cast<PFN_vkGetInstanceProcAddr>(vk_icdGetInstanceProcAddr), true,
        reinterpret_cast<PFN_vkGetInstanceProcAddr>(vk_icdGetPhysicalDeviceProcAddr),
        nullptr, nullptr};
    run_selected_path(direct);
#else
#ifndef OSVGPU_VULKAN_CATALOG_SWEEP
    if (argc != 3) {
        std::fprintf(stderr, "usage: %s <vulkan-1.dll> <icd.dll>\n", argv[0]);
        return 2;
    }
    const HMODULE loader = LoadLibraryA(argv[1]);
    const HMODULE icd = LoadLibraryA(argv[2]);
    CHECK(loader && icd);
#endif
    char path_text[MAX_PATH]{};
    GetModuleFileNameA(loader, path_text, sizeof(path_text));
    std::printf("loader=%s\n", path_text);
    GetModuleFileNameA(icd, path_text, sizeof(path_text));
    std::printf("icd=%s\n", path_text);

    const auto export_of = [](HMODULE module, const char *name) {
        const FARPROC raw = GetProcAddress(module, name);
        PFN_vkGetInstanceProcAddr function = nullptr;
        std::memcpy(&function, &raw, sizeof(raw));
        CHECK(function);
        return function;
    };
    VkDirectDriverLoadingInfoLUNARG driver{
        VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    {
        const auto raw = export_of(icd, "vk_icdGetInstanceProcAddr");
        std::memcpy(&driver.pfnGetInstanceProcAddr, &raw, sizeof(raw));
    }
    VkDirectDriverLoadingListLUNARG list{
        VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
    list.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
    list.driverCount = 1;
    list.pDrivers = &driver;
    const Path through_loader{"loader", export_of(loader, "vkGetInstanceProcAddr"), false,
        nullptr, &list, VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME};
    run_selected_path(through_loader);
    const Path direct{"icd", export_of(icd, "vk_icdGetInstanceProcAddr"), true,
        export_of(icd, "vk_icdGetPhysicalDeviceProcAddr"), nullptr, nullptr};
    run_selected_path(direct);
#endif
    std::printf("checks=%u failures=%u\n", checks, failures);
    std::printf("robustness (no valid request exists) checks=%u failures=%u\n",
        robustness_checks, robustness_failures);
    const bool failed = failures || robustness_failures;
    std::puts(failed ? "RESULT FAIL" : "RESULT PASS");
#ifdef OSVGPU_VULKAN_CATALOG_SWEEP
    return vulkan_probe::finish("vulkan checks", failed ? 1 : 0);
#else
    return failed ? 1 : 0;
#endif
}
