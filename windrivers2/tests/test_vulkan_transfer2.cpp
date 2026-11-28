// SPDX-License-Identifier: MIT
// VK_KHR_copy_commands2, vkCmdClearColorImage, vkCmdBlitImage, the core 1.0
// transfer entry points that have no valid use on this device, and the Vulkan
// 1.1+ spellings that must stay unresolved on it.
//
// Native:  test_vulkan_transfer2.exe <vulkan-1.dll> <icd.dll> <profile> [--icd-direct]
//   Through the Khronos loader, which loads exactly the named ICD with
//   VK_LUNARG_direct_driver_loading. --icd-direct calls the ICD without the
//   loader, which is the only way to see what its instance lookup returns.
//   --installed uses the loader's own discovery of the installed driver;
//   <icd.dll> is then the installed file.
// Offline: test_vulkan_transfer2_fixture.exe <profile>, linked with the fixture
//   ICD; tests/vulkan_fake_kmt.hpp performs the copies.
//
// <profile> is what the miniport must turn out to be:
//   released  2026.11.27.357: transfer queue, without the copy fix
//   fixed     transfer queue, with OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128
//   graphics  graphics and transfer queue, with the copy fix
//   compute   compute and transfer queue, with the copy fix
//   both      graphics, compute and transfer queue, with the copy fix
//
// All resources live in one host-visible allocation that is compared byte for
// byte with a CPU model after every submission, including the bytes between
// resources. Before each submission every byte it will write is set to the
// complement of the expected value. Each command buffer ends with a
// transfer-write to host-read dependency; the host waits on a fence and
// invalidates before reading. Bytes of an image's allocation that belong to no
// texel are not compared.
//
// The numbered sections use valid Vulkan only. Invalid calls are confined to
// the last section, "robustness", which is counted separately and supports no
// conformance or per-command claim.
#ifdef OSVGPU_TEST_FAKE_KMT
#include "vulkan_fake_kmt.hpp"
#else
#include <windows.h>
#endif
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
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
#define REQUIRE(expression) do { ++checks; if (!(expression)) { \
    std::printf("FATAL [%s] line %d: %s\nRESULT fail\n", section, __LINE__, #expression); \
    std::fflush(stdout); std::exit(1); } } while (0)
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
// vkCmdClearColorImage needs one of these queues, and only on such a queue may a
// bufferOffset of an R8 copy be other than a multiple of four.
static bool clear_queue() { return has_graphics() || has_compute(); }
static bool direct_icd;
// --installed: the loader finds the installed driver itself. <icd.dll> names
// the file it must have loaded.
[[maybe_unused]] static bool installed_icd;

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
        if (!installed_icd) {
            info.pNext = &list;
            extensions.push_back(VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME);
        }
        GetModuleFileNameA(loader, module_path, MAX_PATH);
        std::printf("mode=native loader=%s\n", module_path);
    }
    GetModuleFileNameA(icd, module_path, MAX_PATH);
    std::printf("icd=%s\n", module_path);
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

static VkResult try_create_device(const std::vector<const char *> &extensions, VkDevice *out)
{
    INSTANCE_FN(vkCreateDevice);
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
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

static void open_device(const std::vector<const char *> &extensions)
{
    REQUIRE(try_create_device(extensions, &device) == VK_SUCCESS);
    if (!gdpa) {
        gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(instance, "vkGetDeviceProcAddr"));
        REQUIRE(gdpa);
    }
    DEVICE_FN(vkGetDeviceQueue);
    vkGetDeviceQueue(device, 0, 0, &queue);
    REQUIRE(queue);
}

static std::vector<const char *> all_extensions()
{
    std::vector<const char *> list{VK_KHR_MAINTENANCE1_EXTENSION_NAME,
        VK_KHR_BIND_MEMORY_2_EXTENSION_NAME, VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME,
        VK_KHR_MAP_MEMORY_2_EXTENSION_NAME};
    if (profile != profile_kind::released)
        list.push_back(VK_KHR_COPY_COMMANDS_2_EXTENSION_NAME);
    return list;
}

static std::vector<const char *> dependent_device_extensions()
{ return {VK_KHR_COPY_COMMANDS_2_EXTENSION_NAME}; }
static std::vector<const char *> dependent_commands();

// ---- 1. profile and lookups ----------------------------------------------
static void test_profile()
{
    begin_section("profile");
    INSTANCE_FN(vkGetPhysicalDeviceQueueFamilyProperties);
    uint32_t count = 1;
    VkQueueFamilyProperties family{};
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, &family);
    REQUIRE(count == 1);
    std::printf("queue flags=0x%x\n", family.queueFlags);
    const VkQueueFlags shader_queue =
        (has_graphics() ? VkQueueFlags{VK_QUEUE_GRAPHICS_BIT} : VkQueueFlags{0}) |
        (has_compute() ? VkQueueFlags{VK_QUEUE_COMPUTE_BIT} : VkQueueFlags{0});
    REQUIRE(family.queueFlags == (shader_queue | VK_QUEUE_TRANSFER_BIT));
    uint32_t version = 0;
    const bool listed = extension_listed(VK_KHR_COPY_COMMANDS_2_EXTENSION_NAME, &version);
    std::printf("VK_KHR_copy_commands2 listed=%d version=%u\n", listed, version);
    // Offered only with a miniport that reports the copy fix.
    CHECK(listed == (profile != profile_kind::released));
    CHECK(!listed || version == VK_KHR_COPY_COMMANDS_2_SPEC_VERSION);
    CHECK(extension_listed(VK_KHR_BIND_MEMORY_2_EXTENSION_NAME));
    CHECK(extension_listed(VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME));
    CHECK(extension_listed(VK_KHR_MAP_MEMORY_2_EXTENSION_NAME));
    CHECK(extension_listed(VK_KHR_MAINTENANCE1_EXTENSION_NAME));
    // VK_KHR_maintenance4 depends on Vulkan 1.1.
    CHECK(!extension_listed("VK_KHR_maintenance4"));
    end_section("vkEnumerateDeviceExtensionProperties");
}

static const char *const copy2_khr_names[] = {"vkCmdCopyBuffer2KHR", "vkCmdCopyImage2KHR",
    "vkCmdCopyBufferToImage2KHR", "vkCmdCopyImageToBuffer2KHR", "vkCmdBlitImage2KHR",
    "vkCmdResolveImage2KHR"};

static std::vector<const char *> dependent_commands()
{ return std::vector<const char *>(std::begin(copy2_khr_names), std::end(copy2_khr_names)); }

static void test_extension_gating()
{
    begin_section("extension-gating");
    std::vector<const char *> without = all_extensions();
    if (profile != profile_kind::released) without.pop_back();
    open_device(without);
    for (const char *name : copy2_khr_names) {
        const bool resolved = gdpa(device, name) != nullptr;
        if (resolved) std::printf("without the extension, %s resolves\n", name);
        CHECK(!resolved);
    }
    destroy_current_device();
    if (profile == profile_kind::released) {
        VkDevice refused = VK_NULL_HANDLE;
        std::vector<const char *> request = all_extensions();
        request.push_back(VK_KHR_COPY_COMMANDS_2_EXTENSION_NAME);
        const VkResult result = try_create_device(request, &refused);
        std::printf("released: enabling VK_KHR_copy_commands2 -> %d\n", result);
        CHECK(result == VK_ERROR_EXTENSION_NOT_PRESENT);
        // A failed call leaves the output handle undefined: it is used only on
        // success.
        if (result == VK_SUCCESS) { device = refused; destroy_current_device(); }
    }
    open_device(all_extensions());
    for (const char *name : copy2_khr_names) {
        const bool resolved = gdpa(device, name) != nullptr;
        const bool expected = profile != profile_kind::released;
        if (resolved != expected) std::printf("%s resolved=%d\n", name, resolved);
        CHECK(resolved == expected);
        if (direct_icd) CHECK((gipa(instance, name) != nullptr) == expected);
    }
    destroy_current_device();
    end_section("vkCmd{CopyBuffer,CopyImage,CopyBufferToImage,CopyImageToBuffer,BlitImage,ResolveImage}2KHR lookups");
}

static void test_core_spellings()
{
    begin_section("core-1.x-spellings");
    open_device(all_extensions());
    // The extension forms resolve on this device (the control for the lookups).
    CHECK(gdpa(device, "vkBindBufferMemory2KHR") && gdpa(device, "vkMapMemory2KHR") &&
        gdpa(device, "vkGetBufferMemoryRequirements2KHR"));
    const char *const device_names[] = {"vkBindBufferMemory2", "vkGetBufferMemoryRequirements2",
        "vkCmdCopyBuffer2", "vkCmdCopyImage2", "vkCmdCopyBufferToImage2",
        "vkCmdCopyImageToBuffer2", "vkCmdBlitImage2", "vkCmdResolveImage2", "vkMapMemory2",
        "vkUnmapMemory2"};
    for (const char *name : device_names) {
        const bool by_device = gdpa(device, name) != nullptr;
        if (by_device) std::printf("device lookup resolves %s\n", name);
        CHECK(!by_device);
        if (direct_icd) {
            const bool by_instance = gipa(instance, name) != nullptr;
            if (by_instance) std::printf("ICD instance lookup resolves %s\n", name);
            CHECK(!by_instance);
        }
    }
    const char *physical_name = "vkGetPhysicalDeviceMemoryProperties2";
    if (direct_icd) {
        CHECK(!gipa(instance, physical_name));
        CHECK(!icd_physical_lookup(instance, physical_name));
        CHECK(gipa(instance, "vkGetPhysicalDeviceMemoryProperties2KHR") != nullptr);
    } else {
        // The loader may answer with its own trampoline; record it only.
        std::printf("loader instance lookup %s=%d (informational)\n", physical_name,
            gipa(instance, physical_name) != nullptr);
    }
    destroy_current_device();
    end_section("Vulkan 1.1/1.3/1.4 spellings are unresolved on the 1.0 device");
}

static const char *const core10_names[] = {"vkCmdClearColorImage", "vkCmdBlitImage",
    "vkCmdResolveImage", "vkCmdCopyQueryPoolResults", "vkQueueBindSparse"};

static void test_core10_entry_points()
{
    begin_section("core-1.0-entry-points");
    open_device(all_extensions());
    for (const char *name : core10_names) {
        const bool by_device = gdpa(device, name) != nullptr;
        if (!by_device) std::printf("device lookup does not resolve %s\n", name);
        CHECK(by_device);
        CHECK(gipa(instance, name) != nullptr);
    }
    destroy_current_device();
    end_section("vkCmdClearColorImage vkCmdBlitImage vkCmdResolveImage vkCmdCopyQueryPoolResults vkQueueBindSparse resolve");

    // Why no call to resolve and sparse binding can be valid here, nor to blit
    // without a graphics queue.
    begin_section("no-valid-call");
    INSTANCE_FN(vkGetPhysicalDeviceFormatProperties);
    INSTANCE_FN(vkGetPhysicalDeviceImageFormatProperties);
    INSTANCE_FN(vkGetPhysicalDeviceFeatures);
    unsigned blit_formats = 0, multisample = 0, image_combinations = 0;
    const VkImageUsageFlags usages[] = {VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_USAGE_STORAGE_BIT,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT};
    for (int value = 1; value <= static_cast<int>(VK_FORMAT_ASTC_12x12_SRGB_BLOCK); ++value) {
        const auto format = static_cast<VkFormat>(value);
        VkFormatProperties properties{};
        vkGetPhysicalDeviceFormatProperties(physical, format, &properties);
        const VkFormatFeatureFlags blit =
            VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
        if ((properties.linearTilingFeatures | properties.optimalTilingFeatures) & blit) {
            ++blit_formats;
            // Both ends, linear only, and no linear filtering.
            CHECK((format == VK_FORMAT_R8_UNORM || format == VK_FORMAT_R8G8B8A8_UNORM ||
                    format == VK_FORMAT_B8G8R8A8_UNORM) &&
                (properties.linearTilingFeatures & blit) == blit &&
                !(properties.optimalTilingFeatures & blit) &&
                !(properties.linearTilingFeatures &
                    VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT));
        }
        for (int type = 0; type < 3; ++type)
            for (int tiling = 0; tiling < 2; ++tiling)
                for (const VkImageUsageFlags usage : usages) {
                    VkImageFormatProperties image{};
                    if (vkGetPhysicalDeviceImageFormatProperties(physical, format,
                            static_cast<VkImageType>(type), static_cast<VkImageTiling>(tiling),
                            usage, 0, &image) != VK_SUCCESS) continue;
                    ++image_combinations;
                    if (image.sampleCounts != VK_SAMPLE_COUNT_1_BIT) ++multisample;
                }
    }
    std::printf("formats with blit features=%u, supported image combinations=%u, "
        "multisample=%u\n", blit_formats, image_combinations, multisample);
    // VkImageBlit needs BLIT_SRC and BLIT_DST format features, and a graphics
    // queue to record it on.
    CHECK(blit_formats == (has_graphics() ? 3u : 0u));
    // A resolve source must have more than one sample.
    CHECK(image_combinations > 0 && multisample == 0);
    VkPhysicalDeviceFeatures features{};
    vkGetPhysicalDeviceFeatures(physical, &features);
    // The queue flags checked in [profile] have no SPARSE_BINDING bit.
    CHECK(!features.sparseBinding);
    // Nothing is asserted about query pools: other work adds them. This device
    // has no way to copy their results with the GPU either way.
    end_section("only the linear UNORM formats blit, and only with a graphics queue; no multisample, no sparse queue");
}

// ---- allocator that can fail --------------------------------------------
struct allocation_counter { long live = 0; long fail_after = -1; unsigned failed = 0; };
static void *VKAPI_CALL counted_allocate(void *user, size_t size, size_t alignment,
    VkSystemAllocationScope)
{
    auto *counter = static_cast<allocation_counter *>(user);
    if (counter->fail_after == 0) { ++counter->failed; return nullptr; }
    if (counter->fail_after > 0) --counter->fail_after;
    void *pointer = _aligned_malloc(size, alignment < sizeof(void *) ? sizeof(void *) : alignment);
    if (pointer) ++counter->live;
    return pointer;
}
static void VKAPI_CALL counted_free(void *user, void *pointer)
{
    if (!pointer) return;
    --static_cast<allocation_counter *>(user)->live;
    _aligned_free(pointer);
}
// A null original is an allocation and a zero size a free, with the same failure
// injection and accounting. A refused reallocation leaves the original alone.
static void *VKAPI_CALL counted_reallocate(void *user, void *original, size_t size,
    size_t alignment, VkSystemAllocationScope scope)
{
    if (!original) return counted_allocate(user, size, alignment, scope);
    if (!size) { counted_free(user, original); return nullptr; }
    auto *counter = static_cast<allocation_counter *>(user);
    if (counter->fail_after == 0) { ++counter->failed; return nullptr; }
    if (counter->fail_after > 0) --counter->fail_after;
    return _aligned_realloc(original, size,
        alignment < sizeof(void *) ? sizeof(void *) : alignment);
}

// ---- allocator that hands freed blocks out again --------------------------
// An object created after another was destroyed gets the same address, which is
// what the identity checks in [robustness] need.
struct recycled_block { void *pointer; size_t size; bool free; };
struct recycler { std::vector<recycled_block> blocks; };
static void *VKAPI_CALL recycled_allocate(void *user, size_t size, size_t alignment,
    VkSystemAllocationScope)
{
    auto *state = static_cast<recycler *>(user);
    // A freed block is handed out again only if it also meets this alignment.
    for (auto &block : state->blocks)
        if (block.free && block.size == size &&
            !(reinterpret_cast<uintptr_t>(block.pointer) % alignment)) {
            block.free = false;
            return block.pointer;
        }
    void *pointer = _aligned_malloc(size, alignment < 64 ? 64 : alignment);
    if (pointer) state->blocks.push_back({pointer, size, false});
    return pointer;
}
static void VKAPI_CALL recycled_free(void *user, void *pointer)
{
    for (auto &block : static_cast<recycler *>(user)->blocks)
        if (block.pointer == pointer) block.free = true;
}
static void *VKAPI_CALL recycled_reallocate(void *user, void *original, size_t size,
    size_t alignment, VkSystemAllocationScope scope)
{
    if (!original) return recycled_allocate(user, size, alignment, scope);
    if (!size) { recycled_free(user, original); return nullptr; }
    size_t old_size = 0;
    for (const auto &block : static_cast<recycler *>(user)->blocks)
        if (block.pointer == original) old_size = block.size;
    void *moved = recycled_allocate(user, size, alignment, scope);
    if (!moved) return nullptr;
    std::memcpy(moved, original, old_size < size ? old_size : size);
    recycled_free(user, original);
    return moved;
}
static void release_recycler(recycler &state)
{
    for (auto &block : state.blocks) _aligned_free(block.pointer);
    state.blocks.clear();
}

// ---- arena ----------------------------------------------------------------
struct Buffer { VkBuffer handle; size_t offset, size; };
struct Image {
    VkImage handle;
    size_t offset, reserved, pitch;
    uint32_t width, height;
    size_t at(uint32_t x, uint32_t y) const { return offset + y * pitch + x; }
};

struct Arena {
    static constexpr size_t bytes = 8u << 20;
    static constexpr size_t gap = 4096;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint8_t *mapped = nullptr;
    std::vector<uint8_t> model, compared, written, read_before_write;
    // Bytes for which the specification permits either of two values.
    struct either_byte { size_t offset; uint8_t low, high; };
    std::vector<either_byte> either;
    size_t cursor = gap;
    std::vector<VkBuffer> buffers;
    std::vector<Image> images;

    void create()
    {
        DEVICE_FN(vkAllocateMemory); DEVICE_FN(vkMapMemory);
        uint32_t type = UINT32_MAX;
        for (uint32_t i = 0; i < memory_properties.memoryTypeCount; ++i)
            if (memory_properties.memoryTypes[i].propertyFlags &
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) { type = i; break; }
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
        flush();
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
    // A linear R8 image whose initial contents are the arena's bytes.
    Image image(VkImageType type, uint32_t width, uint32_t height)
    {
        DEVICE_FN(vkCreateImage); DEVICE_FN(vkGetImageMemoryRequirements);
        DEVICE_FN(vkBindImageMemory); DEVICE_FN(vkGetImageSubresourceLayout);
        INSTANCE_FN(vkGetPhysicalDeviceImageFormatProperties);
        const VkImageUsageFlags usage =
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        VkImageFormatProperties supported{};
        REQUIRE(vkGetPhysicalDeviceImageFormatProperties(physical, VK_FORMAT_R8_UNORM, type,
            VK_IMAGE_TILING_LINEAR, usage, 0, &supported) == VK_SUCCESS);
        REQUIRE(width <= supported.maxExtent.width && height <= supported.maxExtent.height);
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType = type;
        info.format = VK_FORMAT_R8_UNORM;
        info.extent = {width, height, 1};
        info.mipLevels = info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_LINEAR;
        info.usage = usage;
        info.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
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
        images.push_back(result);
        return result;
    }
    void expect(size_t offset, uint8_t value)
    {
        // A test that reads a byte and writes it later in the same submission
        // would have its source overwritten by seed().
        if (read_before_write[offset]) {
            std::printf("FATAL test error: byte %zu is read, then written\n", offset);
            std::exit(1);
        }
        model[offset] = value;
        written[offset] = 1;
    }
    // Only for bytes that nothing later in the submission reads.
    void expect_either(size_t offset, uint8_t low, uint8_t high)
    {
        expect(offset, low);
        if (low != high) either.push_back({offset, low, high});
    }
    void expect_copy(size_t source, size_t destination, size_t size)
    {
        for (size_t i = 0; i < size; ++i) {
            if (!written[source + i]) read_before_write[source + i] = 1;
            expect(destination + i, model[source + i]);
        }
    }
    void flush()
    {
        DEVICE_FN(vkFlushMappedMemoryRanges);
        VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = memory;
        range.size = VK_WHOLE_SIZE;
        REQUIRE(vkFlushMappedMemoryRanges(device, 1, &range) == VK_SUCCESS);
    }
    // Make every byte about to be written differ from what must appear there.
    void seed()
    {
        for (size_t i = 0; i < bytes; ++i)
            if (written[i]) mapped[i] = static_cast<uint8_t>(~model[i]);
        // A value that is neither of the two permitted ones.
        for (const auto &byte : either) {
            uint8_t other = static_cast<uint8_t>(byte.low + 97);
            if (other == byte.high) ++other;
            mapped[byte.offset] = other;
        }
        flush();
    }
    bool matches(const char *label)
    {
        DEVICE_FN(vkInvalidateMappedMemoryRanges);
        VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = memory;
        range.size = VK_WHOLE_SIZE;
        REQUIRE(vkInvalidateMappedMemoryRanges(device, 1, &range) == VK_SUCCESS);
        for (const auto &byte : either)
            if (mapped[byte.offset] == byte.high) model[byte.offset] = byte.high;
        either.clear();
        std::memset(written.data(), 0, bytes);
        std::memset(read_before_write.data(), 0, bytes);
        size_t differences = 0, first = 0;
        for (size_t i = 0; i < bytes; ++i)
            if (compared[i] && mapped[i] != model[i]) { if (!differences++) first = i; }
        if (differences) {
            std::printf("%s: %zu bytes differ, first at %zu: got %02x expected %02x\n", label,
                differences, first, mapped[first], model[first]);
            for (size_t n = 0; n < images.size(); ++n)
                if (first >= images[n].offset && first < images[n].offset + images[n].reserved)
                    std::printf("  in image %zu (%ux%u) at x=%zu y=%zu\n", n, images[n].width,
                        images[n].height, (first - images[n].offset) % images[n].pitch,
                        (first - images[n].offset) / images[n].pitch);
            // Resynchronise so that one failure does not cascade.
            for (size_t i = 0; i < bytes; ++i) if (compared[i]) model[i] = mapped[i];
        }
        return !differences;
    }
    void destroy()
    {
        DEVICE_FN(vkDestroyBuffer); DEVICE_FN(vkDestroyImage); DEVICE_FN(vkFreeMemory);
        for (VkBuffer item : buffers) vkDestroyBuffer(device, item, nullptr);
        for (const Image &item : images) vkDestroyImage(device, item.handle, nullptr);
        vkFreeMemory(device, memory, nullptr);
        buffers.clear(); images.clear();
    }
};

struct Commands {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer primary = VK_NULL_HANDLE, secondary = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    // The pool must be destroyed with callbacks compatible with these.
    const VkAllocationCallbacks *pool_allocator = nullptr;
    void create(const VkAllocationCallbacks *allocator = nullptr)
    {
        pool_allocator = allocator;
        DEVICE_FN(vkCreateCommandPool); DEVICE_FN(vkAllocateCommandBuffers);
        DEVICE_FN(vkCreateFence);
        VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        REQUIRE(vkCreateCommandPool(device, &pool_info, allocator, &pool) == VK_SUCCESS);
        VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        info.commandPool = pool;
        info.commandBufferCount = 1;
        REQUIRE(vkAllocateCommandBuffers(device, &info, &primary) == VK_SUCCESS);
        info.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
        REQUIRE(vkAllocateCommandBuffers(device, &info, &secondary) == VK_SUCCESS);
        VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        REQUIRE(vkCreateFence(device, &fence_info, nullptr, &fence) == VK_SUCCESS);
    }
    void dependency(VkCommandBuffer buffer, VkPipelineStageFlags from,
        VkAccessFlags available, VkPipelineStageFlags to, VkAccessFlags visible)
    {
        DEVICE_FN(vkCmdPipelineBarrier);
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = available;
        barrier.dstAccessMask = visible;
        vkCmdPipelineBarrier(buffer, from, to, 0, 1, &barrier, 0, nullptr, 0, nullptr);
    }
    void transfer_barrier()
    {
        dependency(primary, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
    }
    void layout(const Image &image, VkImageLayout from, VkImageLayout to)
    {
        DEVICE_FN(vkCmdPipelineBarrier);
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        const bool preinitialized = from == VK_IMAGE_LAYOUT_PREINITIALIZED;
        barrier.srcAccessMask = preinitialized ? VK_ACCESS_HOST_WRITE_BIT :
            VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.oldLayout = from;
        barrier.newLayout = to;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image.handle;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(primary, preinitialized ? VK_PIPELINE_STAGE_HOST_BIT :
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr,
            0, nullptr, 1, &barrier);
    }
    void begin()
    {
        DEVICE_FN(vkBeginCommandBuffer); DEVICE_FN(vkResetCommandBuffer);
        REQUIRE(vkResetCommandBuffer(primary, 0) == VK_SUCCESS);
        VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        REQUIRE(vkBeginCommandBuffer(primary, &info) == VK_SUCCESS);
        dependency(primary, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
    }
    void begin_secondary()
    {
        DEVICE_FN(vkBeginCommandBuffer); DEVICE_FN(vkResetCommandBuffer);
        REQUIRE(vkResetCommandBuffer(secondary, 0) == VK_SUCCESS);
        VkCommandBufferInheritanceInfo inheritance{
            VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
        VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        info.pInheritanceInfo = &inheritance;
        REQUIRE(vkBeginCommandBuffer(secondary, &info) == VK_SUCCESS);
    }
    void execute_secondary()
    {
        DEVICE_FN(vkCmdExecuteCommands);
        vkCmdExecuteCommands(primary, 1, &secondary);
    }
    VkResult finish()
    {
        DEVICE_FN(vkEndCommandBuffer);
        dependency(primary, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT | VK_ACCESS_HOST_WRITE_BIT);
        return vkEndCommandBuffer(primary);
    }
    bool submit(Arena &arena)
    {
        arena.seed();
        DEVICE_FN(vkQueueSubmit); DEVICE_FN(vkWaitForFences); DEVICE_FN(vkResetFences);
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.commandBufferCount = 1;
        info.pCommandBuffers = &primary;
        VkResult result = vkQueueSubmit(queue, 1, &info, fence);
        if (result == VK_SUCCESS)
            result = vkWaitForFences(device, 1, &fence, VK_TRUE, 30000000000ull);
        if (result != VK_SUCCESS) { std::printf("submit/wait result=%d\n", result); return false; }
        return vkResetFences(device, 1, &fence) == VK_SUCCESS;
    }
    bool run(Arena &arena, const char *label)
    {
        REQUIRE(finish() == VK_SUCCESS);
        if (!submit(arena)) return false;
        return arena.matches(label);
    }
    void destroy()
    {
        DEVICE_FN(vkDestroyCommandPool); DEVICE_FN(vkDestroyFence);
        vkDestroyFence(device, fence, nullptr);
        vkDestroyCommandPool(device, pool, pool_allocator);
    }
};

static void make_general(Commands &commands, Arena &arena)
{
    commands.begin();
    for (const Image &image : arena.images)
        commands.layout(image, VK_IMAGE_LAYOUT_PREINITIALIZED, VK_IMAGE_LAYOUT_GENERAL);
    REQUIRE(commands.run(arena, "preinitialized -> general"));
}

// ---- 2. the four KHR copies -----------------------------------------------
static VkBufferCopy2KHR buffer_region(VkDeviceSize source, VkDeviceSize destination,
    VkDeviceSize size)
{ return {VK_STRUCTURE_TYPE_BUFFER_COPY_2_KHR, nullptr, source, destination, size}; }

static void test_copy_buffer2()
{
    begin_section("copy-buffer2");
    open_device(all_extensions());
    DEVICE_FN(vkCmdCopyBuffer2KHR);
    REQUIRE(vkCmdCopyBuffer2KHR);
    Arena arena; arena.create();
    Commands commands; commands.create();
    const Buffer a = arena.buffer(1u << 20), b = arena.buffer(1u << 20), c = arena.buffer(300001);

    // Unaligned offsets and sizes around the 64/128-byte surface grid and the
    // 65280-byte packet limit, with gaps that must stay untouched.
    const VkDeviceSize sizes[] = {1, 2, 3, 4, 5, 63, 64, 65, 127, 128, 129, 192, 255, 4095,
        4096, 4097, 16320, 65279, 65280, 65281, 65472, 65536, 65537, 200000};
    std::vector<VkBufferCopy2KHR> regions;
    VkDeviceSize source = 1, destination = 3;
    for (const VkDeviceSize size : sizes) {
        regions.push_back(buffer_region(source, destination, size));
        source += size + 61;
        destination += size + 7;
    }
    commands.begin();
    {
        std::vector<VkBufferCopy2KHR> scratch = regions;
        VkCopyBufferInfo2KHR info{VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2_KHR, nullptr, a.handle,
            b.handle, static_cast<uint32_t>(scratch.size()), scratch.data()};
        vkCmdCopyBuffer2KHR(commands.primary, &info);
        // The application may reuse these structures once the call returns.
        std::memset(scratch.data(), 0xab, scratch.size() * sizeof(scratch[0]));
        std::memset(&info, 0xab, sizeof(info));
    }
    for (const auto &region : regions)
        arena.expect_copy(a.offset + region.srcOffset, b.offset + region.dstOffset,
            static_cast<size_t>(region.size));
    CHECK(commands.run(arena, "unaligned regions"));

    // A chain through three buffers in one submission, and a secondary.
    const VkBufferCopy2KHR first = buffer_region(7, 100003, 150001);
    const VkBufferCopy2KHR second = buffer_region(100003, 1, 150001);
    const VkBufferCopy2KHR third = buffer_region(100, 700001, 99999);
    commands.begin_secondary();
    {
        const VkCopyBufferInfo2KHR info{VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2_KHR, nullptr,
            c.handle, a.handle, 1, &third};
        vkCmdCopyBuffer2KHR(commands.secondary, &info);
        DEVICE_FN(vkEndCommandBuffer);
        REQUIRE(vkEndCommandBuffer(commands.secondary) == VK_SUCCESS);
    }
    commands.begin();
    {
        VkCopyBufferInfo2KHR info{VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2_KHR, nullptr, a.handle,
            b.handle, 1, &first};
        vkCmdCopyBuffer2KHR(commands.primary, &info);
        commands.transfer_barrier();
        info = {VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2_KHR, nullptr, b.handle, c.handle, 1,
            &second};
        vkCmdCopyBuffer2KHR(commands.primary, &info);
        commands.transfer_barrier();
        commands.execute_secondary();
    }
    arena.expect_copy(a.offset + 7, b.offset + 100003, 150001);
    arena.expect_copy(b.offset + 100003, c.offset + 1, 150001);
    // The third copy reads what the second wrote.
    arena.expect_copy(c.offset + 100, a.offset + 700001, 99999);
    CHECK(commands.run(arena, "chain and secondary"));

    // Disjoint ranges of one buffer.
    const VkBufferCopy2KHR self = buffer_region(5, 500007, 100001);
    commands.begin();
    const VkCopyBufferInfo2KHR self_info{VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2_KHR, nullptr,
        a.handle, a.handle, 1, &self};
    vkCmdCopyBuffer2KHR(commands.primary, &self_info);
    arena.expect_copy(a.offset + 5, a.offset + 500007, 100001);
    CHECK(commands.run(arena, "same buffer"));

    commands.destroy();
    arena.destroy();
    destroy_current_device();
    end_section("vkCmdCopyBuffer2KHR");
}

static VkBufferImageCopy2KHR image_region(VkDeviceSize offset, uint32_t row_length,
    uint32_t image_height, int32_t x, int32_t y, uint32_t width, uint32_t height)
{
    return {VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2_KHR, nullptr, offset, row_length,
        image_height, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {x, y, 0}, {width, height, 1}};
}

static void expect_buffer_to_image(Arena &arena, const Buffer &buffer, const Image &image,
    const VkBufferImageCopy2KHR &region)
{
    const size_t row = region.bufferRowLength ? region.bufferRowLength : region.imageExtent.width;
    for (uint32_t y = 0; y < region.imageExtent.height; ++y)
        arena.expect_copy(buffer.offset + region.bufferOffset + y * row,
            image.at(region.imageOffset.x, region.imageOffset.y + y), region.imageExtent.width);
}

static void expect_image_to_buffer(Arena &arena, const Image &image, const Buffer &buffer,
    const VkBufferImageCopy2KHR &region)
{
    const size_t row = region.bufferRowLength ? region.bufferRowLength : region.imageExtent.width;
    for (uint32_t y = 0; y < region.imageExtent.height; ++y)
        arena.expect_copy(image.at(region.imageOffset.x, region.imageOffset.y + y),
            buffer.offset + region.bufferOffset + y * row, region.imageExtent.width);
}

static VkImageCopy2KHR image_copy_region(int32_t sx, int32_t sy, int32_t dx, int32_t dy,
    uint32_t width, uint32_t height)
{
    return {VK_STRUCTURE_TYPE_IMAGE_COPY_2_KHR, nullptr,
        {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {sx, sy, 0},
        {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {dx, dy, 0}, {width, height, 1}};
}

static void expect_image_copy(Arena &arena, const Image &source, const Image &destination,
    const VkImageCopy2KHR &region)
{
    for (uint32_t y = 0; y < region.extent.height; ++y)
        arena.expect_copy(source.at(region.srcOffset.x, region.srcOffset.y + y),
            destination.at(region.dstOffset.x, region.dstOffset.y + y), region.extent.width);
}

static void test_image_copies2()
{
    begin_section("image-copies2");
    open_device(all_extensions());
    DEVICE_FN(vkCmdCopyBufferToImage2KHR); DEVICE_FN(vkCmdCopyImageToBuffer2KHR);
    DEVICE_FN(vkCmdCopyImage2KHR);
    REQUIRE(vkCmdCopyBufferToImage2KHR && vkCmdCopyImageToBuffer2KHR && vkCmdCopyImage2KHR);
    Arena arena; arena.create();
    const Buffer source = arena.buffer(200000), result = arena.buffer(200000);
    const Image wide = arena.image(VK_IMAGE_TYPE_2D, 257, 97);
    const Image other = arena.image(VK_IMAGE_TYPE_2D, 131, 71);
    const Image line = arena.image(VK_IMAGE_TYPE_1D, 4099, 1);
    Commands commands; commands.create();
    make_general(commands, arena);

    // Buffer to image: row length, image height, offsets, two regions, 1D.
    {
        std::vector<VkBufferImageCopy2KHR> regions{
            image_region(12, 300, 70, 3, 5, 251, 60),
            image_region(40000, 0, 0, 0, 66, 129, 31)};
        const VkBufferImageCopy2KHR line_region = image_region(60000, 0, 0, 1, 0, 4097, 1);
        commands.begin();
        commands.layout(wide, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        std::vector<VkBufferImageCopy2KHR> scratch = regions;
        VkCopyBufferToImageInfo2KHR info{VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2_KHR,
            nullptr, source.handle, wide.handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 2,
            scratch.data()};
        vkCmdCopyBufferToImage2KHR(commands.primary, &info);
        std::memset(scratch.data(), 0xab, scratch.size() * sizeof(scratch[0]));
        std::memset(&info, 0xab, sizeof(info));
        info = {VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2_KHR, nullptr, source.handle,
            line.handle, VK_IMAGE_LAYOUT_GENERAL, 1, &line_region};
        vkCmdCopyBufferToImage2KHR(commands.primary, &info);
        commands.layout(wide, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
        for (const auto &region : regions) expect_buffer_to_image(arena, source, wide, region);
        expect_buffer_to_image(arena, source, line, line_region);
        CHECK(commands.run(arena, "buffer to image"));
    }

    // Image to image, between two images and between disjoint parts of one.
    {
        const VkImageCopy2KHR across[2] = {image_copy_region(7, 9, 3, 1, 121, 40),
            image_copy_region(130, 50, 1, 45, 127, 25)};
        const VkImageCopy2KHR within = image_copy_region(2, 1, 129, 10, 120, 30);
        commands.begin();
        commands.layout(wide, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        commands.layout(other, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageCopy2KHR scratch[2] = {across[0], across[1]};
        VkCopyImageInfo2KHR info{VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2_KHR, nullptr, wide.handle,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, other.handle,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 2, scratch};
        vkCmdCopyImage2KHR(commands.primary, &info);
        std::memset(scratch, 0xab, sizeof(scratch));
        commands.layout(wide, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
        commands.layout(other, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
        commands.transfer_barrier();
        info = {VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2_KHR, nullptr, wide.handle,
            VK_IMAGE_LAYOUT_GENERAL, wide.handle, VK_IMAGE_LAYOUT_GENERAL, 1, &within};
        vkCmdCopyImage2KHR(commands.primary, &info);
        for (const auto &region : across) expect_image_copy(arena, wide, other, region);
        expect_image_copy(arena, wide, wide, within);
        CHECK(commands.run(arena, "image to image"));
    }

    // A secondary command buffer that holds only image copies.
    {
        const VkImageCopy2KHR region = image_copy_region(11, 3, 5, 7, 113, 29);
        commands.begin_secondary();
        const VkCopyImageInfo2KHR info{VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2_KHR, nullptr,
            wide.handle, VK_IMAGE_LAYOUT_GENERAL, other.handle, VK_IMAGE_LAYOUT_GENERAL, 1,
            &region};
        vkCmdCopyImage2KHR(commands.secondary, &info);
        DEVICE_FN(vkEndCommandBuffer);
        REQUIRE(vkEndCommandBuffer(commands.secondary) == VK_SUCCESS);
        commands.begin();
        commands.execute_secondary();
        expect_image_copy(arena, wide, other, region);
        CHECK(commands.run(arena, "secondary image copy"));
    }

    // Image to buffer, reading what earlier submissions wrote.
    {
        const VkBufferImageCopy2KHR regions[2] = {image_region(4, 140, 80, 1, 2, 127, 60),
            image_region(100000, 0, 0, 100, 20, 157, 55)};
        const VkBufferImageCopy2KHR from_other = image_region(150000, 135, 0, 0, 0, 131, 71);
        const VkBufferImageCopy2KHR from_line = image_region(180000, 0, 0, 0, 0, 4099, 1);
        commands.begin();
        commands.layout(wide, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkCopyImageToBufferInfo2KHR info{VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2_KHR,
            nullptr, wide.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, result.handle, 2,
            regions};
        vkCmdCopyImageToBuffer2KHR(commands.primary, &info);
        info = {VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2_KHR, nullptr, other.handle,
            VK_IMAGE_LAYOUT_GENERAL, result.handle, 1, &from_other};
        vkCmdCopyImageToBuffer2KHR(commands.primary, &info);
        info = {VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2_KHR, nullptr, line.handle,
            VK_IMAGE_LAYOUT_GENERAL, result.handle, 1, &from_line};
        vkCmdCopyImageToBuffer2KHR(commands.primary, &info);
        commands.layout(wide, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
        for (const auto &region : regions) expect_image_to_buffer(arena, wide, result, region);
        expect_image_to_buffer(arena, other, result, from_other);
        expect_image_to_buffer(arena, line, result, from_line);
        CHECK(commands.run(arena, "image to buffer"));
    }
    commands.destroy();
    arena.destroy();
    destroy_current_device();
    end_section("vkCmdCopyBufferToImage2KHR vkCmdCopyImage2KHR vkCmdCopyImageToBuffer2KHR");
}

// ---- the instance dependency --------------------------------------------------
// VK_KHR_copy_commands2 depends on the instance extension
// VK_KHR_get_physical_device_properties2 on this 1.0 device. An instance that
// did not enable it must not see the device extension: not in the count, not in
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
    // Core format features, the blit bits among them, need no instance
    // extension: both instances report the same.
    {
        const auto with_query = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
            gipa(instance, "vkGetPhysicalDeviceFormatProperties"));
        const auto without_query = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
            gipa(without, "vkGetPhysicalDeviceFormatProperties"));
        VkFormatProperties one{}, two{};
        with_query(physical, VK_FORMAT_R8_UNORM, &one);
        without_query(other, VK_FORMAT_R8_UNORM, &two);
        std::printf("R8 linear features with=0x%x without=0x%x\n", one.linearTilingFeatures,
            two.linearTilingFeatures);
        CHECK(one.linearTilingFeatures == two.linearTilingFeatures);
        CHECK(!!(two.linearTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) == has_graphics());
    }
    const auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(
        gipa(without, "vkDestroyInstance"));
    destroy(without, nullptr);
    end_section("device extensions that depend on VK_KHR_get_physical_device_properties2 "
        "are offered only to instances that enabled it");
}

// ---- pNext chains of the *2 copy structures ---------------------------------
// A layer may chain structures the driver does not know to any of these; the
// driver has to skip them, on the info structure and on every region.
struct foreign_node { VkStructureType sType; const void *pNext; uint32_t payload[8]; };
// Structure types that no Vulkan version or extension defines.
static foreign_node foreign(uint32_t number, const void *next)
{
    return {static_cast<VkStructureType>(0x7fff0100u + number), next,
        {number, number, number, number, number, number, number, number}};
}

enum class chain_place { info_only, later_regions, every_level };

struct chain_case_objects {
    Buffer source, destination;
    Image from, to;
};

// Records command `which` with three regions. `info_chain` and `region_chain`
// are what to put in the pNext of the info structure and of each region; when
// `apply` is set, the expected bytes are recorded in the arena instead.
static void chain_command(VkCommandBuffer buffer, int which, const chain_case_objects &o,
    const void *info_chain, const void *const region_chain[3], Arena *apply)
{
    if (which == 0) {
        VkBufferCopy2KHR regions[3] = {buffer_region(1, 3, 101), buffer_region(205, 307, 53),
            buffer_region(409, 511, 33)};
        if (apply) {
            for (const auto &r : regions)
                apply->expect_copy(o.source.offset + r.srcOffset,
                    o.destination.offset + r.dstOffset, static_cast<size_t>(r.size));
            return;
        }
        DEVICE_FN(vkCmdCopyBuffer2KHR);
        for (int i = 0; i < 3; ++i) regions[i].pNext = region_chain[i];
        const VkCopyBufferInfo2KHR info{VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2_KHR, info_chain,
            o.source.handle, o.destination.handle, 3, regions};
        vkCmdCopyBuffer2KHR(buffer, &info);
        return;
    }
    if (which == 1 || which == 2) {
        VkBufferImageCopy2KHR regions[3] = {image_region(4, 0, 0, 1, 0, 41, 3),
            image_region(1000, 47, 0, 60, 4, 37, 5), image_region(2000, 0, 0, 2, 11, 119, 2)};
        if (apply) {
            for (const auto &r : regions)
                if (which == 1) expect_buffer_to_image(*apply, o.source, o.to, r);
                else expect_image_to_buffer(*apply, o.from, o.destination, r);
            return;
        }
        for (int i = 0; i < 3; ++i) regions[i].pNext = region_chain[i];
        if (which == 1) {
            DEVICE_FN(vkCmdCopyBufferToImage2KHR);
            const VkCopyBufferToImageInfo2KHR info{
                VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2_KHR, info_chain, o.source.handle,
                o.to.handle, VK_IMAGE_LAYOUT_GENERAL, 3, regions};
            vkCmdCopyBufferToImage2KHR(buffer, &info);
        } else {
            DEVICE_FN(vkCmdCopyImageToBuffer2KHR);
            const VkCopyImageToBufferInfo2KHR info{
                VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2_KHR, info_chain, o.from.handle,
                VK_IMAGE_LAYOUT_GENERAL, o.destination.handle, 3, regions};
            vkCmdCopyImageToBuffer2KHR(buffer, &info);
        }
        return;
    }
    VkImageCopy2KHR regions[3] = {image_copy_region(1, 0, 3, 1, 41, 3),
        image_copy_region(50, 4, 61, 6, 37, 3), image_copy_region(0, 11, 5, 12, 117, 2)};
    if (apply) {
        for (const auto &r : regions) expect_image_copy(*apply, o.from, o.to, r);
        return;
    }
    DEVICE_FN(vkCmdCopyImage2KHR);
    for (int i = 0; i < 3; ++i) regions[i].pNext = region_chain[i];
    const VkCopyImageInfo2KHR info{VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2_KHR, info_chain,
        o.from.handle, VK_IMAGE_LAYOUT_GENERAL, o.to.handle, VK_IMAGE_LAYOUT_GENERAL, 3,
        regions};
    vkCmdCopyImage2KHR(buffer, &info);
}

static const char *const chain_command_names[4] = {"vkCmdCopyBuffer2KHR",
    "vkCmdCopyBufferToImage2KHR", "vkCmdCopyImageToBuffer2KHR", "vkCmdCopyImage2KHR"};

static void test_chains()
{
    begin_section("chains");
    open_device(all_extensions());
    Arena arena; arena.create();
    const chain_case_objects objects{arena.buffer(8192), arena.buffer(8192),
        arena.image(VK_IMAGE_TYPE_2D, 131, 17), arena.image(VK_IMAGE_TYPE_2D, 131, 17)};
    Commands commands; commands.create();
    make_general(commands, arena);
    for (int which = 0; which < 4; ++which)
        for (const chain_place place : {chain_place::info_only, chain_place::later_regions,
                 chain_place::every_level}) {
            // Two foreign structures, and a real one that does not belong here.
            const foreign_node last = foreign(1, nullptr);
            const VkMemoryBarrier inapplicable{VK_STRUCTURE_TYPE_MEMORY_BARRIER, &last, 0, 0};
            const foreign_node first = foreign(2, &inapplicable);
            const foreign_node alone = foreign(3, nullptr);
            const void *info_chain = place == chain_place::later_regions ? nullptr : &first;
            const void *region_chain[3] = {
                place == chain_place::every_level ? &alone : nullptr,
                place == chain_place::info_only ? nullptr : static_cast<const void *>(&first),
                place == chain_place::info_only ? nullptr : static_cast<const void *>(&alone)};
            commands.begin();
            chain_command(commands.primary, which, objects, info_chain, region_chain, nullptr);
            const VkResult ended = commands.finish();
            if (ended != VK_SUCCESS)
                std::printf("%s place=%d: a legal chain was refused, end=%d\n",
                    chain_command_names[which], static_cast<int>(place), ended);
            CHECK(ended == VK_SUCCESS);
            if (ended != VK_SUCCESS) continue;
            chain_command(commands.primary, which, objects, nullptr, region_chain, &arena);
            const bool matched = commands.submit(arena) && arena.matches("chained copy");
            if (!matched) std::printf("%s place=%d\n", chain_command_names[which],
                static_cast<int>(place));
            CHECK(matched);
        }
    commands.destroy();
    arena.destroy();
    destroy_current_device();
    end_section("the four *2KHR copies skip pNext chains on the info structure and every region");
}

// A looping chain is not a legal chain. Refusing it (and returning at all) is
// this driver's behaviour.
static void test_looping_chains(Arena &arena, Commands &commands,
    const chain_case_objects &objects)
{
    for (int which = 0; which < 4; ++which)
        for (const bool on_region : {false, true}) {
            foreign_node first = foreign(4, nullptr), second = foreign(5, &first);
            first.pNext = &second;
            const foreign_node head = foreign(6, &first);
            const void *region_chain[3] = {nullptr, on_region ? &head : nullptr, nullptr};
            commands.begin();
            chain_command(commands.primary, which, objects, on_region ? nullptr : &head,
                region_chain, nullptr);
            const VkResult ended = commands.finish();
            if (ended == VK_SUCCESS)
                std::printf("%s: a looping chain was recorded (on_region=%d)\n",
                    chain_command_names[which], on_region);
            ROBUST(ended != VK_SUCCESS);
        }
    // Nothing the refused commands named has changed.
    ROBUST(arena.matches("after looping chains"));
}

// ---- bufferOffset -----------------------------------------------------------
// For linear R8 the texel size is one byte, so on a queue with graphics or
// compute every offset is legal. A transfer-only queue needs a multiple of four.
// Uploads and downloads are checked separately, in both spellings.
static void test_offsets()
{
    begin_section("offsets");
    open_device(all_extensions());
    DEVICE_FN(vkCmdCopyBufferToImage2KHR); DEVICE_FN(vkCmdCopyImageToBuffer2KHR);
    DEVICE_FN(vkCmdCopyBufferToImage); DEVICE_FN(vkCmdCopyImageToBuffer);
    Arena arena; arena.create();
    const Buffer source = arena.buffer(200000), result = arena.buffer(200000);
    const Image small = arena.image(VK_IMAGE_TYPE_2D, 211, 9);
    const Image big = arena.image(VK_IMAGE_TYPE_2D, 70003, 2);
    Commands commands; commands.create();
    make_general(commands, arena);
    const std::vector<VkDeviceSize> offsets = clear_queue() ?
        std::vector<VkDeviceSize>{0, 1, 2, 3, 5, 13, 63, 65, 127, 129, 255, 4093} :
        std::vector<VkDeviceSize>{0, 4, 12, 60, 68, 124, 132, 256, 4092};
    unsigned refused = 0;
    const auto run = [&](const char *what, VkDeviceSize offset, auto record, auto expect) {
        commands.begin();
        record();
        const VkResult ended = commands.finish();
        if (ended != VK_SUCCESS && refused++ < 8)
            std::printf("%s bufferOffset=%llu refused, end=%d\n", what,
                static_cast<unsigned long long>(offset), ended);
        CHECK(ended == VK_SUCCESS);
        if (ended != VK_SUCCESS) return;
        expect();
        const bool matched = commands.submit(arena) && arena.matches(what);
        if (!matched) std::printf("%s bufferOffset=%llu\n", what,
            static_cast<unsigned long long>(offset));
        CHECK(matched);
    };
    for (const VkDeviceSize offset : offsets) {
        // An odd width and row length, away from the image's origin.
        const VkBufferImageCopy2KHR up = image_region(offset, 41, 0, 3, 2, 37, 5);
        const VkBufferImageCopy2KHR down = image_region(offset, 43, 0, 3, 2, 39, 5);
        const VkBufferImageCopy up_core{up.bufferOffset, up.bufferRowLength, 0,
            up.imageSubresource, up.imageOffset, up.imageExtent};
        const VkBufferImageCopy down_core{down.bufferOffset, down.bufferRowLength, 0,
            down.imageSubresource, down.imageOffset, down.imageExtent};
        run("vkCmdCopyBufferToImage2KHR", offset, [&] {
            const VkCopyBufferToImageInfo2KHR info{
                VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2_KHR, nullptr, source.handle,
                small.handle, VK_IMAGE_LAYOUT_GENERAL, 1, &up};
            vkCmdCopyBufferToImage2KHR(commands.primary, &info);
        }, [&] { expect_buffer_to_image(arena, source, small, up); });
        run("vkCmdCopyImageToBuffer2KHR", offset, [&] {
            const VkCopyImageToBufferInfo2KHR info{
                VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2_KHR, nullptr, small.handle,
                VK_IMAGE_LAYOUT_GENERAL, result.handle, 1, &down};
            vkCmdCopyImageToBuffer2KHR(commands.primary, &info);
        }, [&] { expect_image_to_buffer(arena, small, result, down); });
        run("vkCmdCopyBufferToImage", offset, [&] {
            vkCmdCopyBufferToImage(commands.primary, source.handle, small.handle,
                VK_IMAGE_LAYOUT_GENERAL, 1, &up_core);
        }, [&] { expect_buffer_to_image(arena, source, small, up); });
        run("vkCmdCopyImageToBuffer", offset, [&] {
            vkCmdCopyImageToBuffer(commands.primary, small.handle, VK_IMAGE_LAYOUT_GENERAL,
                result.handle, 1, &down_core);
        }, [&] { expect_image_to_buffer(arena, small, result, down); });
    }
    // Rows longer than one copy packet, from the last offset in the list.
    {
        const VkBufferImageCopy2KHR up = image_region(offsets.back(), 0, 0, 1, 0, 69999, 2);
        const VkBufferImageCopy2KHR down = image_region(offsets.back(), 70001, 0, 2, 0, 69998,
            2);
        run("long rows, upload", offsets.back(), [&] {
            const VkCopyBufferToImageInfo2KHR info{
                VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2_KHR, nullptr, source.handle,
                big.handle, VK_IMAGE_LAYOUT_GENERAL, 1, &up};
            vkCmdCopyBufferToImage2KHR(commands.primary, &info);
        }, [&] { expect_buffer_to_image(arena, source, big, up); });
        run("long rows, download", offsets.back(), [&] {
            const VkCopyImageToBufferInfo2KHR info{
                VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2_KHR, nullptr, big.handle,
                VK_IMAGE_LAYOUT_GENERAL, result.handle, 1, &down};
            vkCmdCopyImageToBuffer2KHR(commands.primary, &info);
        }, [&] { expect_image_to_buffer(arena, big, result, down); });
    }
    commands.destroy();
    arena.destroy();
    destroy_current_device();
    end_section(clear_queue() ?
        "buffer <-> image copies at every byte offset (queue with graphics or compute)" :
        "buffer <-> image copies at multiples of four (transfer-only queue)");
}

// On a transfer-only queue an offset that is no multiple of four is invalid
// usage; refusing it is this driver's behaviour.
static void test_transfer_queue_offsets_refused(Arena &arena, Commands &commands,
    const Buffer &buffer, const Image &image)
{
    DEVICE_FN(vkCmdCopyBufferToImage); DEVICE_FN(vkCmdCopyImageToBuffer);
    for (const VkDeviceSize offset : {VkDeviceSize{1}, VkDeviceSize{2}, VkDeviceSize{13}})
        for (const bool upload : {true, false}) {
            const VkBufferImageCopy region{offset, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                {0, 0, 0}, {8, 4, 1}};
            commands.begin();
            if (upload) vkCmdCopyBufferToImage(commands.primary, buffer.handle, image.handle,
                VK_IMAGE_LAYOUT_GENERAL, 1, &region);
            else vkCmdCopyImageToBuffer(commands.primary, image.handle,
                VK_IMAGE_LAYOUT_GENERAL, buffer.handle, 1, &region);
            const VkResult ended = commands.finish();
            if (ended == VK_SUCCESS)
                std::printf("transfer-only queue accepted offset %llu, upload=%d\n",
                    static_cast<unsigned long long>(offset), upload);
            ROBUST(ended != VK_SUCCESS);
        }
    ROBUST(arena.matches("after refused offsets"));
}

// ---- vkCmdBlitImage2KHR chains and empty boxes -------------------------------
static void test_blit_chains()
{
    begin_section("blit-chains");
    open_device(all_extensions());
    DEVICE_FN(vkCmdBlitImage2KHR); DEVICE_FN(vkCmdBlitImage);
    REQUIRE(vkCmdBlitImage2KHR && vkCmdBlitImage);
    Arena arena; arena.create();
    const Image from = arena.image(VK_IMAGE_TYPE_2D, 67, 11);
    const Image to = arena.image(VK_IMAGE_TYPE_2D, 131, 23);
    Commands commands; commands.create();
    make_general(commands, arena);
    const VkImageSubresourceLayers layers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    // Unscaled and mirrored boxes, so every expected texel is a plain copy.
    const auto expect_box = [&](int32_t sx, int32_t sy, int32_t dx, int32_t dy,
        uint32_t width, uint32_t height, bool mirrored) {
        for (uint32_t y = 0; y < height; ++y)
            for (uint32_t x = 0; x < width; ++x)
                arena.expect_copy(from.at(sx + (mirrored ? width - 1 - x : x), sy + y),
                    to.at(dx + x, dy + y), 1);
    };
    for (const chain_place place : {chain_place::info_only, chain_place::later_regions,
             chain_place::every_level}) {
        const foreign_node last = foreign(1, nullptr);
        const VkMemoryBarrier inapplicable{VK_STRUCTURE_TYPE_MEMORY_BARRIER, &last, 0, 0};
        const foreign_node first = foreign(2, &inapplicable);
        const foreign_node alone = foreign(3, nullptr);
        VkImageBlit2KHR regions[3]{};
        const int32_t boxes[3][4] = {{1, 0, 3, 1}, {20, 4, 71, 5}, {2, 7, 9, 15}};
        for (int i = 0; i < 3; ++i) {
            regions[i] = {VK_STRUCTURE_TYPE_IMAGE_BLIT_2_KHR, nullptr, layers,
                {{boxes[i][0], boxes[i][1], 0}, {boxes[i][0] + 41, boxes[i][1] + 3, 1}}, layers,
                {{boxes[i][2], boxes[i][3], 0}, {boxes[i][2] + 41, boxes[i][3] + 3, 1}}};
        }
        // The last region is mirrored horizontally.
        std::swap(regions[2].dstOffsets[0].x, regions[2].dstOffsets[1].x);
        regions[0].pNext = place == chain_place::every_level ? &alone : nullptr;
        regions[1].pNext = place == chain_place::info_only ? nullptr :
            static_cast<const void *>(&first);
        regions[2].pNext = place == chain_place::info_only ? nullptr :
            static_cast<const void *>(&alone);
        const VkBlitImageInfo2KHR info{VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2_KHR,
            place == chain_place::later_regions ? nullptr : &first, from.handle,
            VK_IMAGE_LAYOUT_GENERAL, to.handle, VK_IMAGE_LAYOUT_GENERAL, 3, regions,
            VK_FILTER_NEAREST};
        commands.begin();
        vkCmdBlitImage2KHR(commands.primary, &info);
        const VkResult ended = commands.finish();
        if (ended != VK_SUCCESS) std::printf("vkCmdBlitImage2KHR place=%d: a legal chain was "
            "refused, end=%d\n", static_cast<int>(place), ended);
        CHECK(ended == VK_SUCCESS);
        if (ended != VK_SUCCESS) continue;
        for (int i = 0; i < 3; ++i)
            expect_box(boxes[i][0], boxes[i][1], boxes[i][2], boxes[i][3], 41, 3, i == 2);
        CHECK(commands.submit(arena) && arena.matches("chained blit"));
    }
    // A box that reaches the far corner of both images.
    {
        const VkImageBlit corner{layers, {{26, 8, 0}, {67, 11, 1}}, layers,
            {{90, 20, 0}, {131, 23, 1}}};
        commands.begin();
        vkCmdBlitImage(commands.primary, from.handle, VK_IMAGE_LAYOUT_GENERAL, to.handle,
            VK_IMAGE_LAYOUT_GENERAL, 1, &corner, VK_FILTER_NEAREST);
        CHECK(commands.finish() == VK_SUCCESS);
        expect_box(26, 8, 90, 20, 41, 3, false);
        CHECK(commands.submit(arena) && arena.matches("corner box"));
    }
    commands.destroy();
    arena.destroy();
    destroy_current_device();
    end_section("vkCmdBlitImage2KHR skips pNext chains; boxes at the image edges");
}

// Looping chains (not legal) and empty destination boxes. Robustness: refusing
// the loops, and treating a box with no texels as nothing to write, are this
// driver's behaviour.
static void test_blit_robustness(Arena &arena, Commands &commands, const Image &from,
    const Image &to)
{
    DEVICE_FN(vkCmdBlitImage2KHR); DEVICE_FN(vkCmdBlitImage);
    const VkImageSubresourceLayers layers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    for (const bool on_region : {false, true}) {
        foreign_node first = foreign(4, nullptr), second = foreign(5, &first);
        first.pNext = &second;
        const foreign_node head = foreign(6, &first);
        VkImageBlit2KHR regions[2]{};
        for (int i = 0; i < 2; ++i)
            regions[i] = {VK_STRUCTURE_TYPE_IMAGE_BLIT_2_KHR, nullptr, layers,
                {{0, 4 * i, 0}, {8, 4 * i + 4, 1}}, layers,
                {{0, 4 * i, 0}, {8, 4 * i + 4, 1}}};
        regions[1].pNext = on_region ? &head : nullptr;
        const VkBlitImageInfo2KHR info{VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2_KHR,
            on_region ? nullptr : &head, from.handle, VK_IMAGE_LAYOUT_GENERAL, to.handle,
            VK_IMAGE_LAYOUT_GENERAL, 2, regions, VK_FILTER_NEAREST};
        commands.begin();
        vkCmdBlitImage2KHR(commands.primary, &info);
        ROBUST(commands.finish() != VK_SUCCESS);
    }
    // A box with no texels, beside one with texels, and alone.
    const VkImageBlit empty{layers, {{0, 0, 0}, {8, 4, 1}}, layers, {{3, 1, 0}, {3, 5, 1}}};
    for (const bool alone : {true, false}) {
        const VkImageBlit regions[2] = {empty, {layers, {{0, 0, 0}, {8, 4, 1}}, layers,
            {{16, 2, 0}, {24, 6, 1}}}};
        commands.begin();
        vkCmdBlitImage(commands.primary, from.handle, VK_IMAGE_LAYOUT_GENERAL, to.handle,
            VK_IMAGE_LAYOUT_GENERAL, alone ? 1u : 2u, regions, VK_FILTER_NEAREST);
        ROBUST(commands.finish() == VK_SUCCESS);
        if (!alone)
            for (uint32_t y = 0; y < 4; ++y)
                arena.expect_copy(from.at(0, y), to.at(16, 2 + y), 8);
        ROBUST(commands.submit(arena) && arena.matches("empty box"));
    }
}

// ---- 3. vkCmdClearColorImage ----------------------------------------------
static void expect_clear(Arena &arena, const Image &image, uint8_t value)
{
    for (uint32_t y = 0; y < image.height; ++y)
        for (uint32_t x = 0; x < image.width; ++x) arena.expect(image.at(x, y), value);
}
// The texels of a clear of `red`: clamped and scaled by 255. Where that is not a
// whole number, either neighbouring value is allowed.
static void expect_clear_unorm(Arena &arena, const Image &image, float red)
{
    const double scaled = (red < 0.0f ? 0.0 : red > 1.0f ? 1.0 : static_cast<double>(red)) *
        255.0;
    const uint8_t low = static_cast<uint8_t>(static_cast<int>(scaled));
    const uint8_t high = static_cast<uint8_t>(low + (scaled > low ? 1 : 0));
    for (uint32_t y = 0; y < image.height; ++y)
        for (uint32_t x = 0; x < image.width; ++x)
            arena.expect_either(image.at(x, y), low, high);
}

static void test_clear_color_image()
{
    begin_section("clear-color-image");
    open_device({VK_KHR_MAINTENANCE1_EXTENSION_NAME});
    DEVICE_FN(vkCmdClearColorImage); DEVICE_FN(vkCmdCopyImageToBuffer);
    DEVICE_FN(vkCmdCopyBufferToImage);
    INSTANCE_FN(vkGetPhysicalDeviceFormatProperties);
    REQUIRE(vkCmdClearColorImage);
    VkFormatProperties format{};
    vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R8_UNORM, &format);
    REQUIRE(format.linearTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_DST_BIT);

    Arena arena; arena.create();
    const Buffer readback = arena.buffer(4096);
    // A guard image on each side of the cleared ones, one wider than a packet.
    const Image before = arena.image(VK_IMAGE_TYPE_2D, 97, 11);
    const Image small = arena.image(VK_IMAGE_TYPE_2D, 37, 19);
    const Image tall = arena.image(VK_IMAGE_TYPE_2D, 4, 256);
    const Image big = arena.image(VK_IMAGE_TYPE_2D, 70001, 3);
    const Image line = arena.image(VK_IMAGE_TYPE_1D, 301, 1);
    const Image after = arena.image(VK_IMAGE_TYPE_2D, 97, 11);
    (void)before; (void)after;
    Commands commands; commands.create();
    make_general(commands, arena);

    const VkImageSubresourceRange one{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    const VkImageSubresourceRange remaining{VK_IMAGE_ASPECT_COLOR_BIT, 0,
        VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};

    // UNORM conversion: clamped, scaled by 255, taken from the red component.
    // 0, 1 and the values that clamp to them have one result; the others have
    // two permitted neighbours.
    const float infinity = std::numeric_limits<float>::infinity();
    const float values[] = {0.0f, 1.0f, -2.5f, 7.0f, 1.0f / 255.0f, 127.0f / 255.0f,
        0.5f, 0.25f, 200.0f / 255.0f, 254.0f / 255.0f, infinity, -infinity};
    for (const float red : values) {
        const Image *targets[] = {&small, &line};
        commands.begin();
        for (const Image *target : targets) {
            const VkClearColorValue color{{red, 0.25f, 0.5f, 0.75f}};
            vkCmdClearColorImage(commands.primary, target->handle, VK_IMAGE_LAYOUT_GENERAL,
                &color, 1, &one);
            expect_clear_unorm(arena, *target, red);
        }
        const bool matched = commands.run(arena, "conversion");
        if (!matched) std::printf("clear value %f\n", red);
        CHECK(matched);
    }

    // TRANSFER_DST_OPTIMAL, REMAINING counts, large and tall images; the color
    // and the range are read while recording. The image has one subresource, so
    // an array of ranges could not be told apart from its first element.
    {
        commands.begin();
        const Image *targets[] = {&big, &tall};
        const uint8_t expected[] = {255, 0};
        for (int i = 0; i < 2; ++i) {
            commands.layout(*targets[i], VK_IMAGE_LAYOUT_GENERAL,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkClearColorValue color{{expected[i] ? 1.0f : 0.0f, 0.5f, 0.5f, 0.5f}};
            VkImageSubresourceRange range = remaining;
            vkCmdClearColorImage(commands.primary, targets[i]->handle,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &range);
            std::memset(&color, 0xab, sizeof(color));
            std::memset(&range, 0xab, sizeof(range));
            commands.layout(*targets[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_GENERAL);
            expect_clear(arena, *targets[i], expected[i]);
        }
        CHECK(commands.run(arena, "transfer-dst layout"));
    }

    // Ordering inside one submission: a later clear wins, a later transfer
    // reads the cleared texels, and a clear replaces an earlier copy.
    {
        const VkBufferImageCopy read{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            {0, 0, 0}, {37, 19, 1}};
        commands.begin();
        const VkBufferImageCopy upload{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            {0, 0, 0}, {301, 1, 1}};
        vkCmdCopyBufferToImage(commands.primary, readback.handle, line.handle,
            VK_IMAGE_LAYOUT_GENERAL, 1, &upload);
        commands.transfer_barrier();
        const VkClearColorValue first{{1.0f, 0, 0, 0}};
        const VkClearColorValue second{{0.0f, 0, 0, 0}};
        vkCmdClearColorImage(commands.primary, small.handle, VK_IMAGE_LAYOUT_GENERAL,
            &first, 1, &one);
        commands.transfer_barrier();
        vkCmdClearColorImage(commands.primary, small.handle, VK_IMAGE_LAYOUT_GENERAL,
            &second, 1, &one);
        vkCmdClearColorImage(commands.primary, line.handle, VK_IMAGE_LAYOUT_GENERAL,
            &first, 1, &one);
        commands.transfer_barrier();
        vkCmdCopyImageToBuffer(commands.primary, small.handle, VK_IMAGE_LAYOUT_GENERAL,
            readback.handle, 1, &read);
        expect_clear(arena, small, 0);
        expect_clear(arena, line, 255);
        for (size_t i = 0; i < 37 * 19; ++i) arena.expect(readback.offset + i, 0);
        CHECK(commands.run(arena, "ordering"));
    }

    // A clear recorded in a secondary command buffer.
    {
        commands.begin_secondary();
        const VkClearColorValue color{{77.0f / 255.0f, 0, 0, 0}};
        vkCmdClearColorImage(commands.secondary, tall.handle, VK_IMAGE_LAYOUT_GENERAL,
            &color, 1, &one);
        DEVICE_FN(vkEndCommandBuffer);
        REQUIRE(vkEndCommandBuffer(commands.secondary) == VK_SUCCESS);
        commands.begin();
        commands.execute_secondary();
        expect_clear_unorm(arena, tall, 77.0f / 255.0f);
        CHECK(commands.run(arena, "secondary"));
    }
    commands.destroy();
    arena.destroy();
    destroy_current_device();
    end_section("vkCmdClearColorImage (linear R8_UNORM, graphics or compute queue)");
}

// ---- vkCmdBlitImage -------------------------------------------------------
static VkImageBlit blit_region(int32_t sx0, int32_t sy0, int32_t sx1, int32_t sy1,
    int32_t dx0, int32_t dy0, int32_t dx1, int32_t dy1)
{
    const VkImageSubresourceLayers layers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    return {layers, {{sx0, sy0, 0}, {sx1, sy1, 1}}, layers, {{dx0, dy0, 0}, {dx1, dy1, 1}}};
}

// The specification's nearest-filter rule: the destination texel centre is mapped
// to u = src0 + (x + 1/2 - dst0) * scale and the texel is floor(u). A region where
// u falls on a texel boundary would allow either neighbour, so the test refuses
// to use one.
static int blit_texel(int at, int s0, int s1, int d0, int d1)
{
    const long long twice = (2ll * (at - d0) + 1) * (s1 - s0);
    if (twice % (2ll * (d1 - d0)) == 0) {
        std::printf("FATAL test error: texel boundary in %d..%d -> %d..%d\n", s0, s1, d0, d1);
        std::exit(1);
    }
    return static_cast<int>(std::floor(s0 + (at + 0.5 - d0) *
        static_cast<double>(s1 - s0) / (d1 - d0)));
}

static void expect_blit(Arena &arena, const Image &source, const Image &destination,
    const VkImageBlit &region)
{
    const VkOffset3D &s0 = region.srcOffsets[0], &s1 = region.srcOffsets[1];
    const VkOffset3D &d0 = region.dstOffsets[0], &d1 = region.dstOffsets[1];
    for (int y = d0.y < d1.y ? d0.y : d1.y; y < (d0.y < d1.y ? d1.y : d0.y); ++y)
        for (int x = d0.x < d1.x ? d0.x : d1.x; x < (d0.x < d1.x ? d1.x : d0.x); ++x)
            arena.expect_copy(source.at(blit_texel(x, s0.x, s1.x, d0.x, d1.x),
                blit_texel(y, s0.y, s1.y, d0.y, d1.y)), destination.at(x, y), 1);
}

static void test_blit()
{
    begin_section("blit");
    open_device({VK_KHR_MAINTENANCE1_EXTENSION_NAME});
    DEVICE_FN(vkCmdBlitImage); DEVICE_FN(vkCmdCopyBufferToImage);
    INSTANCE_FN(vkGetPhysicalDeviceFormatProperties);
    REQUIRE(vkCmdBlitImage);
    VkFormatProperties format{};
    vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R8_UNORM, &format);
    const VkFormatFeatureFlags needed =
        VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
    REQUIRE((format.linearTilingFeatures & needed) == needed);

    Arena arena; arena.create();
    const Buffer upload = arena.buffer(37 * 19);
    const Image before = arena.image(VK_IMAGE_TYPE_2D, 101, 7);
    const Image source = arena.image(VK_IMAGE_TYPE_2D, 37, 19);
    const Image middle = arena.image(VK_IMAGE_TYPE_2D, 101, 61);
    const Image out = arena.image(VK_IMAGE_TYPE_2D, 101, 61);
    const Image line = arena.image(VK_IMAGE_TYPE_1D, 33, 1);
    const Image long_line = arena.image(VK_IMAGE_TYPE_1D, 97, 1);
    const Image wide = arena.image(VK_IMAGE_TYPE_2D, 70001, 3);
    const Image wide_out = arena.image(VK_IMAGE_TYPE_2D, 70001, 3);
    const Image after = arena.image(VK_IMAGE_TYPE_2D, 101, 7);
    (void)before; (void)after;
    Commands commands; commands.create();
    make_general(commands, arena);

    const auto blit = [&](VkCommandBuffer cb, const Image &from, const Image &to,
        const std::vector<VkImageBlit> &regions, VkImageLayout from_layout,
        VkImageLayout to_layout) {
        std::vector<VkImageBlit> scratch = regions;
        vkCmdBlitImage(cb, from.handle, from_layout, to.handle, to_layout,
            static_cast<uint32_t>(scratch.size()), scratch.data(), VK_FILTER_NEAREST);
        // The application may reuse the array once the call returns.
        std::memset(scratch.data(), 0xab, scratch.size() * sizeof(scratch[0]));
    };
    const auto blit_general = [&](const Image &from, const Image &to,
        const std::vector<VkImageBlit> &regions, const char *label) {
        commands.begin();
        blit(commands.primary, from, to, regions, VK_IMAGE_LAYOUT_GENERAL,
            VK_IMAGE_LAYOUT_GENERAL);
        for (const auto &region : regions) expect_blit(arena, from, to, region);
        CHECK(commands.run(arena, label));
    };

    // Several regions in one command: unscaled with offsets, enlarged, shrunk.
    blit_general(source, middle, {blit_region(3, 2, 20, 13, 50, 30, 67, 41),
        blit_region(0, 0, 7, 5, 1, 1, 24, 18),
        blit_region(0, 0, 35, 19, 60, 1, 71, 8)}, "unscaled, enlarged, shrunk");
    // Mirrored by the destination offsets, by the source offsets, by both, and
    // one texel spread over a rectangle.
    blit_general(source, out, {blit_region(0, 0, 7, 5, 24, 1, 1, 18),
        blit_region(0, 19, 35, 0, 30, 1, 41, 8),
        blit_region(20, 13, 3, 2, 80, 50, 60, 25),
        blit_region(36, 18, 37, 19, 90, 1, 99, 10)}, "mirrored");
    // 1D: enlarged, and mirrored next to it.
    blit_general(line, long_line, {blit_region(0, 0, 33, 1, 0, 0, 50, 1),
        blit_region(33, 0, 0, 1, 50, 0, 97, 1)}, "1D");
    // Rows longer than one copy packet, mirrored.
    blit_general(wide, wide_out, {blit_region(0, 0, 70001, 3, 70001, 0, 0, 3)}, "wide rows");
    // Disjoint regions of one image.
    blit_general(middle, middle, {blit_region(0, 0, 37, 19, 40, 30, 95, 61)}, "one image");

    // A blit reads what earlier commands of the same submission wrote: a copy,
    // then a blit of it, in the transfer layouts.
    {
        const VkBufferImageCopy copy{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            {0, 0, 0}, {37, 19, 1}};
        const VkImageBlit first = blit_region(0, 0, 37, 19, 0, 0, 101, 61);
        const VkImageBlit second = blit_region(0, 0, 101, 61, 101, 61, 0, 0);
        commands.begin();
        vkCmdCopyBufferToImage(commands.primary, upload.handle, source.handle,
            VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
        commands.layout(source, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        commands.layout(middle, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        blit(commands.primary, source, middle, {first},
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        commands.layout(middle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        commands.layout(out, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        blit(commands.primary, middle, out, {second},
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        commands.layout(source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
        commands.layout(middle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
        commands.layout(out, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
        for (uint32_t y = 0; y < 19; ++y)
            arena.expect_copy(upload.offset + y * 37, source.at(0, y), 37);
        expect_blit(arena, source, middle, first);
        expect_blit(arena, middle, out, second);
        CHECK(commands.run(arena, "copy, blit, blit"));
    }

    // A secondary command buffer, submitted twice: the second run reads the
    // source as it is then.
    {
        const VkImageBlit region = blit_region(1, 1, 36, 18, 2, 3, 99, 58);
        commands.begin_secondary();
        blit(commands.secondary, source, out, {region}, VK_IMAGE_LAYOUT_GENERAL,
            VK_IMAGE_LAYOUT_GENERAL);
        DEVICE_FN(vkEndCommandBuffer);
        REQUIRE(vkEndCommandBuffer(commands.secondary) == VK_SUCCESS);
        commands.begin();
        commands.execute_secondary();
        REQUIRE(commands.finish() == VK_SUCCESS);
        for (int pass = 0; pass < 2; ++pass) {
            for (uint32_t y = 0; y < 19; ++y)
                for (uint32_t x = 0; x < 37; ++x) {
                    const size_t at = source.at(x, y);
                    arena.model[at] = next_byte();
                    arena.mapped[at] = arena.model[at];
                }
            arena.flush();
            expect_blit(arena, source, out, region);
            CHECK(commands.submit(arena) && arena.matches("secondary, submitted twice"));
        }
    }
    commands.destroy();
    arena.destroy();
    destroy_current_device();
    end_section("vkCmdBlitImage (linear R8_UNORM, nearest, graphics queue)");

    // The VK_KHR_copy_commands2 form.
    begin_section("blit2");
    open_device(all_extensions());
    {
        DEVICE_FN(vkCmdBlitImage2KHR);
        REQUIRE(vkCmdBlitImage2KHR);
        Arena second; second.create();
        const Image from = second.image(VK_IMAGE_TYPE_2D, 37, 19);
        const Image to = second.image(VK_IMAGE_TYPE_2D, 101, 61);
        Commands recording; recording.create();
        make_general(recording, second);
        const VkImageBlit plain[2] = {blit_region(0, 0, 37, 19, 0, 0, 51, 61),
            blit_region(35, 19, 0, 0, 101, 40, 52, 3)};
        VkImageBlit2KHR regions[2];
        for (int i = 0; i < 2; ++i)
            regions[i] = {VK_STRUCTURE_TYPE_IMAGE_BLIT_2_KHR, nullptr, plain[i].srcSubresource,
                {plain[i].srcOffsets[0], plain[i].srcOffsets[1]}, plain[i].dstSubresource,
                {plain[i].dstOffsets[0], plain[i].dstOffsets[1]}};
        VkBlitImageInfo2KHR info{VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2_KHR, nullptr, from.handle,
            VK_IMAGE_LAYOUT_GENERAL, to.handle, VK_IMAGE_LAYOUT_GENERAL, 2, regions,
            VK_FILTER_NEAREST};
        recording.begin();
        vkCmdBlitImage2KHR(recording.primary, &info);
        std::memset(regions, 0xab, sizeof(regions));
        std::memset(&info, 0xab, sizeof(info));
        for (const auto &region : plain) expect_blit(second, from, to, region);
        CHECK(recording.run(second, "blit2"));
        recording.destroy();
        second.destroy();
    }
    destroy_current_device();
    end_section("vkCmdBlitImage2KHR");
}

// ---- 4. allocation failure while recording ---------------------------------
// Every command pool allocation a command makes is failed in turn. Driver
// behaviour, counted with the robustness checks: the command buffer reports
// VK_ERROR_OUT_OF_HOST_MEMORY (Vulkan would also let recording succeed).
// Counted as valid-usage checks: recording works again afterwards, without leaks.
static void test_recording_allocation_failure()
{
    begin_section("recording-allocation-failure");
    open_device(all_extensions());
    DEVICE_FN(vkCmdCopyBuffer2KHR); DEVICE_FN(vkCmdCopyBufferToImage2KHR);
    DEVICE_FN(vkCmdCopyImageToBuffer2KHR); DEVICE_FN(vkCmdCopyImage2KHR);
    DEVICE_FN(vkCmdClearColorImage);
    DEVICE_FN(vkCmdBlitImage); DEVICE_FN(vkCmdBlitImage2KHR);
    DEVICE_FN(vkBeginCommandBuffer); DEVICE_FN(vkEndCommandBuffer);
    DEVICE_FN(vkResetCommandBuffer);
    Arena arena; arena.create();
    const Buffer source = arena.buffer(65536), destination = arena.buffer(65536);
    const Image a = arena.image(VK_IMAGE_TYPE_2D, 64, 16);
    const Image b = arena.image(VK_IMAGE_TYPE_2D, 64, 16);
    allocation_counter counter;
    const VkAllocationCallbacks allocator{&counter, counted_allocate, counted_reallocate,
        counted_free, nullptr, nullptr};
    Commands commands; commands.create(&allocator);

    const VkBufferCopy2KHR buffers = buffer_region(0, 0, 256);
    const VkBufferImageCopy2KHR texels = image_region(0, 0, 0, 0, 0, 64, 16);
    const VkImageCopy2KHR images = image_copy_region(0, 0, 0, 0, 64, 16);
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    const VkClearColorValue color{{0.5f, 0, 0, 0}};
    const VkImageBlit scaled = blit_region(0, 0, 64, 16, 0, 0, 64, 16);
    // The clear needs a graphics or compute queue, the blits a graphics queue.
    const int commands_under_test = has_graphics() ? 7 :
        clear_queue() ? 5 : 4;
    for (int which = 0; which < commands_under_test; ++which) {
        unsigned failed_points = 0;
        bool succeeded = false;
        for (int point = 0; point < 8 && !succeeded; ++point) {
            REQUIRE(vkResetCommandBuffer(commands.primary, 0) == VK_SUCCESS);
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            REQUIRE(vkBeginCommandBuffer(commands.primary, &begin) == VK_SUCCESS);
            const unsigned failed_before = counter.failed;
            counter.fail_after = point;
            if (which == 0) {
                const VkCopyBufferInfo2KHR info{VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2_KHR,
                    nullptr, source.handle, destination.handle, 1, &buffers};
                vkCmdCopyBuffer2KHR(commands.primary, &info);
            } else if (which == 1) {
                const VkCopyBufferToImageInfo2KHR info{
                    VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2_KHR, nullptr, source.handle,
                    a.handle, VK_IMAGE_LAYOUT_GENERAL, 1, &texels};
                vkCmdCopyBufferToImage2KHR(commands.primary, &info);
            } else if (which == 2) {
                const VkCopyImageToBufferInfo2KHR info{
                    VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2_KHR, nullptr, a.handle,
                    VK_IMAGE_LAYOUT_GENERAL, destination.handle, 1, &texels};
                vkCmdCopyImageToBuffer2KHR(commands.primary, &info);
            } else if (which == 3) {
                const VkCopyImageInfo2KHR info{VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2_KHR,
                    nullptr, a.handle, VK_IMAGE_LAYOUT_GENERAL, b.handle,
                    VK_IMAGE_LAYOUT_GENERAL, 1, &images};
                vkCmdCopyImage2KHR(commands.primary, &info);
            } else if (which == 4) {
                vkCmdClearColorImage(commands.primary, a.handle, VK_IMAGE_LAYOUT_GENERAL,
                    &color, 1, &range);
            } else if (which == 5) {
                vkCmdBlitImage(commands.primary, a.handle, VK_IMAGE_LAYOUT_GENERAL, b.handle,
                    VK_IMAGE_LAYOUT_GENERAL, 1, &scaled, VK_FILTER_NEAREST);
            } else {
                const VkImageBlit2KHR region{VK_STRUCTURE_TYPE_IMAGE_BLIT_2_KHR, nullptr,
                    scaled.srcSubresource, {scaled.srcOffsets[0], scaled.srcOffsets[1]},
                    scaled.dstSubresource, {scaled.dstOffsets[0], scaled.dstOffsets[1]}};
                const VkBlitImageInfo2KHR info{VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2_KHR,
                    nullptr, a.handle, VK_IMAGE_LAYOUT_GENERAL, b.handle,
                    VK_IMAGE_LAYOUT_GENERAL, 1, &region, VK_FILTER_NEAREST};
                vkCmdBlitImage2KHR(commands.primary, &info);
            }
            counter.fail_after = -1;
            const bool failed = counter.failed != failed_before;
            const VkResult result = vkEndCommandBuffer(commands.primary);
            if (failed) {
                ++failed_points;
                if (result != VK_ERROR_OUT_OF_HOST_MEMORY)
                    std::printf("command %d allocation %d: end=%d\n", which, point, result);
                ROBUST(result == VK_ERROR_OUT_OF_HOST_MEMORY);
            } else {
                CHECK(result == VK_SUCCESS);
                succeeded = result == VK_SUCCESS;
            }
        }
        CHECK(succeeded);
        ROBUST(failed_points >= 1);
        std::printf("command %d: %u failing allocation points\n", which, failed_points);
    }
    commands.destroy();
    CHECK(counter.live == 0);
    arena.destroy();
    destroy_current_device();
    end_section("*2KHR copies, clear and blits report VK_ERROR_OUT_OF_HOST_MEMORY and release everything");
}

// ---- robustness: invalid calls ----------------------------------------------
// A command buffer that names a destroyed object must not run, even when a new
// object has since taken the old one's address. The caller destroys the first
// object after recording and creates the second through the same allocator.
static bool submit_is_refused(Commands &commands)
{
    DEVICE_FN(vkQueueSubmit);
    VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    info.commandBufferCount = 1;
    info.pCommandBuffers = &commands.primary;
    const VkResult result = vkQueueSubmit(queue, 1, &info, VK_NULL_HANDLE);
    if (result == VK_SUCCESS) {
        std::puts("a command buffer naming a destroyed object ran");
        DEVICE_FN(vkQueueWaitIdle);
        if (vkQueueWaitIdle) vkQueueWaitIdle(queue);
    }
    return result != VK_SUCCESS;
}

static void test_recycled_objects(Arena &arena, Commands &commands, const Buffer &source)
{
    DEVICE_FN(vkCreateBuffer); DEVICE_FN(vkDestroyBuffer); DEVICE_FN(vkBindBufferMemory);
    DEVICE_FN(vkCreateImage); DEVICE_FN(vkDestroyImage); DEVICE_FN(vkBindImageMemory);
    DEVICE_FN(vkGetBufferMemoryRequirements); DEVICE_FN(vkGetImageMemoryRequirements);
    DEVICE_FN(vkCmdCopyBuffer); DEVICE_FN(vkCmdFillBuffer); DEVICE_FN(vkCmdUpdateBuffer);
    DEVICE_FN(vkCmdCopyBufferToImage); DEVICE_FN(vkCmdCopyImage);
    DEVICE_FN(vkCmdClearColorImage);
    recycler state;
    const VkAllocationCallbacks allocator{&state, recycled_allocate, recycled_reallocate,
        recycled_free, nullptr, nullptr};

    VkBufferCreateInfo buffer_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer_info.size = 4096;
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkMemoryRequirements requirements{};
    VkBuffer probe = VK_NULL_HANDLE;
    REQUIRE(vkCreateBuffer(device, &buffer_info, nullptr, &probe) == VK_SUCCESS);
    vkGetBufferMemoryRequirements(device, probe, &requirements);
    vkDestroyBuffer(device, probe, nullptr);
    const size_t first_place = arena.take(requirements), second_place = arena.take(requirements);
    const uint32_t word = 0x5a5a5a5au;
    for (int which = 0; which < 3; ++which) {
        const char *const labels[] = {"buffer copy", "buffer fill", "buffer update"};
        VkBuffer old = VK_NULL_HANDLE, fresh = VK_NULL_HANDLE;
        REQUIRE(vkCreateBuffer(device, &buffer_info, &allocator, &old) == VK_SUCCESS);
        REQUIRE(vkBindBufferMemory(device, old, arena.memory, first_place) == VK_SUCCESS);
        commands.begin();
        const VkBufferCopy region{0, 0, 256};
        if (which == 0) vkCmdCopyBuffer(commands.primary, source.handle, old, 1, &region);
        else if (which == 1) vkCmdFillBuffer(commands.primary, old, 0, 256, word);
        else vkCmdUpdateBuffer(commands.primary, old, 0, sizeof(word), &word);
        REQUIRE(commands.finish() == VK_SUCCESS);
        vkDestroyBuffer(device, old, &allocator);
        REQUIRE(vkCreateBuffer(device, &buffer_info, &allocator, &fresh) == VK_SUCCESS);
        REQUIRE(vkBindBufferMemory(device, fresh, arena.memory, second_place) == VK_SUCCESS);
        std::printf("recycled %s: same address=%d\n", labels[which], fresh == old);
        ROBUST(fresh == old);
        ROBUST(submit_is_refused(commands));
        vkDestroyBuffer(device, fresh, &allocator);
    }
    ROBUST(arena.matches("after recycled buffers"));

    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = VK_FORMAT_R8_UNORM;
    image_info.extent = {32, 8, 1};
    image_info.mipLevels = image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_LINEAR;
    image_info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    image_info.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
    VkImage image_probe = VK_NULL_HANDLE;
    REQUIRE(vkCreateImage(device, &image_info, nullptr, &image_probe) == VK_SUCCESS);
    vkGetImageMemoryRequirements(device, image_probe, &requirements);
    vkDestroyImage(device, image_probe, nullptr);
    const size_t old_place = arena.take(requirements), new_place = arena.take(requirements);
    const Image other = arena.images.front();
    Commands transition; transition.create();
    const int image_cases = has_graphics() ? 4 : clear_queue() ? 3 : 2;
    DEVICE_FN(vkCmdBlitImage);
    for (int which = 0; which < image_cases; ++which) {
        const char *const labels[] = {"buffer to image", "image copy", "clear", "blit"};
        VkImage old = VK_NULL_HANDLE, fresh = VK_NULL_HANDLE;
        auto general = [&](VkImage image) {
            Image named{image, 0, 0, 0, 32, 8};
            transition.begin();
            transition.layout(named, VK_IMAGE_LAYOUT_PREINITIALIZED, VK_IMAGE_LAYOUT_GENERAL);
            REQUIRE(transition.finish() == VK_SUCCESS);
            REQUIRE(transition.submit(arena));
        };
        REQUIRE(vkCreateImage(device, &image_info, &allocator, &old) == VK_SUCCESS);
        REQUIRE(vkBindImageMemory(device, old, arena.memory, old_place) == VK_SUCCESS);
        general(old);
        commands.begin();
        const VkImageSubresourceLayers layers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        if (which == 0) {
            const VkBufferImageCopy region{0, 0, 0, layers, {0, 0, 0}, {32, 8, 1}};
            vkCmdCopyBufferToImage(commands.primary, source.handle, old,
                VK_IMAGE_LAYOUT_GENERAL, 1, &region);
        } else if (which == 1) {
            const VkImageCopy region{layers, {0, 0, 0}, layers, {0, 0, 0}, {32, 8, 1}};
            vkCmdCopyImage(commands.primary, other.handle, VK_IMAGE_LAYOUT_GENERAL, old,
                VK_IMAGE_LAYOUT_GENERAL, 1, &region);
        } else if (which == 3) {
            const VkImageBlit region{layers, {{0, 0, 0}, {32, 8, 1}}, layers,
                {{32, 0, 0}, {0, 8, 1}}};
            vkCmdBlitImage(commands.primary, other.handle, VK_IMAGE_LAYOUT_GENERAL, old,
                VK_IMAGE_LAYOUT_GENERAL, 1, &region, VK_FILTER_NEAREST);
        } else {
            const VkClearColorValue color{{1.0f, 0, 0, 0}};
            const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdClearColorImage(commands.primary, old, VK_IMAGE_LAYOUT_GENERAL, &color, 1,
                &range);
        }
        REQUIRE(commands.finish() == VK_SUCCESS);
        vkDestroyImage(device, old, &allocator);
        REQUIRE(vkCreateImage(device, &image_info, &allocator, &fresh) == VK_SUCCESS);
        REQUIRE(vkBindImageMemory(device, fresh, arena.memory, new_place) == VK_SUCCESS);
        // The new image is in the layout the old record expects.
        general(fresh);
        std::printf("recycled %s: same address=%d\n", labels[which], fresh == old);
        ROBUST(fresh == old);
        ROBUST(submit_is_refused(commands));
        vkDestroyImage(device, fresh, &allocator);
    }
    // The memory of the replacement images keeps what the host put there.
    ROBUST(arena.matches("after recycled images"));
    // The queue still works.
    commands.begin();
    ROBUST(commands.run(arena, "after the refused submissions"));
    transition.destroy();
    release_recycler(state);
}
template <typename Record>
static void expect_refused(Commands &commands, const char *label, Record record)
{
    DEVICE_FN(vkEndCommandBuffer);
    commands.begin();
    record(commands.primary);
    const VkResult result = vkEndCommandBuffer(commands.primary);
    if (result == VK_SUCCESS) std::printf("invalid %s was recorded\n", label);
    ROBUST(result != VK_SUCCESS);
    // The command buffer is usable again.
    commands.begin();
    ROBUST(commands.finish() == VK_SUCCESS);
}

static void test_robustness()
{
    begin_section("robustness");
    open_device(all_extensions());
    DEVICE_FN(vkCmdClearColorImage); DEVICE_FN(vkCmdBlitImage); DEVICE_FN(vkCmdResolveImage);
    DEVICE_FN(vkCmdCopyQueryPoolResults); DEVICE_FN(vkQueueBindSparse);
    DEVICE_FN(vkGetFenceStatus);
    REQUIRE(vkCmdClearColorImage && vkCmdBlitImage && vkCmdResolveImage &&
        vkCmdCopyQueryPoolResults && vkQueueBindSparse);
    Arena arena; arena.create();
    const Buffer buffer = arena.buffer(4096);
    const Image a = arena.image(VK_IMAGE_TYPE_2D, 32, 8);
    const Image b = arena.image(VK_IMAGE_TYPE_2D, 32, 8);
    Commands commands; commands.create();
    make_general(commands, arena);
    const VkImageSubresourceLayers layers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    const VkClearColorValue color{{1.0f, 0, 0, 0}};

    if (!clear_queue())
        expect_refused(commands, "clear on a transfer-only queue", [&](VkCommandBuffer cb) {
            vkCmdClearColorImage(cb, a.handle, VK_IMAGE_LAYOUT_GENERAL, &color, 1, &range);
        });
    const VkImageBlit same{layers, {{0, 0, 0}, {32, 8, 1}}, layers, {{0, 0, 0}, {32, 8, 1}}};
    const auto refused_blit = [&](const char *label, const VkImageBlit &region,
        VkFilter filter) {
        expect_refused(commands, label, [&](VkCommandBuffer cb) {
            vkCmdBlitImage(cb, a.handle, VK_IMAGE_LAYOUT_GENERAL, b.handle,
                VK_IMAGE_LAYOUT_GENERAL, 1, &region, filter);
        });
    };
    if (!has_graphics()) {
        refused_blit("blit without a graphics queue", same, VK_FILTER_NEAREST);
    } else {
        // No linear filter feature; offsets outside the image; an empty box.
        refused_blit("linear-filtered blit", same, VK_FILTER_LINEAR);
        VkImageBlit outside = same;
        outside.srcOffsets[1].x = 33;
        refused_blit("blit from outside the image", outside, VK_FILTER_NEAREST);
        outside = same;
        outside.dstOffsets[0].y = -1;
        refused_blit("blit to outside the image", outside, VK_FILTER_NEAREST);
    }
    expect_refused(commands, "resolve", [&](VkCommandBuffer cb) {
        const VkImageResolve region{layers, {0, 0, 0}, layers, {0, 0, 0}, {32, 8, 1}};
        vkCmdResolveImage(cb, a.handle, VK_IMAGE_LAYOUT_GENERAL, b.handle,
            VK_IMAGE_LAYOUT_GENERAL, 1, &region);
    });
    expect_refused(commands, "query result copy", [&](VkCommandBuffer cb) {
        vkCmdCopyQueryPoolResults(cb, VK_NULL_HANDLE, 0, 1, buffer.handle, 0, 4, 0);
    });
    if (profile != profile_kind::released) {
        DEVICE_FN(vkCmdBlitImage2KHR); DEVICE_FN(vkCmdResolveImage2KHR);
        DEVICE_FN(vkCmdCopyBuffer2KHR);
        REQUIRE(vkCmdBlitImage2KHR && vkCmdResolveImage2KHR && vkCmdCopyBuffer2KHR);
        if (!has_graphics())
        expect_refused(commands, "blit2 without a graphics queue", [&](VkCommandBuffer cb) {
            VkImageBlit2KHR region{VK_STRUCTURE_TYPE_IMAGE_BLIT_2_KHR};
            region.srcSubresource = region.dstSubresource = layers;
            region.srcOffsets[1] = region.dstOffsets[1] = {32, 8, 1};
            const VkBlitImageInfo2KHR info{VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2_KHR, nullptr,
                a.handle, VK_IMAGE_LAYOUT_GENERAL, b.handle, VK_IMAGE_LAYOUT_GENERAL, 1,
                &region, VK_FILTER_NEAREST};
            vkCmdBlitImage2KHR(cb, &info);
        });
        expect_refused(commands, "resolve2", [&](VkCommandBuffer cb) {
            VkImageResolve2KHR region{VK_STRUCTURE_TYPE_IMAGE_RESOLVE_2_KHR};
            region.srcSubresource = region.dstSubresource = layers;
            region.extent = {32, 8, 1};
            const VkResolveImageInfo2KHR info{VK_STRUCTURE_TYPE_RESOLVE_IMAGE_INFO_2_KHR,
                nullptr, a.handle, VK_IMAGE_LAYOUT_GENERAL, b.handle,
                VK_IMAGE_LAYOUT_GENERAL, 1, &region};
            vkCmdResolveImage2KHR(cb, &info);
        });
        expect_refused(commands, "copy buffer2 with the wrong sType", [&](VkCommandBuffer cb) {
            const VkBufferCopy2KHR region = buffer_region(0, 2048, 16);
            const VkCopyBufferInfo2KHR info{VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2_KHR, nullptr,
                buffer.handle, buffer.handle, 1, &region};
            vkCmdCopyBuffer2KHR(cb, &info);
        });
    }
    ROBUST(vkQueueBindSparse(queue, 0, nullptr, commands.fence) != VK_SUCCESS);
    ROBUST(vkGetFenceStatus(device, commands.fence) == VK_NOT_READY);
    // Nothing the refused commands named has changed.
    ROBUST(arena.matches("after refused commands"));
    // These record copies, which this test never sends to a miniport without
    // the copy fix.
    if (profile != profile_kind::released) {
        const chain_case_objects objects{arena.buffer(8192), arena.buffer(8192),
            arena.image(VK_IMAGE_TYPE_2D, 131, 17), arena.image(VK_IMAGE_TYPE_2D, 131, 17)};
        commands.begin();
        for (const Image *image : {&objects.from, &objects.to})
            commands.layout(*image, VK_IMAGE_LAYOUT_PREINITIALIZED, VK_IMAGE_LAYOUT_GENERAL);
        ROBUST(commands.run(arena, "chain objects -> general"));
        test_looping_chains(arena, commands, objects);
        if (!clear_queue()) test_transfer_queue_offsets_refused(arena, commands, buffer, a);
        if (has_graphics())
            test_blit_robustness(arena, commands, objects.from, objects.to);
        test_recycled_objects(arena, commands, buffer);
    }
    commands.destroy();
    arena.destroy();
    destroy_current_device();
    end_section("invalid calls are refused (no conformance claim)");
}

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef OSVGPU_TEST_FAKE_KMT
    const int profile_argument = 1;
    const char *loader_path = nullptr, *icd_path = nullptr;
    if (argc < 2) { std::puts("usage: <released|fixed|graphics|compute|both>"); return 2; }
#else
    const int profile_argument = 3;
    if (argc < 4) {
        std::puts("usage: <vulkan-1.dll> <icd.dll> <released|fixed|graphics|compute|both> [--icd-direct]");
        return 2;
    }
    const char *loader_path = argv[1], *icd_path = argv[2];
    direct_icd = argc > 4 && !std::strcmp(argv[4], "--icd-direct");
    installed_icd = argc > 4 && !std::strcmp(argv[4], "--installed");
#endif
    const char *wanted = argv[profile_argument];
    if (!std::strcmp(wanted, "released")) profile = profile_kind::released;
    else if (!std::strcmp(wanted, "fixed")) profile = profile_kind::fixed;
    else if (!std::strcmp(wanted, "graphics")) profile = profile_kind::graphics;
    else if (!std::strcmp(wanted, "compute")) profile = profile_kind::compute;
    else if (!std::strcmp(wanted, "both")) profile = profile_kind::both;
    else { std::puts("unknown profile"); return 2; }
#ifdef OSVGPU_TEST_FAKE_KMT
    osvgpu_fake_kmt::released_miniport = profile == profile_kind::released;
    osvgpu_fake_kmt::graphics_miniport = has_graphics();
    osvgpu_fake_kmt::compute_miniport = has_compute();
#endif
    std::printf("profile=%s\n", wanted);
    create_instance_and_pick(loader_path, icd_path);
    test_profile();
    test_instance_dependency();
    test_extension_gating();
    test_core_spellings();
    test_core10_entry_points();
    // A failed lookup in an earlier section would make the rest meaningless.
    if (profile != profile_kind::released) {
        test_copy_buffer2();
        test_image_copies2();
        test_chains();
        test_offsets();
        test_recording_allocation_failure();
    } else {
        std::puts("skipped: copy and allocation sections (VK_KHR_copy_commands2 is not offered)");
    }
    if (clear_queue()) test_clear_color_image();
    else std::puts("skipped: clear-color-image (no graphics or compute queue)");
    if (has_graphics()) { test_blit(); test_blit_chains(); }
    else std::puts("skipped: blit (no graphics queue)");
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
    return failures || robustness_failures ? 1 : 0;
}
