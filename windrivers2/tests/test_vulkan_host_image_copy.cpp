// SPDX-License-Identifier: MIT
// VK_EXT_host_image_copy and its dependency VK_KHR_format_feature_flags2.
//
// Native:  test_vulkan_host_image_copy.exe <vulkan-1.dll> <icd.dll> <profile> [--icd-direct]
//   Through the Khronos loader, which loads exactly the named ICD with
//   VK_LUNARG_direct_driver_loading. --icd-direct calls the ICD without the
//   loader, which is the only way to see what its instance lookup returns.
// Offline: test_vulkan_host_image_copy_fixture.exe <profile>, linked with the
//   fixture ICD; tests/vulkan_fake_kmt.hpp performs the GPU copies.
//
// <profile> is what the miniport must turn out to be:
//   released  2026.11.27.357: transfer queue, without the copy fix; the
//             extensions are not offered
//   fixed     transfer queue, with OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128
//   graphics  graphics and transfer queue, with the copy fix
//   compute   compute and transfer queue, with the copy fix
//   both      graphics, compute and transfer queue, with the copy fix
//
// All device resources live in one host-visible, host-coherent allocation that
// is compared byte for byte with a CPU model, including the bytes between
// resources. The specification defines host access to a linear image's memory
// only in the GENERAL and PREINITIALIZED layouts, so an image in any other
// layout is neither read nor written through the mapping: its bytes are checked
// after it returns to GENERAL, or through a GPU or host copy. Images whose
// texels must survive their first transition start PREINITIALIZED, because a
// transition from UNDEFINED discards the contents. Host copies are checked against that mapping and, in the other
// direction, against GPU copies on the transfer queue: what the host writes the
// GPU reads back into a buffer, and what the GPU writes the host reads. Before
// each submission every byte it will write is set to the complement of the
// expected value. Each command buffer ends with a transfer-write to host-read
// dependency; the host waits on a fence and invalidates before reading.
//
// The numbered sections use valid Vulkan only. Invalid calls and structures the
// specification does not allow in a chain are confined to the last section,
// "robustness", which is counted separately and supports no conformance or
// per-command claim.
#ifdef OSVGPU_TEST_FAKE_KMT
#include "vulkan_fake_kmt.hpp"
#else
#include <windows.h>
#include "vulkan_native_probe.hpp"
#endif
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#ifdef OSVGPU_TEST_FAKE_KMT
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetInstanceProcAddr(VkInstance, const char *);
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetPhysicalDeviceProcAddr(VkInstance, const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(
    VkInstance, const osvgpu_vulkan_discovery_backend *);
#endif

static unsigned failures, checks;
static unsigned robustness_failures, robustness_checks;
static const char *section = "setup";
static unsigned section_failures;
#define CHECK(expression) do { ++checks; if (!(expression)) { \
    ++failures; ++section_failures; \
    std::printf("FAIL [%s] line %d: %s\n", section, __LINE__, #expression); } } while (0)
static int finish_probe(int code)
{
#ifdef OSVGPU_TEST_FAKE_KMT
    std::fflush(stdout);
    return code;
#else
    return probe_finish(stdout, code);
#endif
}

#define REQUIRE(expression) do { ++checks; if (!(expression)) { \
    std::printf("FATAL [%s] line %d: %s\nRESULT fail\n", section, __LINE__, #expression); \
    std::exit(finish_probe(1)); } } while (0)
#define ROBUST(expression) do { ++robustness_checks; if (!(expression)) { \
    ++robustness_failures; ++section_failures; \
    std::printf("FAIL [%s] line %d: %s\n", section, __LINE__, #expression); } } while (0)

static void begin_section(const char *name) { section = name; section_failures = 0; }
static void end_section(const char *commands)
{
    std::printf("%s [%s] %s\n", section_failures ? "FAILED" : "ok", section, commands);
    std::fflush(stdout);
}

enum class profile_kind { released, fixed, graphics, compute, both };
static profile_kind profile;
static bool has_graphics()
{ return profile == profile_kind::graphics || profile == profile_kind::both; }
static bool has_compute()
{ return profile == profile_kind::compute || profile == profile_kind::both; }
static bool direct_icd;

static PFN_vkGetInstanceProcAddr gipa;
static PFN_vkGetInstanceProcAddr icd_physical_lookup; // direct mode only
static VkInstance instance;
static VkInstanceCreateInfo without_info; // no properties2
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static PFN_vkGetDeviceProcAddr gdpa;
static VkPhysicalDeviceMemoryProperties memory_properties;

#define INSTANCE_FN(name) auto name = reinterpret_cast<PFN_##name>(gipa(instance, #name))
#define DEVICE_FN(name) auto name = reinterpret_cast<PFN_##name>(gdpa(device, #name))

static uint32_t random_state = 0x6c078965u;
static uint8_t next_byte()
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return static_cast<uint8_t>(random_state >> 11);
}

// ---- setup --------------------------------------------------------------
static void create_instance_and_pick(const char *loader_path, const char *icd_path)
{
    std::vector<const char *> extensions{
        VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME};
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &application;
#ifdef OSVGPU_TEST_FAKE_KMT
    (void)loader_path; (void)icd_path;
    direct_icd = true;
    gipa = vk_icdGetInstanceProcAddr;
    icd_physical_lookup = vk_icdGetPhysicalDeviceProcAddr;
    std::puts("mode=offline-fixture (fake KMT executes copies on the CPU)");
#else
    HMODULE icd = LoadLibraryA(icd_path);
    REQUIRE(icd);
    const auto icd_entry = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void *>(GetProcAddress(icd, "vk_icdGetInstanceProcAddr")));
    REQUIRE(icd_entry);
    char module_path[MAX_PATH]{};
    // Static: the second instance, without the dependency, is created later.
    static VkDirectDriverLoadingInfoLUNARG driver{
        VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    static VkDirectDriverLoadingListLUNARG list{
        VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
    driver.pfnGetInstanceProcAddr =
        reinterpret_cast<PFN_vkGetInstanceProcAddrLUNARG>(icd_entry);
    list.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
    list.driverCount = 1;
    list.pDrivers = &driver;
    if (direct_icd) {
        const auto negotiate = reinterpret_cast<PFN_vkNegotiateLoaderICDInterfaceVersion>(
            reinterpret_cast<void *>(GetProcAddress(icd,
                "vk_icdNegotiateLoaderICDInterfaceVersion")));
        uint32_t version = 7; // The Windows ICD requires at least 6.
        REQUIRE(negotiate && negotiate(&version) == VK_SUCCESS);
        gipa = icd_entry;
        icd_physical_lookup = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
            reinterpret_cast<void *>(GetProcAddress(icd, "vk_icdGetPhysicalDeviceProcAddr")));
        REQUIRE(icd_physical_lookup);
        std::puts("mode=native icd-direct (no loader)");
    } else {
        HMODULE loader = LoadLibraryA(loader_path);
        REQUIRE(loader);
        gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
            reinterpret_cast<void *>(GetProcAddress(loader, "vkGetInstanceProcAddr")));
        REQUIRE(gipa);
        info.pNext = &list;
        extensions.push_back(VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME);
        GetModuleFileNameA(loader, module_path, MAX_PATH);
        std::printf("mode=native loader=%s\n", module_path);
    }
    GetModuleFileNameA(icd, module_path, MAX_PATH);
    std::printf("icd=%s\n", module_path);
    if (probe_running_under_wine())
        vulkan_probe::stop("native Vulkan on Wine", 2);
#endif
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    auto vkCreateInstance = reinterpret_cast<PFN_vkCreateInstance>(
        gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    REQUIRE(vkCreateInstance);
    REQUIRE(vkCreateInstance(&info, nullptr, &instance) == VK_SUCCESS);
    // The same instance without VK_KHR_get_physical_device_properties2.
    {
        static VkApplicationInfo kept_application;
        static std::vector<const char *> kept_extensions;
        kept_application = application;
        kept_extensions.assign(extensions.begin() + 1, extensions.end());
        without_info = info;
        without_info.pApplicationInfo = &kept_application;
        without_info.enabledExtensionCount = static_cast<uint32_t>(kept_extensions.size());
        without_info.ppEnabledExtensionNames = kept_extensions.data();
    }
#ifdef OSVGPU_TEST_FAKE_KMT
    static const osvgpu_vulkan_discovery_backend backend{nullptr, osvgpu_fake_kmt::adapter_at,
        osvgpu_fake_kmt::probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(instance, &backend);
#endif
    INSTANCE_FN(vkEnumeratePhysicalDevices);
    INSTANCE_FN(vkGetPhysicalDeviceProperties);
    INSTANCE_FN(vkGetPhysicalDeviceMemoryProperties);
    uint32_t count = 0;
    REQUIRE(vkEnumeratePhysicalDevices(instance, &count, nullptr) == VK_SUCCESS && count == 1);
    REQUIRE(vkEnumeratePhysicalDevices(instance, &count, &physical) == VK_SUCCESS);
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical, &properties);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    std::printf("device=%s vendor=%04x device_id=%04x api=%u.%u\n", properties.deviceName,
        properties.vendorID, properties.deviceID, VK_VERSION_MAJOR(properties.apiVersion),
        VK_VERSION_MINOR(properties.apiVersion));
    REQUIRE(properties.vendorID == 0x10de && properties.deviceID == 0x26b1);
    REQUIRE(VK_VERSION_MAJOR(properties.apiVersion) == 1 &&
        VK_VERSION_MINOR(properties.apiVersion) == 0);
}

static bool extension_listed(const char *name, uint32_t *version = nullptr)
{
    INSTANCE_FN(vkEnumerateDeviceExtensionProperties);
    uint32_t count = 0;
    REQUIRE(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr) ==
        VK_SUCCESS);
    std::vector<VkExtensionProperties> list(count);
    REQUIRE(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, list.data()) ==
        VK_SUCCESS);
    for (const auto &item : list)
        if (!std::strcmp(item.extensionName, name)) {
            if (version) *version = item.specVersion;
            return true;
        }
    return false;
}

static VkResult try_create_device(const std::vector<const char *> &extensions, VkDevice *out,
    const void *chain = nullptr)
{
    INSTANCE_FN(vkCreateDevice);
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.pNext = chain;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue_info;
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    return vkCreateDevice(physical, &info, nullptr, out);
}

static void destroy_current_device()
{
    DEVICE_FN(vkDestroyDevice);
    vkDestroyDevice(device, nullptr);
    device = VK_NULL_HANDLE;
}

static void open_device(const std::vector<const char *> &extensions,
    const void *chain = nullptr)
{
    REQUIRE(try_create_device(extensions, &device, chain) == VK_SUCCESS);
    if (!gdpa) {
        gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(instance, "vkGetDeviceProcAddr"));
        REQUIRE(gdpa);
    }
    DEVICE_FN(vkGetDeviceQueue);
    vkGetDeviceQueue(device, 0, 0, &queue);
    REQUIRE(queue);
}

static std::vector<const char *> base_extensions()
{
    std::vector<const char *> list{VK_KHR_MAINTENANCE1_EXTENSION_NAME,
        VK_KHR_BIND_MEMORY_2_EXTENSION_NAME};
    if (profile != profile_kind::released)
        list.insert(list.end(), {VK_KHR_COPY_COMMANDS_2_EXTENSION_NAME,
            VK_KHR_FORMAT_FEATURE_FLAGS_2_EXTENSION_NAME});
    return list;
}

static std::vector<const char *> host_extensions()
{
    std::vector<const char *> list = base_extensions();
    list.push_back(VK_EXT_HOST_IMAGE_COPY_EXTENSION_NAME);
    return list;
}

static void open_host_device()
{
    VkPhysicalDeviceHostImageCopyFeaturesEXT feature{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_FEATURES_EXT, nullptr, VK_TRUE};
    open_device(host_extensions(), &feature);
}

static const char *const host_names[] = {"vkCopyMemoryToImageEXT", "vkCopyImageToMemoryEXT",
    "vkCopyImageToImageEXT", "vkTransitionImageLayoutEXT", "vkGetImageSubresourceLayout2EXT"};

// ---- 1. profile -------------------------------------------------------------
static void test_profile()
{
    begin_section("profile");
    INSTANCE_FN(vkGetPhysicalDeviceQueueFamilyProperties);
    uint32_t count = 1;
    VkQueueFamilyProperties family{};
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, &family);
    REQUIRE(count == 1);
    std::printf("queue flags=0x%x\n", family.queueFlags);
    REQUIRE(family.queueFlags == (VkQueueFlags{VK_QUEUE_TRANSFER_BIT} |
        (has_graphics() ? VkQueueFlags{VK_QUEUE_GRAPHICS_BIT} : VkQueueFlags{0}) |
        (has_compute() ? VkQueueFlags{VK_QUEUE_COMPUTE_BIT} : VkQueueFlags{0})));
    const struct { const char *name; uint32_t version; } extensions[] = {
        {VK_KHR_COPY_COMMANDS_2_EXTENSION_NAME, VK_KHR_COPY_COMMANDS_2_SPEC_VERSION},
        {VK_KHR_FORMAT_FEATURE_FLAGS_2_EXTENSION_NAME,
            VK_KHR_FORMAT_FEATURE_FLAGS_2_SPEC_VERSION},
        {VK_EXT_HOST_IMAGE_COPY_EXTENSION_NAME, VK_EXT_HOST_IMAGE_COPY_SPEC_VERSION}};
    for (const auto &wanted : extensions) {
        uint32_t version = 0;
        const bool listed = extension_listed(wanted.name, &version);
        std::printf("%s listed=%d version=%u\n", wanted.name, listed, version);
        CHECK(listed == (profile != profile_kind::released));
        CHECK(!listed || version == wanted.version);
    }
    end_section("VK_EXT_host_image_copy and its dependencies are offered only with the copy fix");
}

static std::vector<const char *> dependent_device_extensions()
{
    return {VK_KHR_COPY_COMMANDS_2_EXTENSION_NAME,
        VK_KHR_FORMAT_FEATURE_FLAGS_2_EXTENSION_NAME, VK_EXT_HOST_IMAGE_COPY_EXTENSION_NAME};
}
static std::vector<const char *> dependent_commands()
{
    std::vector<const char *> names(std::begin(host_names), std::end(host_names));
    names.push_back("vkCmdCopyBuffer2KHR");
    return names;
}

// ---- the instance dependency --------------------------------------------------
// VK_EXT_host_image_copy and its two device dependencies depend on the instance
// extension
// VK_KHR_get_physical_device_properties2 on this 1.0 device. An instance that
// did not enable it must not see those device extensions: not in the count, not in
// a full or a short list, and, calling the driver directly, not through the
// instance lookup of its commands.
static std::vector<std::string> listed_extensions(VkInstance which, VkPhysicalDevice device_of)
{
    const auto enumerate = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
        gipa(which, "vkEnumerateDeviceExtensionProperties"));
    uint32_t count = 0;
    REQUIRE(enumerate(device_of, nullptr, &count, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> list(count);
    REQUIRE(enumerate(device_of, nullptr, &count, list.data()) == VK_SUCCESS);
    CHECK(count == list.size());
    std::vector<std::string> names;
    for (const auto &item : list) names.emplace_back(item.extensionName);
    // Every shorter capacity gives that many of the same entries.
    for (uint32_t capacity = 0; capacity < count; ++capacity) {
        std::vector<VkExtensionProperties> part(count);
        uint32_t written = capacity;
        const VkResult result = enumerate(device_of, nullptr, &written, part.data());
        CHECK(result == VK_INCOMPLETE && written == capacity);
        for (uint32_t i = 0; i < written && i < capacity; ++i)
            CHECK(names[i] == part[i].extensionName);
    }
    return names;
}

static void test_instance_dependency()
{
    begin_section("instance-dependency");
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(
        gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    VkInstance without = VK_NULL_HANDLE;
    REQUIRE(create(&without_info, nullptr, &without) == VK_SUCCESS);
#ifdef OSVGPU_TEST_FAKE_KMT
    static const osvgpu_vulkan_discovery_backend backend{nullptr, osvgpu_fake_kmt::adapter_at,
        osvgpu_fake_kmt::probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(without, &backend);
#endif
    const auto devices = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        gipa(without, "vkEnumeratePhysicalDevices"));
    uint32_t count = 1;
    VkPhysicalDevice other = VK_NULL_HANDLE;
    REQUIRE(devices(without, &count, &other) == VK_SUCCESS && count == 1);
    const std::vector<std::string> with_names = listed_extensions(instance, physical);
    const std::vector<std::string> without_names = listed_extensions(without, other);
    for (const char *dependent : dependent_device_extensions()) {
        const auto has = [dependent](const std::vector<std::string> &names) {
            for (const auto &name : names)
                if (name == dependent) return true;
            return false;
        };
        std::printf("%s: listed with the dependency=%d, without=%d\n", dependent,
            has(with_names), has(without_names));
        CHECK(has(with_names) == (profile != profile_kind::released));
        CHECK(!has(without_names));
    }
    // Nothing appears only without the dependency: what that instance sees is a
    // part of the full list, in the same order. Other extensions with the same
    // dependency may be hidden too.
    size_t at = 0;
    for (const auto &name : without_names) {
        while (at < with_names.size() && with_names[at] != name) ++at;
        CHECK(at < with_names.size());
        ++at;
    }
    // Extensions without an instance dependency stay offered.
    for (const char *independent : {VK_KHR_MAINTENANCE1_EXTENSION_NAME,
             VK_KHR_BIND_MEMORY_2_EXTENSION_NAME}) {
        bool offered = false;
        for (const auto &name : without_names) offered |= name == independent;
        CHECK(offered);
    }
    if (direct_icd) {
        // The loader answers instance lookups of device commands itself.
        for (const char *name : dependent_commands()) {
            const bool offered = gipa(instance, name) != nullptr;
            const bool leaked = gipa(without, name) != nullptr;
            if (offered != (profile != profile_kind::released) || leaked)
                std::printf("%s: instance lookup with=%d without=%d\n", name, offered,
                    leaked);
            CHECK(offered == (profile != profile_kind::released));
            CHECK(!leaked);
        }
    }
    const auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(
        gipa(without, "vkDestroyInstance"));
    destroy(without, nullptr);
    end_section("device extensions that depend on VK_KHR_get_physical_device_properties2 "
        "are offered only to instances that enabled it");
}

// ---- 2. gating --------------------------------------------------------------
static void expect_unresolved(const char *when)
{
    for (const char *name : host_names) {
        const bool resolved = gdpa(device, name) != nullptr;
        if (resolved) std::printf("%s: %s resolves\n", when, name);
        CHECK(!resolved);
    }
}

static void test_gating()
{
    begin_section("gating");
    open_device(base_extensions());
    expect_unresolved("without VK_EXT_host_image_copy");
    destroy_current_device();
    if (profile == profile_kind::released) {
        for (const char *name : {VK_EXT_HOST_IMAGE_COPY_EXTENSION_NAME,
                VK_KHR_FORMAT_FEATURE_FLAGS_2_EXTENSION_NAME}) {
            VkDevice refused = VK_NULL_HANDLE;
            std::vector<const char *> request = base_extensions();
            request.push_back(name);
            const VkResult result = try_create_device(request, &refused);
            std::printf("released: enabling %s -> %d\n", name, result);
            CHECK(result == VK_ERROR_EXTENSION_NOT_PRESENT && !refused);
            if (refused) { device = refused; destroy_current_device(); }
        }
        if (direct_icd)
            for (const char *name : host_names) CHECK(!gipa(instance, name));
        end_section("nothing of VK_EXT_host_image_copy is reachable on the released miniport");
        return;
    }
    // The extension without the feature enables the commands.
    open_device(host_extensions());
    for (const char *name : host_names) CHECK(gdpa(device, name) != nullptr);
    destroy_current_device();
    open_host_device();
    for (const char *name : host_names) {
        CHECK(gdpa(device, name) != nullptr);
        if (direct_icd) CHECK(gipa(instance, name) != nullptr);
    }
    // The Vulkan 1.4 and VK_KHR_maintenance5 spellings stay unresolved.
    for (const char *name : {"vkCopyMemoryToImage", "vkCopyImageToMemory", "vkCopyImageToImage",
            "vkTransitionImageLayout", "vkGetImageSubresourceLayout2",
            "vkGetImageSubresourceLayout2KHR"}) {
        const bool resolved = gdpa(device, name) != nullptr;
        if (resolved) std::printf("device lookup resolves %s\n", name);
        CHECK(!resolved);
        if (direct_icd) CHECK(!gipa(instance, name));
    }
    destroy_current_device();
    end_section("device and instance lookups follow the enabled extension");
}

// ---- 3. queries -------------------------------------------------------------
static VkImageCreateInfo image_info(VkImageType type, uint32_t width, uint32_t height,
    VkImageUsageFlags usage, VkImageLayout initial)
{
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = type;
    info.format = VK_FORMAT_R8_UNORM;
    info.extent = {width, height, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_LINEAR;
    info.usage = usage;
    info.initialLayout = initial;
    return info;
}

static constexpr VkImageUsageFlags transfer_usage =
    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
static constexpr VkImageUsageFlags host_usage = transfer_usage | VK_IMAGE_USAGE_HOST_TRANSFER_BIT_EXT;

static bool has_layout(const std::vector<VkImageLayout> &list, VkImageLayout layout)
{
    for (const VkImageLayout item : list) if (item == layout) return true;
    return false;
}

static void test_queries()
{
    begin_section("queries");
    INSTANCE_FN(vkGetPhysicalDeviceFeatures2KHR);
    INSTANCE_FN(vkGetPhysicalDeviceProperties2KHR);
    INSTANCE_FN(vkGetPhysicalDeviceFormatProperties2KHR);
    INSTANCE_FN(vkGetPhysicalDeviceImageFormatProperties2KHR);
    REQUIRE(vkGetPhysicalDeviceFeatures2KHR && vkGetPhysicalDeviceProperties2KHR &&
        vkGetPhysicalDeviceFormatProperties2KHR && vkGetPhysicalDeviceImageFormatProperties2KHR);

    VkPhysicalDeviceHostImageCopyFeaturesEXT feature{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_FEATURES_EXT, nullptr, VK_FALSE};
    VkPhysicalDeviceFeatures2KHR features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2_KHR,
        &feature, {}};
    vkGetPhysicalDeviceFeatures2KHR(physical, &features);
    CHECK(feature.hostImageCopy == VK_TRUE);

    VkPhysicalDeviceHostImageCopyPropertiesEXT host{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_PROPERTIES_EXT};
    VkPhysicalDeviceProperties2KHR properties{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2_KHR, &host, {}};
    vkGetPhysicalDeviceProperties2KHR(physical, &properties);
    const uint32_t source_count = host.copySrcLayoutCount, destination_count = host.copyDstLayoutCount;
    CHECK(source_count >= 1 && source_count <= 16 && destination_count >= 1 &&
        destination_count <= 16);
    std::vector<VkImageLayout> sources(source_count), destinations(destination_count);
    host.pCopySrcLayouts = sources.data();
    host.pCopyDstLayouts = destinations.data();
    vkGetPhysicalDeviceProperties2KHR(physical, &properties);
    CHECK(host.copySrcLayoutCount == source_count &&
        host.copyDstLayoutCount == destination_count);
    for (const VkImageLayout layout : {VK_IMAGE_LAYOUT_GENERAL,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL})
        CHECK(has_layout(sources, layout) && has_layout(destinations, layout));
    CHECK(!has_layout(destinations, VK_IMAGE_LAYOUT_UNDEFINED) &&
        !has_layout(destinations, VK_IMAGE_LAYOUT_PREINITIALIZED));
    // A smaller array receives that many entries.
    VkImageLayout one[2] = {VK_IMAGE_LAYOUT_MAX_ENUM, VK_IMAGE_LAYOUT_MAX_ENUM};
    host.copySrcLayoutCount = 1;
    host.pCopySrcLayouts = one;
    host.copyDstLayoutCount = 0;
    host.pCopyDstLayouts = nullptr;
    vkGetPhysicalDeviceProperties2KHR(physical, &properties);
    CHECK(host.copySrcLayoutCount == 1 && one[0] == sources[0] &&
        one[1] == VK_IMAGE_LAYOUT_MAX_ENUM && host.copyDstLayoutCount == destination_count);
    const bool identical_types = host.identicalMemoryTypeRequirements == VK_TRUE;
    std::printf("host copy layouts: source=%u destination=%u identicalMemoryTypes=%d\n",
        source_count, destination_count, identical_types);

    // VK_KHR_format_feature_flags2: the 64-bit flags carry the 32-bit ones.
    unsigned host_transfer_formats = 0;
    for (int value = 1; value <= static_cast<int>(VK_FORMAT_ASTC_12x12_SRGB_BLOCK); ++value) {
        VkFormatProperties3KHR wide{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3_KHR};
        wide.linearTilingFeatures = wide.optimalTilingFeatures = wide.bufferFeatures = ~0ull;
        VkFormatProperties2KHR narrow{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2_KHR, &wide, {}};
        vkGetPhysicalDeviceFormatProperties2KHR(physical, static_cast<VkFormat>(value), &narrow);
        const VkFormatFeatureFlags2KHR host_bit = VK_FORMAT_FEATURE_2_HOST_IMAGE_TRANSFER_BIT_EXT;
        const bool consistent =
            (wide.linearTilingFeatures & ~host_bit) ==
                narrow.formatProperties.linearTilingFeatures &&
            (wide.optimalTilingFeatures & ~host_bit) ==
                narrow.formatProperties.optimalTilingFeatures &&
            wide.bufferFeatures == narrow.formatProperties.bufferFeatures;
        if (!consistent) std::printf("format %d: 64-bit feature flags differ\n", value);
        CHECK(consistent);
        CHECK(!(wide.optimalTilingFeatures & host_bit));
        const bool linear_host = (wide.linearTilingFeatures & host_bit) != 0;
        if (linear_host) ++host_transfer_formats;
        CHECK(linear_host == (value == VK_FORMAT_R8_UNORM ||
            value == VK_FORMAT_R8G8B8A8_UNORM || value == VK_FORMAT_B8G8R8A8_UNORM));
    }
    CHECK(host_transfer_formats == 3);

    for (const VkImageType type : {VK_IMAGE_TYPE_1D, VK_IMAGE_TYPE_2D}) {
        VkPhysicalDeviceImageFormatInfo2KHR request{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2_KHR, nullptr,
            VK_FORMAT_R8_UNORM, type, VK_IMAGE_TILING_LINEAR, host_usage, 0};
        VkHostImageCopyDevicePerformanceQueryEXT performance{
            VK_STRUCTURE_TYPE_HOST_IMAGE_COPY_DEVICE_PERFORMANCE_QUERY_EXT};
        VkImageFormatProperties2KHR result{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2_KHR,
            &performance, {}};
        CHECK(vkGetPhysicalDeviceImageFormatProperties2KHR(physical, &request, &result) ==
            VK_SUCCESS);
        CHECK(result.imageFormatProperties.maxExtent.width >= 4096 &&
            result.imageFormatProperties.maxMipLevels == 1);
        CHECK(performance.optimalDeviceAccess == VK_TRUE &&
            performance.identicalMemoryLayout == VK_TRUE);
        INSTANCE_FN(vkGetPhysicalDeviceImageFormatProperties);
        VkImageFormatProperties plain{};
        CHECK(vkGetPhysicalDeviceImageFormatProperties(physical, VK_FORMAT_R8_UNORM, type,
            VK_IMAGE_TILING_LINEAR, VK_IMAGE_USAGE_HOST_TRANSFER_BIT_EXT, 0, &plain) ==
            VK_SUCCESS);
    }

    // The reported identicalMemoryTypeRequirements, against real images.
    open_host_device();
    DEVICE_FN(vkCreateImage); DEVICE_FN(vkDestroyImage); DEVICE_FN(vkGetImageMemoryRequirements);
    VkMemoryRequirements requirements[2]{};
    for (int i = 0; i < 2; ++i) {
        const VkImageCreateInfo info = image_info(VK_IMAGE_TYPE_2D, 300, 40,
            i ? host_usage : transfer_usage, VK_IMAGE_LAYOUT_UNDEFINED);
        VkImage image = VK_NULL_HANDLE;
        REQUIRE(vkCreateImage(device, &info, nullptr, &image) == VK_SUCCESS);
        vkGetImageMemoryRequirements(device, image, &requirements[i]);
        vkDestroyImage(device, image, nullptr);
    }
    CHECK(identical_types && requirements[0].memoryTypeBits == requirements[1].memoryTypeBits);
    destroy_current_device();
    end_section("host image copy feature, properties, format features and image format queries");
}

// ---- arena ------------------------------------------------------------------
struct Buffer { VkBuffer handle; size_t offset, size; };
struct Image {
    VkImage handle;
    size_t offset, reserved, pitch;
    uint32_t width, height;
    size_t at(uint32_t x, uint32_t y) const { return offset + y * pitch + x; }
};

// The layout each arena image was last put in, by a host transition that
// succeeded or by a recorded barrier.
static std::map<VkImage, VkImageLayout> image_layouts;
struct ImageMemory { VkImage handle; size_t offset, size; };

struct Arena {
    static constexpr size_t bytes = 8u << 20;
    static constexpr size_t gap = 4096;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint8_t *mapped = nullptr;
    std::vector<uint8_t> model, compared, written, read_before_write;
    size_t cursor = gap;
    std::vector<VkBuffer> buffers;
    std::vector<VkImage> images;
    std::vector<ImageMemory> image_memory;
    // 0 for the bytes of images that the host may not touch just now.
    std::vector<uint8_t> host_accessible() const
    {
        std::vector<uint8_t> result(bytes, 1);
        for (const ImageMemory &item : image_memory) {
            const VkImageLayout layout = image_layouts[item.handle];
            if (layout != VK_IMAGE_LAYOUT_GENERAL &&
                layout != VK_IMAGE_LAYOUT_PREINITIALIZED)
                std::memset(result.data() + item.offset, 0, item.size);
        }
        return result;
    }

    void create()
    {
        DEVICE_FN(vkAllocateMemory); DEVICE_FN(vkMapMemory);
        uint32_t type = UINT32_MAX;
        const VkMemoryPropertyFlags wanted =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for (uint32_t i = 0; i < memory_properties.memoryTypeCount; ++i)
            if ((memory_properties.memoryTypes[i].propertyFlags & wanted) == wanted) {
                type = i;
                break;
            }
        REQUIRE(type != UINT32_MAX);
        VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        info.allocationSize = bytes;
        info.memoryTypeIndex = type;
        REQUIRE(vkAllocateMemory(device, &info, nullptr, &memory) == VK_SUCCESS);
        void *pointer = nullptr;
        REQUIRE(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &pointer) == VK_SUCCESS);
        mapped = static_cast<uint8_t *>(pointer);
        model.resize(bytes);
        for (auto &byte : model) byte = next_byte();
        compared.assign(bytes, 1);
        written.assign(bytes, 0);
        read_before_write.assign(bytes, 0);
        std::memcpy(mapped, model.data(), bytes);
    }
    size_t take(const VkMemoryRequirements &requirements)
    {
        const size_t alignment = static_cast<size_t>(requirements.alignment);
        const size_t offset = (cursor + alignment - 1) / alignment * alignment;
        cursor = offset + static_cast<size_t>(requirements.size) + gap;
        REQUIRE(cursor <= bytes && (requirements.memoryTypeBits & 1u));
        return offset;
    }
    Buffer buffer(size_t size)
    {
        DEVICE_FN(vkCreateBuffer); DEVICE_FN(vkGetBufferMemoryRequirements);
        DEVICE_FN(vkBindBufferMemory);
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = size;
        info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        Buffer result{VK_NULL_HANDLE, 0, size};
        REQUIRE(vkCreateBuffer(device, &info, nullptr, &result.handle) == VK_SUCCESS);
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(device, result.handle, &requirements);
        result.offset = take(requirements);
        REQUIRE(vkBindBufferMemory(device, result.handle, memory, result.offset) == VK_SUCCESS);
        buffers.push_back(result.handle);
        return result;
    }
    // A linear R8 image whose initial memory is the arena's bytes.
    Image image(VkImageType type, uint32_t width, uint32_t height,
        VkImageUsageFlags usage = host_usage,
        VkImageLayout initial = VK_IMAGE_LAYOUT_PREINITIALIZED)
    {
        DEVICE_FN(vkCreateImage); DEVICE_FN(vkGetImageMemoryRequirements);
        DEVICE_FN(vkBindImageMemory); DEVICE_FN(vkGetImageSubresourceLayout);
        const VkImageCreateInfo info = image_info(type, width, height, usage, initial);
        Image result{VK_NULL_HANDLE, 0, 0, 0, width, height};
        REQUIRE(vkCreateImage(device, &info, nullptr, &result.handle) == VK_SUCCESS);
        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(device, result.handle, &requirements);
        const size_t binding = take(requirements);
        REQUIRE(vkBindImageMemory(device, result.handle, memory, binding) == VK_SUCCESS);
        const VkImageSubresource subresource{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
        VkSubresourceLayout layout{};
        vkGetImageSubresourceLayout(device, result.handle, &subresource, &layout);
        result.offset = binding + static_cast<size_t>(layout.offset);
        result.pitch = static_cast<size_t>(layout.rowPitch);
        result.reserved = static_cast<size_t>(requirements.size);
        REQUIRE(result.pitch >= width &&
            (height - 1) * result.pitch + width <= static_cast<size_t>(layout.size));
        // Only texel bytes of the image's memory are compared.
        std::memset(compared.data() + binding, 0, result.reserved);
        for (uint32_t y = 0; y < height; ++y)
            std::memset(compared.data() + result.at(0, y), 1, width);
        images.push_back(result.handle);
        image_memory.push_back({result.handle, binding, result.reserved});
        image_layouts[result.handle] = initial;
        return result;
    }
    // The next submission writes this byte.
    void expect(size_t offset, uint8_t value)
    {
        // A test that reads a byte and writes it later in the same submission
        // would have its source overwritten by seed().
        if (read_before_write[offset]) {
            std::printf("FATAL test error: byte %zu is read, then written\n", offset);
            std::exit(finish_probe(1));
        }
        model[offset] = value;
        written[offset] = 1;
    }
    void expect_copy(size_t source, size_t destination, size_t size)
    {
        for (size_t i = 0; i < size; ++i) {
            if (!written[source + i]) read_before_write[source + i] = 1;
            expect(destination + i, model[source + i]);
        }
    }
    // Make every byte about to be written differ from what must appear there.
    void seed()
    {
        const std::vector<uint8_t> accessible = host_accessible();
        for (size_t i = 0; i < bytes; ++i)
            if (written[i] && accessible[i]) mapped[i] = static_cast<uint8_t>(~model[i]);
    }
    bool matches(const char *label)
    {
        std::memset(written.data(), 0, bytes);
        std::memset(read_before_write.data(), 0, bytes);
        const std::vector<uint8_t> accessible = host_accessible();
        size_t differences = 0, first = 0;
        for (size_t i = 0; i < bytes; ++i)
            if (compared[i] && accessible[i] && mapped[i] != model[i]) {
                if (!differences++) first = i;
            }
        if (differences) {
            std::printf("%s: %zu bytes differ, first at %zu: got %02x expected %02x\n", label,
                differences, first, mapped[first], model[first]);
            // Resynchronise so that one failure does not cascade.
            for (size_t i = 0; i < bytes; ++i)
                if (compared[i] && accessible[i]) model[i] = mapped[i];
        }
        return !differences;
    }
    void destroy()
    {
        DEVICE_FN(vkDestroyBuffer); DEVICE_FN(vkDestroyImage); DEVICE_FN(vkFreeMemory);
        for (VkBuffer item : buffers) vkDestroyBuffer(device, item, nullptr);
        for (VkImage item : images) vkDestroyImage(device, item, nullptr);
        vkFreeMemory(device, memory, nullptr);
        buffers.clear(); images.clear(); image_memory.clear();
        image_layouts.clear();
    }
};

// ---- GPU work on the transfer queue -----------------------------------------
struct Commands {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer primary = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    // The layouts when recording began: what the host may touch before the
    // command buffer runs.
    std::map<VkImage, VkImageLayout> before;
    void create()
    {
        DEVICE_FN(vkCreateCommandPool); DEVICE_FN(vkAllocateCommandBuffers);
        DEVICE_FN(vkCreateFence);
        VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        REQUIRE(vkCreateCommandPool(device, &pool_info, nullptr, &pool) == VK_SUCCESS);
        VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        info.commandPool = pool;
        info.commandBufferCount = 1;
        REQUIRE(vkAllocateCommandBuffers(device, &info, &primary) == VK_SUCCESS);
        VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        REQUIRE(vkCreateFence(device, &fence_info, nullptr, &fence) == VK_SUCCESS);
    }
    void begin()
    {
        before = image_layouts;
        DEVICE_FN(vkBeginCommandBuffer); DEVICE_FN(vkResetCommandBuffer);
        REQUIRE(vkResetCommandBuffer(primary, 0) == VK_SUCCESS);
        VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        REQUIRE(vkBeginCommandBuffer(primary, &info) == VK_SUCCESS);
        // Host writes, including host image copies, made before submission are
        // visible to it. The memory barrier also orders earlier transfers.
        memory_barrier(VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
    }
    void memory_barrier(VkPipelineStageFlags from, VkAccessFlags available,
        VkPipelineStageFlags to, VkAccessFlags visible)
    {
        DEVICE_FN(vkCmdPipelineBarrier);
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = available;
        barrier.dstAccessMask = visible;
        vkCmdPipelineBarrier(primary, from, to, 0, 1, &barrier, 0, nullptr, 0, nullptr);
    }
    void image_barrier(const Image &image, VkImageLayout from, VkImageLayout to)
    {
        DEVICE_FN(vkCmdPipelineBarrier);
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.oldLayout = from;
        barrier.newLayout = to;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image.handle;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(primary, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        image_layouts[image.handle] = to;
    }
    // GPU copy of a whole image into a tightly packed buffer range.
    void read_image(Arena &arena, const Image &image, VkImageLayout layout, const Buffer &buffer,
        size_t buffer_offset = 0)
    {
        DEVICE_FN(vkCmdCopyImageToBuffer);
        VkBufferImageCopy region{};
        region.bufferOffset = buffer_offset;
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {image.width, image.height, 1};
        vkCmdCopyImageToBuffer(primary, image.handle, layout, buffer.handle, 1, &region);
        for (uint32_t y = 0; y < image.height; ++y)
            arena.expect_copy(image.at(0, y), buffer.offset + buffer_offset + y * image.width,
                image.width);
    }
    // GPU copy of a tightly packed buffer into a whole image.
    void write_image(Arena &arena, const Buffer &buffer, const Image &image, VkImageLayout layout)
    {
        DEVICE_FN(vkCmdCopyBufferToImage);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {image.width, image.height, 1};
        vkCmdCopyBufferToImage(primary, buffer.handle, image.handle, layout, 1, &region);
        for (uint32_t y = 0; y < image.height; ++y)
            arena.expect_copy(buffer.offset + y * image.width, image.at(0, y), image.width);
    }
    VkResult submit_recorded()
    {
        DEVICE_FN(vkQueueSubmit); DEVICE_FN(vkWaitForFences); DEVICE_FN(vkResetFences);
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.commandBufferCount = 1;
        info.pCommandBuffers = &primary;
        VkResult result = vkQueueSubmit(queue, 1, &info, fence);
        if (result == VK_SUCCESS)
            result = vkWaitForFences(device, 1, &fence, VK_TRUE, 30000000000ull);
        if (result == VK_SUCCESS) result = vkResetFences(device, 1, &fence);
        return result;
    }
    VkResult finish()
    {
        DEVICE_FN(vkEndCommandBuffer);
        memory_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT | VK_ACCESS_HOST_WRITE_BIT);
        return vkEndCommandBuffer(primary);
    }
    bool run(Arena &arena, const char *label)
    {
        if (finish() != VK_SUCCESS) { std::printf("%s: recording failed\n", label); return false; }
        const std::map<VkImage, VkImageLayout> after = image_layouts;
        image_layouts = before;
        arena.seed();
        image_layouts = after;
        const VkResult result = submit_recorded();
        if (result != VK_SUCCESS) {
            std::printf("%s: submit/wait result=%d\n", label, result);
            image_layouts = before;
            // Put back what seed() replaced, so that later checks stay meaningful.
            std::memcpy(arena.mapped, arena.model.data(), Arena::bytes);
            arena.matches(label);
            return false;
        }
        return arena.matches(label);
    }
    void destroy()
    {
        DEVICE_FN(vkDestroyCommandPool); DEVICE_FN(vkDestroyFence);
        vkDestroyFence(device, fence, nullptr);
        vkDestroyCommandPool(device, pool, nullptr);
    }
};

// A device with the extension enabled, its commands and the usual objects.
struct Session {
    PFN_vkCopyMemoryToImageEXT to_image;
    PFN_vkCopyImageToMemoryEXT to_memory;
    PFN_vkCopyImageToImageEXT between;
    PFN_vkTransitionImageLayoutEXT transition;
    PFN_vkGetImageSubresourceLayout2EXT layout2;
    Arena arena;
    Commands commands;
    void open()
    {
        open_host_device();
        to_image = reinterpret_cast<PFN_vkCopyMemoryToImageEXT>(
            gdpa(device, "vkCopyMemoryToImageEXT"));
        to_memory = reinterpret_cast<PFN_vkCopyImageToMemoryEXT>(
            gdpa(device, "vkCopyImageToMemoryEXT"));
        between = reinterpret_cast<PFN_vkCopyImageToImageEXT>(
            gdpa(device, "vkCopyImageToImageEXT"));
        transition = reinterpret_cast<PFN_vkTransitionImageLayoutEXT>(
            gdpa(device, "vkTransitionImageLayoutEXT"));
        layout2 = reinterpret_cast<PFN_vkGetImageSubresourceLayout2EXT>(
            gdpa(device, "vkGetImageSubresourceLayout2EXT"));
        REQUIRE(to_image && to_memory && between && transition && layout2);
        arena.create();
        commands.create();
    }
    void close()
    {
        commands.destroy();
        arena.destroy();
        destroy_current_device();
    }
    VkResult move(std::initializer_list<VkHostImageLayoutTransitionInfoEXT> list)
    {
        const VkResult result =
            transition(device, static_cast<uint32_t>(list.size()), list.begin());
        if (result == VK_SUCCESS)
            for (const auto &item : list) image_layouts[item.image] = item.newLayout;
        return result;
    }
};

static VkHostImageLayoutTransitionInfoEXT change(const Image &image, VkImageLayout from,
    VkImageLayout to)
{
    return {VK_STRUCTURE_TYPE_HOST_IMAGE_LAYOUT_TRANSITION_INFO_EXT, nullptr, image.handle,
        from, to, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
}

static const VkImageSubresourceLayers whole_layers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};

static std::vector<uint8_t> random_bytes(size_t size)
{
    std::vector<uint8_t> result(size);
    for (auto &byte : result) byte = next_byte();
    return result;
}

static VkMemoryToImageCopyEXT upload_region(const void *host, uint32_t row_length,
    uint32_t image_height, int32_t x, int32_t y, uint32_t width, uint32_t height)
{
    return {VK_STRUCTURE_TYPE_MEMORY_TO_IMAGE_COPY_EXT, nullptr, host, row_length, image_height,
        whole_layers, {x, y, 0}, {width, height, 1}};
}

static VkImageToMemoryCopyEXT download_region(void *host, uint32_t row_length,
    uint32_t image_height, int32_t x, int32_t y, uint32_t width, uint32_t height)
{
    return {VK_STRUCTURE_TYPE_IMAGE_TO_MEMORY_COPY_EXT, nullptr, host, row_length, image_height,
        whole_layers, {x, y, 0}, {width, height, 1}};
}

static VkImageCopy2KHR between_region(int32_t sx, int32_t sy, int32_t dx, int32_t dy,
    uint32_t width, uint32_t height)
{
    return {VK_STRUCTURE_TYPE_IMAGE_COPY_2_KHR, nullptr, whole_layers, {sx, sy, 0},
        whole_layers, {dx, dy, 0}, {width, height, 1}};
}

// The model of a host copy into an image: no submission, effective on return.
static void model_upload(Arena &arena, const Image &image, const VkMemoryToImageCopyEXT &region)
{
    const size_t pitch = region.memoryRowLength ? region.memoryRowLength : region.imageExtent.width;
    for (uint32_t y = 0; y < region.imageExtent.height; ++y)
        std::memcpy(&arena.model[image.at(region.imageOffset.x, region.imageOffset.y + y)],
            static_cast<const uint8_t *>(region.pHostPointer) + y * pitch,
            region.imageExtent.width);
}

static VkResult upload(Session &session, const Image &image, VkImageLayout layout,
    const std::vector<VkMemoryToImageCopyEXT> &regions, VkHostImageCopyFlagsEXT flags = 0)
{
    const VkCopyMemoryToImageInfoEXT info{VK_STRUCTURE_TYPE_COPY_MEMORY_TO_IMAGE_INFO_EXT,
        nullptr, flags, image.handle, layout, static_cast<uint32_t>(regions.size()),
        regions.data()};
    return session.to_image(device, &info);
}

static VkResult download(Session &session, const Image &image, VkImageLayout layout,
    const std::vector<VkImageToMemoryCopyEXT> &regions, VkHostImageCopyFlagsEXT flags = 0)
{
    const VkCopyImageToMemoryInfoEXT info{VK_STRUCTURE_TYPE_COPY_IMAGE_TO_MEMORY_INFO_EXT,
        nullptr, flags, image.handle, layout, static_cast<uint32_t>(regions.size()),
        regions.data()};
    return session.to_memory(device, &info);
}

static VkResult copy_between(Session &session, const Image &source, VkImageLayout source_layout,
    const Image &destination, VkImageLayout destination_layout,
    const std::vector<VkImageCopy2KHR> &regions, VkHostImageCopyFlagsEXT flags = 0)
{
    const VkCopyImageToImageInfoEXT info{VK_STRUCTURE_TYPE_COPY_IMAGE_TO_IMAGE_INFO_EXT,
        nullptr, flags, source.handle, source_layout, destination.handle, destination_layout,
        static_cast<uint32_t>(regions.size()), regions.data()};
    return session.between(device, &info);
}

// ---- 4. vkGetImageSubresourceLayout2EXT -------------------------------------
static void test_subresource_layout2()
{
    begin_section("subresource-layout2");
    Session session; session.open();
    DEVICE_FN(vkCreateImage); DEVICE_FN(vkDestroyImage); DEVICE_FN(vkGetImageSubresourceLayout);
    const struct { VkImageType type; uint32_t width, height; VkImageUsageFlags usage; } cases[] = {
        {VK_IMAGE_TYPE_2D, 1, 1, host_usage}, {VK_IMAGE_TYPE_2D, 67, 9, host_usage},
        {VK_IMAGE_TYPE_2D, 4096, 3, host_usage}, {VK_IMAGE_TYPE_1D, 513, 1, host_usage},
        {VK_IMAGE_TYPE_2D, 67, 9, transfer_usage}};
    const VkImageSubresource2EXT subresource{VK_STRUCTURE_TYPE_IMAGE_SUBRESOURCE_2_EXT,
        nullptr, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0}};
    for (const auto &item : cases) {
        // Unbound: the query does not need memory.
        const VkImageCreateInfo info = image_info(item.type, item.width, item.height,
            item.usage, VK_IMAGE_LAYOUT_UNDEFINED);
        VkImage image = VK_NULL_HANDLE;
        REQUIRE(vkCreateImage(device, &info, nullptr, &image) == VK_SUCCESS);
        VkSubresourceHostMemcpySizeEXT memcpy_size{
            VK_STRUCTURE_TYPE_SUBRESOURCE_HOST_MEMCPY_SIZE_EXT, nullptr, ~0ull};
        VkSubresourceLayout2EXT result{VK_STRUCTURE_TYPE_SUBRESOURCE_LAYOUT_2_EXT,
            &memcpy_size, {~0ull, ~0ull, ~0ull, ~0ull, ~0ull}};
        session.layout2(device, image, &subresource, &result);
        VkSubresourceLayout first{};
        vkGetImageSubresourceLayout(device, image, &subresource.imageSubresource, &first);
        const VkSubresourceLayout &layout = result.subresourceLayout;
        std::printf("%ux%u: offset=%llu rowPitch=%llu size=%llu memcpySize=%llu\n",
            item.width, item.height, static_cast<unsigned long long>(layout.offset),
            static_cast<unsigned long long>(layout.rowPitch),
            static_cast<unsigned long long>(layout.size),
            static_cast<unsigned long long>(memcpy_size.size));
        CHECK(result.sType == VK_STRUCTURE_TYPE_SUBRESOURCE_LAYOUT_2_EXT &&
            result.pNext == &memcpy_size);
        CHECK(layout.offset == first.offset && layout.rowPitch == first.rowPitch &&
            layout.size == first.size && layout.arrayPitch == first.arrayPitch &&
            layout.depthPitch == first.depthPitch);
        CHECK(layout.rowPitch >= item.width &&
            layout.size >= (item.height - 1) * layout.rowPitch + item.width);
        // The whole subresource in the image's own layout.
        CHECK(memcpy_size.size == layout.size);
        // Without the optional output structure.
        VkSubresourceLayout2EXT alone{VK_STRUCTURE_TYPE_SUBRESOURCE_LAYOUT_2_EXT};
        session.layout2(device, image, &subresource, &alone);
        CHECK(alone.subresourceLayout.rowPitch == layout.rowPitch &&
            alone.subresourceLayout.size == layout.size);
        vkDestroyImage(device, image, nullptr);
    }
    // The reported layout is where host-copied texels land in mapped memory.
    const Image image = session.arena.image(VK_IMAGE_TYPE_2D, 67, 9);
    CHECK(session.move({change(image, VK_IMAGE_LAYOUT_PREINITIALIZED, VK_IMAGE_LAYOUT_GENERAL)}) ==
        VK_SUCCESS);
    VkSubresourceLayout2EXT bound{VK_STRUCTURE_TYPE_SUBRESOURCE_LAYOUT_2_EXT};
    session.layout2(device, image.handle, &subresource, &bound);
    const uint8_t texel = 0x5e;
    CHECK(upload(session, image, VK_IMAGE_LAYOUT_GENERAL,
        {upload_region(&texel, 0, 0, 5, 7, 1, 1)}) == VK_SUCCESS);
    const size_t binding = image.offset - static_cast<size_t>(bound.subresourceLayout.offset);
    const size_t address = binding + static_cast<size_t>(bound.subresourceLayout.offset +
        7 * bound.subresourceLayout.rowPitch + 5);
    session.arena.model[address] = texel;
    CHECK(session.arena.mapped[address] == texel);
    CHECK(session.arena.matches("one texel"));
    session.close();
    end_section("vkGetImageSubresourceLayout2EXT");
}

// ---- 5. vkTransitionImageLayoutEXT ------------------------------------------
// Queue submission checks each image's tracked layout against the layouts in the
// command buffer. None of these command buffers has an image barrier for a
// change that the host made, so each submission depends on that transition.
static void test_transition()
{
    begin_section("transition");
    Session session; session.open();
    Arena &arena = session.arena;
    Commands &commands = session.commands;
    // "a" takes the transitions from UNDEFINED; it is written in full after each.
    const Image a = arena.image(VK_IMAGE_TYPE_2D, 131, 17, host_usage,
        VK_IMAGE_LAYOUT_UNDEFINED);
    // Written through the mapping before PREINITIALIZED is left.
    const Image keeps = arena.image(VK_IMAGE_TYPE_2D, 97, 5, host_usage,
        VK_IMAGE_LAYOUT_PREINITIALIZED);
    const Buffer source = arena.buffer(131 * 17), destination = arena.buffer(131 * 17);
    const Buffer kept = arena.buffer(97 * 5);

    CHECK(session.move({change(a, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL),
        change(keeps, VK_IMAGE_LAYOUT_PREINITIALIZED, VK_IMAGE_LAYOUT_GENERAL)}) == VK_SUCCESS);
    commands.begin();
    commands.write_image(arena, source, a, VK_IMAGE_LAYOUT_GENERAL);
    commands.read_image(arena, keeps, VK_IMAGE_LAYOUT_GENERAL, kept);
    CHECK(commands.run(arena, "undefined and preinitialized to general"));

    CHECK(session.move({change(a, VK_IMAGE_LAYOUT_GENERAL,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)}) == VK_SUCCESS);
    commands.begin();
    commands.read_image(arena, a, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, destination);
    CHECK(commands.run(arena, "general to transfer source"));

    // The VK_REMAINING_* forms of the one subresource.
    VkHostImageLayoutTransitionInfoEXT remaining = change(a,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    remaining.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0,
        VK_REMAINING_ARRAY_LAYERS};
    CHECK(session.move({remaining}) == VK_SUCCESS);
    for (size_t i = 0; i < source.size; ++i)
        arena.mapped[source.offset + i] = arena.model[source.offset + i] = next_byte();
    commands.begin();
    commands.write_image(arena, source, a, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    CHECK(commands.run(arena, "to transfer destination"));

    // A layout left by a GPU barrier is where the next host transition starts.
    commands.begin();
    commands.image_barrier(a, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    CHECK(commands.run(arena, "GPU barrier"));
    CHECK(session.move({change(a, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_IMAGE_LAYOUT_GENERAL)}) == VK_SUCCESS);
    commands.begin();
    commands.read_image(arena, a, VK_IMAGE_LAYOUT_GENERAL, destination);
    CHECK(commands.run(arena, "host transition after a GPU barrier"));

    // oldLayout UNDEFINED is accepted whatever the current layout is.
    CHECK(session.move({change(a, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)}) == VK_SUCCESS);
    commands.begin();
    commands.image_barrier(a, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    commands.write_image(arena, source, a, VK_IMAGE_LAYOUT_GENERAL);
    CHECK(commands.run(arena, "undefined again, then a GPU barrier from the new layout"));
    session.close();
    end_section("vkTransitionImageLayoutEXT");
}

// ---- 6. vkCopyMemoryToImageEXT ----------------------------------------------
static void test_memory_to_image()
{
    begin_section("memory-to-image");
    Session session; session.open();
    Arena &arena = session.arena;
    Commands &commands = session.commands;
    const Image a = arena.image(VK_IMAGE_TYPE_2D, 307, 41);
    const Image line = arena.image(VK_IMAGE_TYPE_1D, 1000, 1);
    const Buffer back = arena.buffer(307 * 41), line_back = arena.buffer(1000);
    CHECK(session.move({change(a, VK_IMAGE_LAYOUT_PREINITIALIZED, VK_IMAGE_LAYOUT_GENERAL),
        change(line, VK_IMAGE_LAYOUT_PREINITIALIZED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)}) ==
        VK_SUCCESS);

    const auto verify = [&](VkResult result, const std::vector<VkMemoryToImageCopyEXT> &regions,
        const Image &image, const char *label) {
        if (result != VK_SUCCESS) std::printf("%s: result=%d\n", label, result);
        CHECK(result == VK_SUCCESS);
        for (const auto &region : regions) model_upload(arena, image, region);
        CHECK(arena.matches(label));
    };
    // The whole subresource, tightly packed, from an odd host address.
    std::vector<uint8_t> host = random_bytes(307 * 41 + 1);
    std::vector<VkMemoryToImageCopyEXT> regions{upload_region(host.data() + 1, 0, 0, 0, 0,
        307, 41)};
    verify(upload(session, a, VK_IMAGE_LAYOUT_GENERAL, regions), regions, a, "whole image");
    // Offsets, a longer row and image height, and several regions in one call.
    std::vector<uint8_t> rows = random_bytes(400 * 64);
    regions = {upload_region(rows.data() + 3, 351, 45, 5, 2, 299, 11),
        upload_region(rows.data() + 9000, 17, 0, 290, 20, 17, 21),
        upload_region(rows.data() + 15000, 0, 9, 0, 40, 1, 1),
        upload_region(rows.data() + 16000, 128, 0, 64, 14, 128, 5)};
    verify(upload(session, a, VK_IMAGE_LAYOUT_GENERAL, regions), regions, a, "four regions");
    std::vector<uint8_t> line_bytes = random_bytes(1200);
    regions = {upload_region(line_bytes.data(), 0, 0, 3, 0, 990, 1)};
    verify(upload(session, line, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, regions), regions, line,
        "1D image in TRANSFER_DST_OPTIMAL");

    // The GPU reads what the host wrote.
    commands.begin();
    commands.read_image(arena, a, VK_IMAGE_LAYOUT_GENERAL, back);
    commands.image_barrier(line, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    commands.read_image(arena, line, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, line_back);
    CHECK(commands.run(arena, "GPU readback of host copies"));

    // MEMCPY takes the image's own layout, whose size the layout query gives.
    // The data comes from the image itself: take it, overwrite the image, and
    // put it back.
    const VkImageSubresource2EXT subresource{VK_STRUCTURE_TYPE_IMAGE_SUBRESOURCE_2_EXT,
        nullptr, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0}};
    VkSubresourceHostMemcpySizeEXT memcpy_size{
        VK_STRUCTURE_TYPE_SUBRESOURCE_HOST_MEMCPY_SIZE_EXT};
    VkSubresourceLayout2EXT layout{VK_STRUCTURE_TYPE_SUBRESOURCE_LAYOUT_2_EXT, &memcpy_size, {}};
    session.layout2(device, a.handle, &subresource, &layout);
    REQUIRE(memcpy_size.size >= 307 * 41 && memcpy_size.size <= a.reserved);
    std::vector<uint8_t> raw(static_cast<size_t>(memcpy_size.size), 0xc7);
    CHECK(download(session, a, VK_IMAGE_LAYOUT_GENERAL,
        {download_region(raw.data(), 0, 0, 0, 0, 307, 41)},
        VK_HOST_IMAGE_COPY_MEMCPY_BIT_EXT) == VK_SUCCESS);
    std::vector<uint8_t> saved_texels(307 * 41);
    for (uint32_t y = 0; y < 41; ++y)
        std::memcpy(&saved_texels[y * 307], &arena.model[a.at(0, y)], 307);
    std::vector<uint8_t> other_texels = random_bytes(307 * 41);
    regions = {upload_region(other_texels.data(), 0, 0, 0, 0, 307, 41)};
    verify(upload(session, a, VK_IMAGE_LAYOUT_GENERAL, regions), regions, a,
        "overwrite before the memcpy upload");
    CHECK(upload(session, a, VK_IMAGE_LAYOUT_GENERAL,
        {upload_region(raw.data(), 0, 0, 0, 0, 307, 41)},
        VK_HOST_IMAGE_COPY_MEMCPY_BIT_EXT) == VK_SUCCESS);
    model_upload(arena, a, upload_region(saved_texels.data(), 0, 0, 0, 0, 307, 41));
    CHECK(arena.matches("memcpy upload restores the texels"));
    std::vector<uint8_t> raw_back(raw.size(), 0x39);
    CHECK(download(session, a, VK_IMAGE_LAYOUT_GENERAL,
        {download_region(raw_back.data(), 0, 0, 0, 0, 307, 41)},
        VK_HOST_IMAGE_COPY_MEMCPY_BIT_EXT) == VK_SUCCESS);
    CHECK(raw_back == raw);
    session.close();
    end_section("vkCopyMemoryToImageEXT");
}

// ---- 7. vkCopyImageToMemoryEXT ----------------------------------------------
// Applies the model of a host download to a copy of the host destination.
static void model_download(const Arena &arena, const Image &image,
    const VkImageToMemoryCopyEXT &region, const uint8_t *host_base,
    std::vector<uint8_t> &expected)
{
    const size_t pitch = region.memoryRowLength ? region.memoryRowLength : region.imageExtent.width;
    const size_t start = static_cast<const uint8_t *>(region.pHostPointer) - host_base;
    for (uint32_t y = 0; y < region.imageExtent.height; ++y)
        std::memcpy(&expected[start + y * pitch],
            &arena.model[image.at(region.imageOffset.x, region.imageOffset.y + y)],
            region.imageExtent.width);
}

static void test_image_to_memory()
{
    begin_section("image-to-memory");
    Session session; session.open();
    Arena &arena = session.arena;
    Commands &commands = session.commands;
    const Image a = arena.image(VK_IMAGE_TYPE_2D, 283, 37);
    const Image line = arena.image(VK_IMAGE_TYPE_1D, 777, 1);
    const Buffer source = arena.buffer(283 * 37), line_source = arena.buffer(777);
    CHECK(session.move({change(a, VK_IMAGE_LAYOUT_PREINITIALIZED, VK_IMAGE_LAYOUT_GENERAL),
        change(line, VK_IMAGE_LAYOUT_PREINITIALIZED, VK_IMAGE_LAYOUT_GENERAL)}) == VK_SUCCESS);
    // The GPU writes, the host reads.
    commands.begin();
    commands.write_image(arena, source, a, VK_IMAGE_LAYOUT_GENERAL);
    commands.write_image(arena, line_source, line, VK_IMAGE_LAYOUT_GENERAL);
    commands.image_barrier(a, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    CHECK(commands.run(arena, "GPU writes"));

    const auto check_download = [&](const Image &image, VkImageLayout layout,
        std::vector<uint8_t> &host, const std::vector<VkImageToMemoryCopyEXT> &regions,
        const char *label) {
        std::vector<uint8_t> expected = host;
        for (const auto &region : regions)
            model_download(arena, image, region, host.data(), expected);
        const VkResult result = download(session, image, layout, regions);
        if (result != VK_SUCCESS) std::printf("%s: result=%d\n", label, result);
        CHECK(result == VK_SUCCESS);
        if (host != expected) std::printf("%s: host bytes differ\n", label);
        CHECK(host == expected);
        CHECK(arena.matches(label));
    };
    std::vector<uint8_t> host(283 * 37 + 64, 0xc7);
    check_download(a, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, host,
        {download_region(host.data() + 1, 0, 0, 0, 0, 283, 37)}, "whole image");
    std::vector<uint8_t> rows(400 * 80, 0x3d);
    check_download(a, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rows,
        {download_region(rows.data() + 5, 321, 40, 7, 3, 270, 12),
            download_region(rows.data() + 9000, 19, 0, 264, 16, 19, 21),
            download_region(rows.data() + 15000, 0, 4, 282, 36, 1, 1),
            download_region(rows.data() + 16000, 200, 0, 1, 30, 129, 4)}, "four regions");
    std::vector<uint8_t> line_host(1000, 0x6b);
    check_download(line, VK_IMAGE_LAYOUT_GENERAL, line_host,
        {download_region(line_host.data() + 9, 0, 0, 11, 0, 700, 1)}, "1D image");
    session.close();
    end_section("vkCopyImageToMemoryEXT");
}

// ---- 8. vkCopyImageToImageEXT -----------------------------------------------
static void model_between(Arena &arena, const Image &source, const Image &destination,
    const VkImageCopy2KHR &region)
{
    for (uint32_t y = 0; y < region.extent.height; ++y)
        std::memcpy(&arena.model[destination.at(region.dstOffset.x, region.dstOffset.y + y)],
            &arena.model[source.at(region.srcOffset.x, region.srcOffset.y + y)],
            region.extent.width);
}

static void test_image_to_image()
{
    begin_section("image-to-image");
    Session session; session.open();
    Arena &arena = session.arena;
    Commands &commands = session.commands;
    const Image a = arena.image(VK_IMAGE_TYPE_2D, 211, 29);
    const Image b = arena.image(VK_IMAGE_TYPE_2D, 211, 29);
    const Buffer source = arena.buffer(211 * 29), back = arena.buffer(211 * 29);
    CHECK(session.move({change(a, VK_IMAGE_LAYOUT_PREINITIALIZED, VK_IMAGE_LAYOUT_GENERAL),
        change(b, VK_IMAGE_LAYOUT_PREINITIALIZED, VK_IMAGE_LAYOUT_GENERAL)}) == VK_SUCCESS);
    commands.begin();
    commands.write_image(arena, source, a, VK_IMAGE_LAYOUT_GENERAL);
    CHECK(commands.run(arena, "GPU writes the source"));

    const auto check_between = [&](const Image &from, VkImageLayout from_layout, const Image &to,
        VkImageLayout to_layout, const std::vector<VkImageCopy2KHR> &regions, const char *label) {
        const VkResult result = copy_between(session, from, from_layout, to, to_layout, regions);
        if (result != VK_SUCCESS) std::printf("%s: result=%d\n", label, result);
        CHECK(result == VK_SUCCESS);
        for (const auto &region : regions) model_between(arena, from, to, region);
        CHECK(arena.matches(label));
    };
    check_between(a, VK_IMAGE_LAYOUT_GENERAL, b, VK_IMAGE_LAYOUT_GENERAL,
        {between_region(0, 0, 0, 0, 211, 29)}, "whole image");
    check_between(b, VK_IMAGE_LAYOUT_GENERAL, a, VK_IMAGE_LAYOUT_GENERAL,
        {between_region(3, 1, 100, 15, 101, 9), between_region(200, 20, 0, 0, 11, 9),
            between_region(17, 28, 18, 10, 1, 1)}, "three regions with offsets");
    // Disjoint regions of one image.
    check_between(a, VK_IMAGE_LAYOUT_GENERAL, a, VK_IMAGE_LAYOUT_GENERAL,
        {between_region(5, 0, 5, 14, 190, 13)}, "within one image");
    CHECK(session.move({change(a, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL),
        change(b, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)}) ==
        VK_SUCCESS);
    check_between(a, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, {between_region(40, 4, 41, 5, 120, 20)},
        "transfer layouts");
    commands.begin();
    commands.image_barrier(b, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    commands.read_image(arena, b, VK_IMAGE_LAYOUT_GENERAL, back);
    CHECK(commands.run(arena, "GPU reads the destination"));

    // MEMCPY between identically created images.
    CHECK(session.move({change(b, VK_IMAGE_LAYOUT_GENERAL,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)}) == VK_SUCCESS);
    CHECK(copy_between(session, a, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, {between_region(0, 0, 0, 0, 211, 29)},
        VK_HOST_IMAGE_COPY_MEMCPY_BIT_EXT) == VK_SUCCESS);
    model_between(arena, a, b, between_region(0, 0, 0, 0, 211, 29));
    // Both images are read through the mapping once they are GENERAL again.
    CHECK(session.move({change(a, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL),
        change(b, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL)}) ==
        VK_SUCCESS);
    CHECK(arena.matches("memcpy between images"));
    session.close();
    end_section("vkCopyImageToImageEXT");
}

// ---- 9. host copies while another thread submits ----------------------------
struct Submitter {
    Commands *commands;
    std::atomic<unsigned> submissions{0};
    std::atomic<bool> stop{false};
    std::atomic<int> result{VK_SUCCESS};
};

static DWORD WINAPI submit_repeatedly(void *user)
{
    auto &state = *static_cast<Submitter *>(user);
    while (!state.stop.load()) {
        const VkResult result = state.commands->submit_recorded();
        if (result != VK_SUCCESS) { state.result.store(result); break; }
        state.submissions.fetch_add(1);
    }
    return 0;
}

static void test_concurrent_with_queue()
{
    begin_section("while-another-thread-submits");
    Session session; session.open();
    Arena &arena = session.arena;
    const Image a = arena.image(VK_IMAGE_TYPE_2D, 256, 64);
    const Buffer source = arena.buffer(262144), destination = arena.buffer(262144);
    DEVICE_FN(vkCmdCopyBuffer);
    CHECK(session.move({change(a, VK_IMAGE_LAYOUT_PREINITIALIZED, VK_IMAGE_LAYOUT_GENERAL)}) ==
        VK_SUCCESS);
    session.commands.begin();
    const VkBufferCopy copy{0, 0, 262144};
    vkCmdCopyBuffer(session.commands.primary, source.handle, destination.handle, 1, &copy);
    REQUIRE(session.commands.finish() == VK_SUCCESS);
    Submitter submitter;
    submitter.commands = &session.commands;
    HANDLE thread = CreateThread(nullptr, 0, submit_repeatedly, &submitter, 0, nullptr);
    REQUIRE(thread);
    std::vector<uint8_t> host = random_bytes(256 * 64), back(256 * 64);
    unsigned failed = 0, round_trips = 0;
    // Wait for the first submission, then keep going until 20 more have completed.
    while (!submitter.submissions.load() && submitter.result.load() == VK_SUCCESS) Sleep(1);
    const unsigned submitted_before = submitter.submissions.load();
    const ULONGLONG deadline = GetTickCount64() + 60000;
    for (unsigned i = 0; (i < 400 || submitter.submissions.load() < submitted_before + 20) &&
            submitter.result.load() == VK_SUCCESS && GetTickCount64() < deadline; ++i) {
        ++round_trips;
        host[i % host.size()] ^= 0xff;
        if (upload(session, a, VK_IMAGE_LAYOUT_GENERAL,
                {upload_region(host.data(), 0, 0, 0, 0, 256, 64)}) != VK_SUCCESS ||
            download(session, a, VK_IMAGE_LAYOUT_GENERAL,
                {download_region(back.data(), 0, 0, 0, 0, 256, 64)}) != VK_SUCCESS ||
            back != host ||
            session.move({change(a, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL)}) !=
                VK_SUCCESS) ++failed;
    }
    const unsigned submitted_during = submitter.submissions.load() - submitted_before;
    submitter.stop.store(true);
    REQUIRE(WaitForSingleObject(thread, 120000) == WAIT_OBJECT_0);
    CloseHandle(thread);
    std::printf("host round trips=%u failed=%u submissions completed meanwhile=%u submit result=%d\n",
        round_trips, failed, submitted_during, submitter.result.load());
    CHECK(failed == 0 && round_trips >= 400);
    CHECK(submitter.result.load() == VK_SUCCESS && submitted_during >= 20);
    model_upload(arena, a, upload_region(host.data(), 0, 0, 0, 0, 256, 64));
    std::memcpy(&arena.model[destination.offset], &arena.model[source.offset], 262144);
    CHECK(arena.matches("after concurrent work"));
    session.close();
    end_section("host copies and transitions of an unrelated image succeed during submissions");
}

// ---- pNext chains ------------------------------------------------------------
// A layer may chain structures the driver does not know to any of these; the
// driver has to skip them on every info structure, region and transition, and
// has to leave them alone on the output chain.
struct foreign_node { VkStructureType sType; const void *pNext; uint32_t payload[8]; };
// Structure types that no Vulkan version or extension defines.
static foreign_node foreign(uint32_t number, const void *next)
{
    return {static_cast<VkStructureType>(0x7fff0100u + number), next,
        {number, number, number, number, number, number, number, number}};
}

static void model_download(const Arena &arena, const Image &image,
    const VkImageToMemoryCopyEXT &region, const uint8_t *host_base,
    std::vector<uint8_t> &expected);
static void model_between(Arena &arena, const Image &source, const Image &destination,
    const VkImageCopy2KHR &region);

enum class chain_place { info_only, later_regions, every_level };

static void test_chains()
{
    begin_section("chains");
    Session session; session.open();
    Arena &arena = session.arena;
    Commands &commands = session.commands;
    const Image a = arena.image(VK_IMAGE_TYPE_2D, 139, 13);
    const Image b = arena.image(VK_IMAGE_TYPE_2D, 139, 13);
    const Buffer back = arena.buffer(139 * 13);
    // Two foreign structures around a real one that does not belong here.
    const foreign_node last = foreign(1, nullptr);
    const VkMemoryBarrier inapplicable{VK_STRUCTURE_TYPE_MEMORY_BARRIER, &last, 0, 0};
    const foreign_node first = foreign(2, &inapplicable);
    const foreign_node alone = foreign(3, nullptr);
    const VkImageLayout general = VK_IMAGE_LAYOUT_GENERAL;
    {
        VkHostImageLayoutTransitionInfoEXT both[2] = {
            change(a, VK_IMAGE_LAYOUT_PREINITIALIZED, general),
            change(b, VK_IMAGE_LAYOUT_PREINITIALIZED, general)};
        both[0].pNext = &first;
        both[1].pNext = &alone;
        const VkResult result = session.transition(device, 2, both);
        if (result != VK_SUCCESS)
            std::printf("transition with chains: result=%d\n", result);
        REQUIRE(result == VK_SUCCESS);
        image_layouts[a.handle] = image_layouts[b.handle] = general;
    }
    for (const chain_place place : {chain_place::info_only, chain_place::later_regions,
             chain_place::every_level}) {
        const void *info_chain = place == chain_place::later_regions ? nullptr : &first;
        const void *region_chain[3] = {
            place == chain_place::every_level ? &alone : nullptr,
            place == chain_place::info_only ? nullptr : static_cast<const void *>(&first),
            place == chain_place::info_only ? nullptr : static_cast<const void *>(&alone)};
        const std::vector<uint8_t> host = random_bytes(8192);
        VkMemoryToImageCopyEXT up[3] = {upload_region(host.data() + 1, 0, 0, 1, 0, 41, 3),
            upload_region(host.data() + 1000, 47, 0, 60, 4, 37, 5),
            upload_region(host.data() + 2000, 0, 0, 2, 10, 119, 2)};
        for (int i = 0; i < 3; ++i) up[i].pNext = region_chain[i];
        const VkCopyMemoryToImageInfoEXT to{VK_STRUCTURE_TYPE_COPY_MEMORY_TO_IMAGE_INFO_EXT,
            info_chain, 0, a.handle, general, 3, up};
        VkResult result = session.to_image(device, &to);
        if (result != VK_SUCCESS) std::printf("vkCopyMemoryToImageEXT with a legal chain: "
            "result=%d place=%d\n", result, static_cast<int>(place));
        CHECK(result == VK_SUCCESS);
        if (result == VK_SUCCESS)
            for (const auto &region : up) model_upload(arena, a, region);
        CHECK(arena.matches("chained upload"));

        std::vector<uint8_t> out(8192, 0x6b), expected(out);
        VkImageToMemoryCopyEXT down[3] = {download_region(out.data() + 3, 0, 0, 1, 0, 41, 3),
            download_region(out.data() + 1001, 47, 0, 60, 4, 37, 5),
            download_region(out.data() + 2005, 0, 0, 2, 10, 119, 2)};
        for (int i = 0; i < 3; ++i) down[i].pNext = region_chain[i];
        const VkCopyImageToMemoryInfoEXT from{VK_STRUCTURE_TYPE_COPY_IMAGE_TO_MEMORY_INFO_EXT,
            info_chain, 0, a.handle, general, 3, down};
        result = session.to_memory(device, &from);
        if (result != VK_SUCCESS) std::printf("vkCopyImageToMemoryEXT with a legal chain: "
            "result=%d place=%d\n", result, static_cast<int>(place));
        CHECK(result == VK_SUCCESS);
        if (result == VK_SUCCESS)
            for (const auto &region : down)
                model_download(arena, a, region, out.data(), expected);
        CHECK(out == expected);

        VkImageCopy2KHR regions[3] = {between_region(1, 0, 3, 1, 41, 3),
            between_region(60, 4, 71, 5, 37, 3), between_region(2, 10, 7, 9, 117, 2)};
        for (int i = 0; i < 3; ++i) regions[i].pNext = region_chain[i];
        const VkCopyImageToImageInfoEXT between_info{
            VK_STRUCTURE_TYPE_COPY_IMAGE_TO_IMAGE_INFO_EXT, info_chain, 0, a.handle, general,
            b.handle, general, 3, regions};
        result = session.between(device, &between_info);
        if (result != VK_SUCCESS) std::printf("vkCopyImageToImageEXT with a legal chain: "
            "result=%d place=%d\n", result, static_cast<int>(place));
        CHECK(result == VK_SUCCESS);
        if (result == VK_SUCCESS)
            for (const auto &region : regions) model_between(arena, a, b, region);
        CHECK(arena.matches("chained image to image"));
    }
    // vkGetImageSubresourceLayout2EXT: foreign structures on the subresource, and
    // around the one output structure it fills.
    {
        const foreign_node tail = foreign(4, nullptr);
        VkSubresourceHostMemcpySizeEXT memcpy_size{
            VK_STRUCTURE_TYPE_SUBRESOURCE_HOST_MEMCPY_SIZE_EXT,
            const_cast<foreign_node *>(&tail), ~0ull};
        foreign_node head = foreign(5, &memcpy_size);
        const VkImageSubresource2EXT subresource{VK_STRUCTURE_TYPE_IMAGE_SUBRESOURCE_2_EXT,
            const_cast<foreign_node *>(&first), {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0}};
        VkSubresourceLayout2EXT layout{VK_STRUCTURE_TYPE_SUBRESOURCE_LAYOUT_2_EXT, &head, {}};
        session.layout2(device, a.handle, &subresource, &layout);
        CHECK(layout.subresourceLayout.rowPitch == a.pitch);
        CHECK(memcpy_size.size == layout.subresourceLayout.size);
        // The foreign structure around it is left as it was.
        CHECK(head.sType == static_cast<VkStructureType>(0x7fff0105) &&
            head.pNext == &memcpy_size && memcpy_size.pNext == &tail);
        for (const uint32_t word : head.payload) CHECK(word == 5);
    }
    // The GPU sees the result of the chained host copies.
    commands.begin();
    commands.read_image(arena, b, general, back);
    CHECK(commands.run(arena, "GPU readback after chained copies"));
    session.close();
    end_section("host copies, transitions and vkGetImageSubresourceLayout2EXT skip pNext "
        "chains at every level");
}

// ---- odd host addresses and row lengths -------------------------------------
// Host copies put no alignment on the host pointer, the row length or the image
// offset of an R8 image.
static void test_host_alignment()
{
    begin_section("host-alignment");
    Session session; session.open();
    Arena &arena = session.arena;
    const Image a = arena.image(VK_IMAGE_TYPE_2D, 211, 17);
    CHECK(session.move({change(a, VK_IMAGE_LAYOUT_PREINITIALIZED, VK_IMAGE_LAYOUT_GENERAL)}) ==
        VK_SUCCESS);
    for (const size_t shift : {size_t{0}, size_t{1}, size_t{2}, size_t{3}, size_t{5},
             size_t{7}, size_t{13}, size_t{63}}) {
        const std::vector<uint8_t> host = random_bytes(4096);
        const VkMemoryToImageCopyEXT up = upload_region(host.data() + shift,
            41 + static_cast<uint32_t>(shift), 7, 1 + static_cast<int32_t>(shift % 7), 3, 39, 5);
        const VkResult up_result = upload(session, a, VK_IMAGE_LAYOUT_GENERAL, {up});
        CHECK(up_result == VK_SUCCESS);
        if (up_result == VK_SUCCESS) model_upload(arena, a, up);
        CHECK(arena.matches("upload from an odd address"));
        std::vector<uint8_t> out(4096, 0x91), expected(out);
        const VkImageToMemoryCopyEXT down = download_region(out.data() + shift,
            43 + static_cast<uint32_t>(shift), 13, 3, 1 + static_cast<int32_t>(shift % 5), 37, 11);
        const VkResult down_result = download(session, a, VK_IMAGE_LAYOUT_GENERAL, {down});
        CHECK(down_result == VK_SUCCESS);
        if (down_result == VK_SUCCESS) model_download(arena, a, down, out.data(), expected);
        CHECK(out == expected);
    }
    session.close();
    end_section("vkCopyMemoryToImageEXT and vkCopyImageToMemoryEXT with unaligned host "
        "pointers, row lengths and offsets");
}

// ---- robustness: invalid calls ----------------------------------------------
static void test_robustness()
{
    begin_section("robustness");
    if (profile == profile_kind::released) {
        INSTANCE_FN(vkGetPhysicalDeviceFeatures2KHR);
        VkPhysicalDeviceHostImageCopyFeaturesEXT feature{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_FEATURES_EXT, nullptr, 0x5a5a};
        VkPhysicalDeviceFeatures2KHR features{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2_KHR, &feature, {}};
        vkGetPhysicalDeviceFeatures2KHR(physical, &features);
        ROBUST(feature.hostImageCopy == 0x5a5a);
#ifndef OSVGPU_TEST_FAKE_KMT
        // The fixture build accepts this usage for its private image profile.
        INSTANCE_FN(vkGetPhysicalDeviceImageFormatProperties);
        VkImageFormatProperties properties{};
        ROBUST(vkGetPhysicalDeviceImageFormatProperties(physical, VK_FORMAT_R8_UNORM,
            VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, host_usage, 0, &properties) ==
            VK_ERROR_FORMAT_NOT_SUPPORTED);
        open_device(base_extensions());
        DEVICE_FN(vkCreateImage);
        const VkImageCreateInfo info = image_info(VK_IMAGE_TYPE_2D, 8, 8, host_usage,
            VK_IMAGE_LAYOUT_UNDEFINED);
        VkImage image = VK_NULL_HANDLE;
        ROBUST(vkCreateImage(device, &info, nullptr, &image) != VK_SUCCESS && !image);
        destroy_current_device();
#endif
        end_section("host image copy stays unavailable (no conformance claim)");
        return;
    }
    // Missing extension dependencies and a feature without its extension.
    const auto refused = [&](std::vector<const char *> extensions, const void *chain,
        VkResult expected, const char *label) {
        VkDevice out = VK_NULL_HANDLE;
        const VkResult result = try_create_device(extensions, &out, chain);
        if (result != expected) std::printf("%s: result=%d\n", label, result);
        ROBUST(result == expected && !out);
        if (out) { device = out; destroy_current_device(); }
    };
    refused({VK_KHR_MAINTENANCE1_EXTENSION_NAME, VK_KHR_FORMAT_FEATURE_FLAGS_2_EXTENSION_NAME,
        VK_EXT_HOST_IMAGE_COPY_EXTENSION_NAME}, nullptr, VK_ERROR_EXTENSION_NOT_PRESENT,
        "without copy_commands2");
    refused({VK_KHR_MAINTENANCE1_EXTENSION_NAME, VK_KHR_COPY_COMMANDS_2_EXTENSION_NAME,
        VK_EXT_HOST_IMAGE_COPY_EXTENSION_NAME}, nullptr, VK_ERROR_EXTENSION_NOT_PRESENT,
        "without format_feature_flags2");
    VkPhysicalDeviceHostImageCopyFeaturesEXT feature{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_FEATURES_EXT, nullptr, VK_TRUE};
    refused(base_extensions(), &feature, VK_ERROR_FEATURE_NOT_PRESENT,
        "feature without the extension");
#ifndef OSVGPU_TEST_FAKE_KMT
    // Without the feature, an image cannot ask for host transfer.
    open_device(host_extensions());
    {
        DEVICE_FN(vkCreateImage);
        const VkImageCreateInfo info = image_info(VK_IMAGE_TYPE_2D, 8, 8, host_usage,
            VK_IMAGE_LAYOUT_UNDEFINED);
        VkImage image = VK_NULL_HANDLE;
        ROBUST(vkCreateImage(device, &info, nullptr, &image) != VK_SUCCESS && !image);
    }
    destroy_current_device();
#endif

    Session session; session.open();
    Arena &arena = session.arena;
    const Image a = arena.image(VK_IMAGE_TYPE_2D, 64, 8);
    const Image b = arena.image(VK_IMAGE_TYPE_2D, 64, 8);
    const Image smaller = arena.image(VK_IMAGE_TYPE_2D, 32, 8);
    const Image no_host = arena.image(VK_IMAGE_TYPE_2D, 64, 8, transfer_usage);
    const Image source_only = arena.image(VK_IMAGE_TYPE_2D, 64, 8,
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_HOST_TRANSFER_BIT_EXT);
    const VkImageLayout general = VK_IMAGE_LAYOUT_GENERAL;
    ROBUST(session.move({change(a, VK_IMAGE_LAYOUT_UNDEFINED, general),
        change(b, VK_IMAGE_LAYOUT_UNDEFINED, general),
        change(smaller, VK_IMAGE_LAYOUT_UNDEFINED, general),
        change(source_only, VK_IMAGE_LAYOUT_UNDEFINED, general)}) == VK_SUCCESS);
    std::vector<uint8_t> host = random_bytes(4096);
    std::vector<uint8_t> guard(4096, 0xa9);
    const auto rejected = [&](VkResult result, const char *label) {
        if (result == VK_SUCCESS) std::printf("invalid %s succeeded\n", label);
        ROBUST(result != VK_SUCCESS);
    };
    // A bad second region leaves the first one undone.
    const struct { VkMemoryToImageCopyEXT region; const char *label; } bad_uploads[] = {
        {upload_region(host.data(), 0, 0, 1, 0, 64, 8), "x past the edge"},
        {upload_region(host.data(), 0, 0, 0, 1, 64, 8), "y past the edge"},
        {upload_region(host.data(), 0, 0, -1, 0, 4, 4), "negative offset"},
        {upload_region(host.data(), 0, 0, 0, 0, 0, 4), "zero width"},
        {upload_region(host.data(), 7, 0, 0, 0, 8, 2), "short row length"},
        {upload_region(host.data(), 0, 1, 0, 0, 8, 2), "short image height"},
        {upload_region(nullptr, 0, 0, 0, 0, 8, 2), "null host pointer"}};
    for (const auto &bad : bad_uploads)
        rejected(upload(session, a, general,
            {upload_region(host.data(), 0, 0, 0, 0, 8, 2), bad.region}), bad.label);
    for (int variant = 0; variant < 4; ++variant) {
        VkMemoryToImageCopyEXT region = upload_region(host.data(), 0, 0, 0, 0, 8, 2);
        if (variant == 0) region.imageSubresource.mipLevel = 1;
        if (variant == 1) region.imageSubresource.baseArrayLayer = 1;
        if (variant == 2) region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        if (variant == 3) region.imageExtent.depth = 2;
        rejected(upload(session, a, general, {region}), "bad subresource or depth");
    }
    rejected(upload(session, a, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        {upload_region(host.data(), 0, 0, 0, 0, 8, 2)}), "wrong current layout");
    rejected(upload(session, no_host, VK_IMAGE_LAYOUT_PREINITIALIZED,
        {upload_region(host.data(), 0, 0, 0, 0, 8, 2)}), "image without host usage");
    rejected(upload(session, a, general, {upload_region(host.data(), 0, 0, 0, 0, 8, 2)},
        VK_HOST_IMAGE_COPY_MEMCPY_BIT_EXT), "partial memcpy");
    rejected(upload(session, a, general, {upload_region(host.data(), 64, 0, 0, 0, 64, 8)},
        VK_HOST_IMAGE_COPY_MEMCPY_BIT_EXT), "memcpy with a row length");
    rejected(upload(session, a, general, {upload_region(host.data(), 0, 0, 0, 0, 8, 2)}, 0x80u),
        "unknown flag");
    rejected(download(session, a, general,
        {download_region(guard.data(), 0, 0, 0, 0, 8, 2),
            download_region(guard.data() + 64, 0, 0, 60, 0, 8, 2)}), "download past the edge");
    rejected(download(session, no_host, VK_IMAGE_LAYOUT_PREINITIALIZED,
        {download_region(guard.data(), 0, 0, 0, 0, 8, 2)}), "download without host usage");
    for (const uint8_t byte : guard) if (byte != 0xa9) { ROBUST(byte == 0xa9); break; }
    rejected(copy_between(session, a, general, smaller, general,
        {between_region(0, 0, 0, 0, 8, 2)}), "differently created images");
    rejected(copy_between(session, a, general, b, general,
        {between_region(0, 0, 0, 0, 8, 2), between_region(0, 0, 60, 0, 8, 2)}),
        "destination past the edge");
    rejected(copy_between(session, a, general, b, general,
        {between_region(0, 7, 0, 0, 8, 2)}), "source past the edge");
    // A failing transition list changes no layout.
    rejected(session.move({change(a, general, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL),
        change(b, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, general)}), "stale oldLayout");
    rejected(session.move({change(a, general, VK_IMAGE_LAYOUT_UNDEFINED)}),
        "newLayout UNDEFINED");
    rejected(session.move({change(a, general, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)}),
        "unlisted newLayout");
    rejected(session.move({change(source_only, general,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)}), "layout without its usage");
    rejected(session.move({change(no_host, VK_IMAGE_LAYOUT_UNDEFINED, general)}),
        "transition without host usage");
    ROBUST(arena.matches("after rejected calls"));
    // `a` is still GENERAL.
    ROBUST(session.move({change(a, general, general)}) == VK_SUCCESS);
    // The specification does not say which layout is current for a second entry
    // naming the same image. This driver applies the entries in order.
    ROBUST(session.move({change(a, general, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL),
        change(a, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, general)}) == VK_SUCCESS);
    ROBUST(session.move({change(a, general, general)}) == VK_SUCCESS);

    // Looping chains are not legal chains. Refusing them, and returning at all,
    // is this driver's behaviour.
    {
        foreign_node first = foreign(7, nullptr), second = foreign(8, &first);
        first.pNext = &second;
        const foreign_node head = foreign(9, &first);
        VkMemoryToImageCopyEXT up[2] = {upload_region(host.data(), 0, 0, 3, 1, 16, 4),
            upload_region(host.data() + 64, 0, 0, 3, 4, 16, 4)};
        VkImageToMemoryCopyEXT down[2] = {download_region(host.data(), 0, 0, 3, 1, 16, 4),
            download_region(host.data() + 64, 0, 0, 3, 4, 16, 4)};
        VkImageCopy2KHR within[2] = {between_region(0, 0, 40, 0, 8, 4),
            between_region(0, 4, 40, 4, 8, 4)};
        {
            // Premise: without a loop these regions are accepted.
            const VkCopyImageToImageInfoEXT premise{
                VK_STRUCTURE_TYPE_COPY_IMAGE_TO_IMAGE_INFO_EXT, nullptr, 0, a.handle,
                general, a.handle, general, 2, within};
            ROBUST(session.between(device, &premise) == VK_SUCCESS);
            for (const auto &region : within) model_between(arena, a, a, region);
            ROBUST(arena.matches("the loop cases' regions without a loop"));
        }
        const std::vector<uint8_t> untouched(host);
        for (const bool on_region : {false, true}) {
            const void *info_chain = on_region ? nullptr : &head;
            up[1].pNext = down[1].pNext = within[1].pNext = on_region ? &head : nullptr;
            const VkCopyMemoryToImageInfoEXT to{
                VK_STRUCTURE_TYPE_COPY_MEMORY_TO_IMAGE_INFO_EXT, info_chain, 0, a.handle,
                general, 2, up};
            ROBUST(session.to_image(device, &to) != VK_SUCCESS);
            const VkCopyImageToMemoryInfoEXT from{
                VK_STRUCTURE_TYPE_COPY_IMAGE_TO_MEMORY_INFO_EXT, info_chain, 0, a.handle,
                general, 2, down};
            ROBUST(session.to_memory(device, &from) != VK_SUCCESS);
            const VkCopyImageToImageInfoEXT between_info{
                VK_STRUCTURE_TYPE_COPY_IMAGE_TO_IMAGE_INFO_EXT, info_chain, 0, a.handle,
                general, a.handle, general, 2, within};
            ROBUST(session.between(device, &between_info) != VK_SUCCESS);
        }
        // A refused copy writes neither the image nor the host's memory.
        ROBUST(host == untouched);
        VkHostImageLayoutTransitionInfoEXT looping = change(a, general,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        looping.pNext = &head;
        ROBUST(session.transition(device, 1, &looping) != VK_SUCCESS);
        // The layout did not change: a transition from the old one still works.
        ROBUST(session.move({change(a, general, general)}) == VK_SUCCESS);
        const VkImageSubresource2EXT subresource{VK_STRUCTURE_TYPE_IMAGE_SUBRESOURCE_2_EXT,
            const_cast<foreign_node *>(&head), {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0}};
        VkSubresourceLayout2EXT layout{VK_STRUCTURE_TYPE_SUBRESOURCE_LAYOUT_2_EXT, nullptr,
            {1, 1, 1, 1, 1}};
        session.layout2(device, a.handle, &subresource, &layout);
        ROBUST(!layout.subresourceLayout.rowPitch && !layout.subresourceLayout.size);
        // A looping output chain: the call returns.
        const VkImageSubresource2EXT plain{VK_STRUCTURE_TYPE_IMAGE_SUBRESOURCE_2_EXT, nullptr,
            {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0}};
        layout.pNext = &first;
        session.layout2(device, a.handle, &plain, &layout);
        ROBUST(layout.subresourceLayout.rowPitch == a.pitch);
    }
    ROBUST(arena.matches("after looping chains"));
    session.close();
#ifndef OSVGPU_TEST_FAKE_KMT
    // The fixture build's device creation refuses any structure it does not know.
    VkBaseOutStructure unknown{static_cast<VkStructureType>(0x7ffffff0), nullptr};
    VkPhysicalDeviceHostImageCopyFeaturesEXT enabled{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_FEATURES_EXT, &unknown, VK_TRUE};
    VkDevice out = VK_NULL_HANDLE;
    ROBUST(try_create_device(host_extensions(), &out, &enabled) == VK_SUCCESS && out);
    if (out) { device = out; destroy_current_device(); }
#endif
    end_section("invalid calls are refused (no conformance claim)");
}

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef OSVGPU_TEST_FAKE_KMT
    const char *loader_path = nullptr, *icd_path = nullptr;
    if (argc < 2) { std::puts("usage: <released|fixed|graphics|compute|both>"); return 2; }
    const char *wanted = argv[1];
#else
    vulkan_probe::Arguments args;
    if (!vulkan_probe::parse_profiled_icd(argc, argv, args, direct_icd))
        return vulkan_probe::finish("arguments", 2);
    const char *loader_path = args.positional[0], *icd_path = args.positional[1];
    const char *wanted = args.positional[2];
#endif
    if (!std::strcmp(wanted, "released")) profile = profile_kind::released;
    else if (!std::strcmp(wanted, "fixed")) profile = profile_kind::fixed;
    else if (!std::strcmp(wanted, "graphics")) profile = profile_kind::graphics;
    else if (!std::strcmp(wanted, "compute")) profile = profile_kind::compute;
    else if (!std::strcmp(wanted, "both")) profile = profile_kind::both;
#ifdef OSVGPU_TEST_FAKE_KMT
    else { std::puts("unknown profile"); return 2; }
#else
    else return vulkan_probe::finish("arguments", 2);
#endif
#ifdef OSVGPU_TEST_FAKE_KMT
    osvgpu_fake_kmt::released_miniport = profile == profile_kind::released;
    osvgpu_fake_kmt::graphics_miniport = has_graphics();
    osvgpu_fake_kmt::compute_miniport = has_compute();
#endif
    std::printf("profile=%s\n", wanted);
    create_instance_and_pick(loader_path, icd_path);
    test_profile();
    test_instance_dependency();
    test_gating();
    if (profile != profile_kind::released) {
        test_queries();
        test_subresource_layout2();
        test_transition();
        test_memory_to_image();
        test_image_to_memory();
        test_image_to_image();
        test_chains();
        test_host_alignment();
        test_concurrent_with_queue();
    } else {
        std::puts("skipped: all host image copy sections (the extension is not offered)");
    }
    const unsigned valid_checks = checks, valid_failures = failures;
    test_robustness();
    INSTANCE_FN(vkDestroyInstance);
    vkDestroyInstance(instance, nullptr);
#ifdef OSVGPU_TEST_FAKE_KMT
    std::printf("fake KMT: renders=%lu rejected=%lu faults=%lu live_allocations=%lu\n",
        osvgpu_fake_kmt::renders, osvgpu_fake_kmt::rejected_renders,
        osvgpu_fake_kmt::faults, osvgpu_fake_kmt::live_allocations);
    if (osvgpu_fake_kmt::rejected_renders || osvgpu_fake_kmt::faults ||
        osvgpu_fake_kmt::live_allocations) ++failures;
#endif
    std::printf("valid-usage checks=%u failures=%u\n", valid_checks, valid_failures);
    std::printf("robustness (invalid input) checks=%u failures=%u\n", robustness_checks,
        robustness_failures);
    std::printf("RESULT %s\n", failures || robustness_failures ? "fail" : "pass");
    return finish_probe(failures || robustness_failures ? 1 : 0);
}
