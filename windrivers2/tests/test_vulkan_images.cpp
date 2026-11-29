// SPDX-License-Identifier: MIT
// Format and sparse queries, image objects, image transfer commands, samplers,
// and image/buffer view entry points.
//
// The device has one queue family. On the released miniport it is transfer
// only; on a miniport that reports the SPIR-V submit features it also does
// graphics. Creating a sampler or an image view is valid usage only with a
// graphics or compute queue, so the transfer-only profile checks lookup, limits
// and null destruction for those commands and creates neither object.
//
// Native:  test_vulkan_images.exe <vulkan-1.dll> <icd.dll> <transfer-only|graphics|optimal|optimal-blit|optimal-formats|linear-filter|format-audit>
//   The last argument is the profile the run must find.
//   Runs through the Khronos loader, which loads exactly the named ICD with
//   VK_LUNARG_direct_driver_loading (exclusive mode, works when elevated).
//   The released 357 miniport stops Windows on some narrow copy packets, so
//   every image copy is checked against released_row_safe() before it is
//   recorded. Only shapes whose packets have 128-byte aligned bases and pitches
//   run natively.
// Offline: built with OSVGPU_TEST_FAKE_KMT and linked against the fixture ICD.
//   Arbitrary shapes run here too; tests/vulkan_image_fake_kmt.hpp copies.
//   With --released-shapes the fixture runs the native shape selection and
//   fails if the ICD sends any other packet. Run it before a native run.
//   --graphics makes the fake adapter report a graphics miniport.
//
// Every copy is verified byte for byte against a CPU model of every byte of
// every allocation, so bytes outside the copied rectangles must stay untouched.
#ifdef OSVGPU_TEST_FAKE_KMT
#include "vulkan_image_fake_kmt.hpp"
static constexpr bool offline = true;
#else
#include <windows.h>
static constexpr bool offline = false;
#endif
// Whether copies may use any shape, not just those safe on the 357 miniport.
static bool any_shape = offline;
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <set>
#include <vector>

#ifdef OSVGPU_TEST_FAKE_KMT
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetInstanceProcAddr(VkInstance, const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(
    VkInstance, const osvgpu_vulkan_discovery_backend *);
#endif

static bool graphics_profile;
static unsigned failures, checks;
static const char *section = "setup";
static unsigned section_failures;
#define CHECK(expression) do { ++checks; if (!(expression)) { \
    ++failures; if (++section_failures <= 12) \
    std::printf("FAIL [%s] line %d: %s\n", section, __LINE__, #expression); } } while (0)
#define REQUIRE(expression) do { ++checks; if (!(expression)) { \
    std::printf("FATAL [%s] line %d: %s\nRESULT fail checks=%u failures=%u\n", section, \
        __LINE__, #expression, checks, failures + 1); \
    std::fflush(stdout); std::exit(1); } } while (0)

static void begin_section(const char *name)
{ section = name; section_failures = 0; std::printf("begin [%s]\n", name); std::fflush(stdout); }
static void end_section(const char *commands)
{
    std::printf("%s [%s] %s\n", section_failures ? "FAILED" : "ok", section, commands);
    std::fflush(stdout);
}

static PFN_vkGetInstanceProcAddr gipa;
static PFN_vkGetDeviceProcAddr gdpa;
static VkInstance instance;
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static VkCommandPool command_pool;
static VkPhysicalDeviceLimits limits;
static uint32_t host_type = UINT32_MAX;

#define INSTANCE_FN(name) auto name = reinterpret_cast<PFN_##name>(gipa(instance, #name))
#define DEVICE_FN(name) auto name = reinterpret_cast<PFN_##name>(gdpa(device, #name))

static uint32_t random_state = 0x6c8e9cf5u;
static uint32_t next_random()
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state;
}
static uint32_t random_below(uint32_t bound) { return next_random() % bound; }

struct allocation_counter { long live = 0; long total = 0; bool fail = false; };
static void *VKAPI_CALL counted_allocate(void *user, size_t size, size_t alignment,
    VkSystemAllocationScope)
{
    auto *counter = static_cast<allocation_counter *>(user);
    if (counter->fail) return nullptr;
    void *pointer = _aligned_malloc(size, alignment < sizeof(void *) ? sizeof(void *) : alignment);
    if (pointer) { ++counter->live; ++counter->total; }
    return pointer;
}
static void VKAPI_CALL counted_free(void *user, void *pointer)
{
    if (!pointer) return;
    --static_cast<allocation_counter *>(user)->live;
    _aligned_free(pointer);
}
// Size zero frees, a null original allocates, and an injected failure leaves
// the original allocation in place.
static void *VKAPI_CALL counted_reallocate(void *user, void *original, size_t size,
    size_t alignment, VkSystemAllocationScope scope)
{
    auto *counter = static_cast<allocation_counter *>(user);
    if (!size) { counted_free(user, original); return nullptr; }
    if (!original) return counted_allocate(user, size, alignment, scope);
    if (counter->fail) return nullptr;
    void *pointer = _aligned_realloc(original, size,
        alignment < sizeof(void *) ? sizeof(void *) : alignment);
    if (pointer) ++counter->total;
    return pointer;
}
static VkAllocationCallbacks callbacks_for(allocation_counter &counter)
{ return {&counter, counted_allocate, counted_reallocate, counted_free, nullptr, nullptr}; }

static void check_allocation_callbacks()
{
    begin_section("test-allocator");
    allocation_counter counter;
    const VkAllocationCallbacks callbacks = callbacks_for(counter);
    const auto reallocate = [&](void *original, size_t size) {
        return callbacks.pfnReallocation(callbacks.pUserData, original, size, 8,
            VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    };
    void *pointer = reallocate(nullptr, 64);
    CHECK(pointer && counter.live == 1);
    counter.fail = true;
    CHECK(!reallocate(pointer, 128) && counter.live == 1);
    CHECK(!reallocate(nullptr, 64) && counter.live == 1);
    counter.fail = false;
    pointer = reallocate(pointer, 128);
    CHECK(pointer && counter.live == 1);
    CHECK(!reallocate(pointer, 0) && counter.live == 0);
    CHECK(!reallocate(nullptr, 0) && counter.live == 0);
    end_section("test harness only");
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
    gipa = vk_icdGetInstanceProcAddr;
    std::puts("mode=offline-fixture (fake KMT executes copies on the CPU)");
#else
    HMODULE loader = LoadLibraryA(loader_path);
    REQUIRE(loader);
    HMODULE icd = LoadLibraryA(icd_path);
    REQUIRE(icd);
    gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void *>(GetProcAddress(loader, "vkGetInstanceProcAddr")));
    REQUIRE(gipa);
    VkDirectDriverLoadingInfoLUNARG driver{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    driver.pfnGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddrLUNARG>(
        reinterpret_cast<void *>(GetProcAddress(icd, "vk_icdGetInstanceProcAddr")));
    REQUIRE(driver.pfnGetInstanceProcAddr);
    VkDirectDriverLoadingListLUNARG list{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
    list.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
    list.driverCount = 1;
    list.pDrivers = &driver;
    info.pNext = &list;
    extensions.push_back(VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME);
    char module_path[MAX_PATH]{};
    GetModuleFileNameA(loader, module_path, MAX_PATH);
    std::printf("mode=native loader=%s\n", module_path);
    GetModuleFileNameA(icd, module_path, MAX_PATH);
    std::printf("icd=%s\n", module_path);
#endif
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    auto vkCreateInstance = reinterpret_cast<PFN_vkCreateInstance>(
        gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    REQUIRE(vkCreateInstance);
    REQUIRE(vkCreateInstance(&info, nullptr, &instance) == VK_SUCCESS);
#ifdef OSVGPU_TEST_FAKE_KMT
    const osvgpu_vulkan_discovery_backend backend{nullptr, osvgpu_fake_kmt::adapter_at,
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
    limits = properties.limits;
    std::printf("device=%s vendor=%04x device_id=%04x api=%u.%u\n", properties.deviceName,
        properties.vendorID, properties.deviceID, VK_VERSION_MAJOR(properties.apiVersion),
        VK_VERSION_MINOR(properties.apiVersion));
    REQUIRE(properties.vendorID == 0x10de && properties.deviceID == 0x26b1);
    VkPhysicalDeviceMemoryProperties memory{};
    vkGetPhysicalDeviceMemoryProperties(physical, &memory);
    const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < memory.memoryTypeCount && host_type == UINT32_MAX; ++i)
        if ((memory.memoryTypes[i].propertyFlags & wanted) == wanted) host_type = i;
    REQUIRE(host_type != UINT32_MAX);
    INSTANCE_FN(vkGetPhysicalDeviceQueueFamilyProperties);
    uint32_t families = 1;
    VkQueueFamilyProperties family{};
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, &family);
    REQUIRE(families == 1 && family.queueCount >= 1 &&
        (family.queueFlags & VK_QUEUE_TRANSFER_BIT));
    const bool found_graphics = family.queueFlags & VK_QUEUE_GRAPHICS_BIT;
    std::printf("queue flags=0x%x profile=%s\n", family.queueFlags,
        found_graphics ? "graphics" : "transfer-only");
    REQUIRE(found_graphics == graphics_profile);
}

// ---- format queries -----------------------------------------------------
static constexpr int last_core_format = VK_FORMAT_ASTC_12x12_SRGB_BLOCK;

// VK_KHR_copy_commands2 is listed exactly when the miniport reports the copy fix.
static bool copy_fix_reported()
{
    INSTANCE_FN(vkEnumerateDeviceExtensionProperties);
    uint32_t count = 0;
    REQUIRE(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr) ==
        VK_SUCCESS);
    std::vector<VkExtensionProperties> list(count);
    REQUIRE(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, list.data()) ==
        VK_SUCCESS);
    for (const auto &item : list)
        if (!std::strcmp(item.extensionName, "VK_KHR_copy_commands2")) return true;
    return false;
}

static constexpr VkFormatFeatureFlags sampled_features =
    VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
    VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;

// A miniport with the sampled path samples linear R8, RGBA8 and BGRA8 on the
// graphics profile. The fixture build has its own private R8 profile instead.
static bool sampled_profile()
{
    if (offline) return false;
    INSTANCE_FN(vkGetPhysicalDeviceFormatProperties);
    VkFormatProperties properties{};
    vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM, &properties);
    return (properties.linearTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0;
}

static void test_format_properties()
{
    begin_section("format-properties");
    INSTANCE_FN(vkGetPhysicalDeviceFormatProperties);
    INSTANCE_FN(vkGetPhysicalDeviceFormatProperties2KHR);
    REQUIRE(vkGetPhysicalDeviceFormatProperties && vkGetPhysicalDeviceFormatProperties2KHR);
    constexpr VkFormatFeatureFlags known = 0x1fffu | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
        VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    unsigned transfer_formats = 0;
    for (int value = 1; value <= last_core_format; ++value) {
        const auto format = static_cast<VkFormat>(value);
        VkFormatProperties first;
        std::memset(&first, 0xaa, sizeof(first));
        vkGetPhysicalDeviceFormatProperties(physical, format, &first);
        CHECK(!(first.linearTilingFeatures & ~known));
        CHECK(!(first.optimalTilingFeatures & ~known));
        CHECK(!(first.bufferFeatures & ~known));
        VkFormatProperties2 second{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2};
        std::memset(&second.formatProperties, 0x55, sizeof(second.formatProperties));
        vkGetPhysicalDeviceFormatProperties2KHR(physical, format, &second);
        CHECK(second.sType == VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2 && !second.pNext);
        CHECK(!std::memcmp(&second.formatProperties, &first, sizeof(first)));
        if (first.linearTilingFeatures) {
            ++transfer_formats;
            std::printf("format %d linear=0x%x optimal=0x%x buffer=0x%x\n", value,
                first.linearTilingFeatures, first.optimalTilingFeatures, first.bufferFeatures);
        }
    }
    CHECK(transfer_formats >= 1);
    VkFormatProperties r8{};
    vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R8_UNORM, &r8);
    const VkFormatFeatureFlags transfer = VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
        VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    CHECK((r8.linearTilingFeatures & transfer) == transfer);
    const bool sampling = sampled_profile();
    CHECK(!sampling || graphics_profile);
    if (!offline) {
        // No queue can store to or render to this image, and only the sampled
        // path samples it.
        CHECK(!(r8.linearTilingFeatures & (VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT |
            VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)));
        CHECK((r8.linearTilingFeatures & sampled_features) ==
            (sampling ? sampled_features : 0));
    }
    // A blit needs the graphics queue and a miniport with the copy fix, which
    // is also what offers VK_KHR_copy_commands2.
    const VkFormatFeatureFlags blit = VK_FORMAT_FEATURE_BLIT_SRC_BIT |
        VK_FORMAT_FEATURE_BLIT_DST_BIT;
    CHECK((r8.linearTilingFeatures & blit) ==
        (graphics_profile && copy_fix_reported() ? blit : 0));
    // The graphics profile adds one linear color attachment and one vertex
    // format. The transfer-only profile offers neither.
    VkFormatProperties rgba8{}, float4{};
    vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM, &rgba8);
    vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R32G32B32A32_SFLOAT, &float4);
    VkFormatFeatureFlags rgba8_expected = transfer;
    if (graphics_profile) rgba8_expected |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
    if (graphics_profile && copy_fix_reported()) rgba8_expected |= blit;
    if (sampling) rgba8_expected |= sampled_features;
    // The output state profile additionally supports color attachment blending.
    CHECK(rgba8.linearTilingFeatures == rgba8_expected ||
        (graphics_profile && rgba8.linearTilingFeatures ==
            (rgba8_expected | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT)));
    // The sampled path also reads uniform texel buffers.
    const VkFormatFeatureFlags texel = sampling ?
        VkFormatFeatureFlags(VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT) : 0;
    CHECK(!rgba8.optimalTilingFeatures && rgba8.bufferFeatures == texel);
    CHECK(float4.bufferFeatures == ((graphics_profile ?
        VkFormatFeatureFlags(VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) : 0) | texel));
    CHECK(!float4.linearTilingFeatures && !float4.optimalTilingFeatures);
    // A format without any mandatory feature, and without support here.
    VkFormatProperties wide;
    std::memset(&wide, 0xaa, sizeof(wide));
    vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R64G64B64A64_SFLOAT, &wide);
    CHECK(!wide.linearTilingFeatures && !wide.optimalTilingFeatures && !wide.bufferFeatures);
    end_section("vkGetPhysicalDeviceFormatProperties vkGetPhysicalDeviceFormatProperties2KHR");
}

static std::vector<VkFormat> linear_transfer_formats;

static VkResult query_image_format(VkFormat format, VkImageType type, VkImageTiling tiling,
    VkImageUsageFlags usage, VkImageCreateFlags flags, VkImageFormatProperties &out)
{
    INSTANCE_FN(vkGetPhysicalDeviceImageFormatProperties);
    INSTANCE_FN(vkGetPhysicalDeviceImageFormatProperties2KHR);
    REQUIRE(vkGetPhysicalDeviceImageFormatProperties &&
        vkGetPhysicalDeviceImageFormatProperties2KHR);
    std::memset(&out, 0xaa, sizeof(out));
    const VkResult result = vkGetPhysicalDeviceImageFormatProperties(physical, format, type,
        tiling, usage, flags, &out);
    VkPhysicalDeviceImageFormatInfo2 info{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};
    info.format = format; info.type = type; info.tiling = tiling;
    info.usage = usage; info.flags = flags;
    VkImageFormatProperties2 second{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
    std::memset(&second.imageFormatProperties, 0x55, sizeof(second.imageFormatProperties));
    const VkResult second_result =
        vkGetPhysicalDeviceImageFormatProperties2KHR(physical, &info, &second);
    CHECK(second_result == result);
    CHECK(second.sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2 && !second.pNext);
    // Alias agreement between the 1.0 and KHR forms. maxResourceSize is
    // compared for that reason only: this driver reports less than the 2^31
    // bytes Vulkan requires, and nothing here qualifies the limit.
    if (result == VK_SUCCESS) {
        const auto &other = second.imageFormatProperties;
        CHECK(other.maxExtent.width == out.maxExtent.width &&
            other.maxExtent.height == out.maxExtent.height &&
            other.maxExtent.depth == out.maxExtent.depth &&
            other.maxMipLevels == out.maxMipLevels &&
            other.maxArrayLayers == out.maxArrayLayers &&
            other.sampleCounts == out.sampleCounts &&
            other.maxResourceSize == out.maxResourceSize);
    }
    return result;
}

// Formats whose texel size and color aspect this test knows. Size and pitch
// bounds are checked with these values only.
static VkDeviceSize known_texel_bytes(VkFormat format)
{
    if (format == VK_FORMAT_R8_UNORM) return 1;
    if (format == VK_FORMAT_R8G8B8A8_UNORM || format == VK_FORMAT_B8G8R8A8_UNORM) return 4;
    return 0;
}

static void test_image_format_properties()
{
    begin_section("image-format-properties");
    INSTANCE_FN(vkGetPhysicalDeviceFormatProperties);
    const VkImageUsageFlags both = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
        VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    // Linear tiling has no mandatory features: the two queries must agree.
    for (int value = 1; value <= last_core_format; ++value) {
        const auto format = static_cast<VkFormat>(value);
        VkFormatProperties features{};
        vkGetPhysicalDeviceFormatProperties(physical, format, &features);
        bool supported = false;
        for (const auto &pair : {std::pair<VkImageUsageFlags, VkFormatFeatureFlags>{
                 VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_FORMAT_FEATURE_TRANSFER_SRC_BIT},
                 {VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_FORMAT_FEATURE_TRANSFER_DST_BIT}}) {
            VkImageFormatProperties out{};
            const VkResult result = query_image_format(format, VK_IMAGE_TYPE_2D,
                VK_IMAGE_TILING_LINEAR, pair.first, 0, out);
            CHECK(result == ((features.linearTilingFeatures & pair.second) ?
                VK_SUCCESS : VK_ERROR_FORMAT_NOT_SUPPORTED));
            supported |= result == VK_SUCCESS;
        }
        // One supported direction does not imply the combination.
        if ((features.linearTilingFeatures & (VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
                VK_FORMAT_FEATURE_TRANSFER_DST_BIT)) !=
                VkFormatFeatureFlags(VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
                    VK_FORMAT_FEATURE_TRANSFER_DST_BIT)) {
            VkImageFormatProperties out{};
            CHECK(query_image_format(format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, both,
                0, out) == VK_ERROR_FORMAT_NOT_SUPPORTED);
        }
        if (supported) linear_transfer_formats.push_back(format);
    }
    CHECK(std::find(linear_transfer_formats.begin(), linear_transfer_formats.end(),
        VK_FORMAT_R8_UNORM) != linear_transfer_formats.end());
    for (const VkImageType type : {VK_IMAGE_TYPE_1D, VK_IMAGE_TYPE_2D}) {
        for (const VkImageUsageFlags usage : {VkImageUsageFlags{VK_IMAGE_USAGE_TRANSFER_SRC_BIT},
                 VkImageUsageFlags{VK_IMAGE_USAGE_TRANSFER_DST_BIT}, both}) {
            VkImageFormatProperties out{};
            CHECK(query_image_format(VK_FORMAT_R8_UNORM, type, VK_IMAGE_TILING_LINEAR,
                usage, 0, out) == VK_SUCCESS);
            CHECK(out.maxExtent.width >= 4096 && out.maxExtent.depth == 1);
            CHECK(type == VK_IMAGE_TYPE_1D ? out.maxExtent.height == 1 :
                out.maxExtent.height >= 4096);
            CHECK(out.maxMipLevels >= 1 && out.maxArrayLayers >= 1);
            CHECK(out.sampleCounts == VK_SAMPLE_COUNT_1_BIT);
            if (usage == both && type == VK_IMAGE_TYPE_2D)
                std::printf("maxResourceSize R8=%llu (not qualified; required minimum 2^31)\n",
                    static_cast<unsigned long long>(out.maxResourceSize));
        }
    }
    // Format-specific RGBA8 results for each profile.
    const VkImageUsageFlags color = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    const VkImageUsageFlags source = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    const VkImageUsageFlags destination = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    for (const auto &value : {std::pair<VkImageUsageFlags, bool>{color, true}, {source, true},
             {color | source, true}, {destination, true}, {source | destination, true},
             {color | destination, false}, {VK_IMAGE_USAGE_SAMPLED_BIT, sampled_profile()},
             {VK_IMAGE_USAGE_STORAGE_BIT, false}}) {
        VkImageFormatProperties out{};
        // The attachment use needs the graphics profile.
        const bool expected = value.second && (graphics_profile || !(value.first & color));
        const VkResult result = query_image_format(VK_FORMAT_R8G8B8A8_UNORM,
            VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, value.first, 0, out);
        CHECK(result == (expected ? VK_SUCCESS : VK_ERROR_FORMAT_NOT_SUPPORTED));
        if (expected && result == VK_SUCCESS) {
            CHECK(out.maxExtent.width >= 32 && out.maxExtent.height >= 24 &&
                out.maxExtent.depth == 1);
            CHECK(out.maxMipLevels >= 1 && out.maxArrayLayers >= 1);
            CHECK(out.sampleCounts & VK_SAMPLE_COUNT_1_BIT);
        }
    }
    for (const auto &value : {std::pair<VkImageType, VkImageTiling>{VK_IMAGE_TYPE_1D,
             VK_IMAGE_TILING_LINEAR}, {VK_IMAGE_TYPE_3D, VK_IMAGE_TILING_LINEAR},
             {VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL}}) {
        VkImageFormatProperties out{};
        CHECK(query_image_format(VK_FORMAT_R8G8B8A8_UNORM, value.first, value.second, color,
            0, out) == VK_ERROR_FORMAT_NOT_SUPPORTED);
    }
    // Optional combinations that this device does not implement.
    VkImageFormatProperties out{};
    const auto unsupported = [&](VkFormat format, VkImageType type, VkImageUsageFlags usage,
        VkImageCreateFlags flags) {
        return query_image_format(format, type, VK_IMAGE_TILING_LINEAR, usage, flags, out) ==
            VK_ERROR_FORMAT_NOT_SUPPORTED;
    };
    CHECK(unsupported(VK_FORMAT_R8_UNORM, VK_IMAGE_TYPE_3D, both, 0));
    CHECK(unsupported(VK_FORMAT_R8_UNORM, VK_IMAGE_TYPE_2D, VK_IMAGE_USAGE_STORAGE_BIT, 0));
    CHECK(unsupported(VK_FORMAT_R8_UNORM, VK_IMAGE_TYPE_2D,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, 0));
    CHECK(unsupported(VK_FORMAT_R8_UNORM, VK_IMAGE_TYPE_2D, both,
        VK_IMAGE_CREATE_SPARSE_BINDING_BIT));
    CHECK(unsupported(VK_FORMAT_R8_UNORM, VK_IMAGE_TYPE_2D, both,
        VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT));
    CHECK(unsupported(VK_FORMAT_R64G64B64A64_SFLOAT, VK_IMAGE_TYPE_2D, both, 0));
    if (!offline && !sampled_profile())
        CHECK(unsupported(VK_FORMAT_R8_UNORM, VK_IMAGE_TYPE_2D, VK_IMAGE_USAGE_SAMPLED_BIT, 0));
    std::printf("linear transfer formats=%zu\n", linear_transfer_formats.size());
    end_section("vkGetPhysicalDeviceImageFormatProperties "
        "vkGetPhysicalDeviceImageFormatProperties2KHR");
}

static void test_sparse_format_queries()
{
    begin_section("sparse-format-queries");
    INSTANCE_FN(vkGetPhysicalDeviceFeatures);
    INSTANCE_FN(vkGetPhysicalDeviceSparseImageFormatProperties);
    INSTANCE_FN(vkGetPhysicalDeviceSparseImageFormatProperties2KHR);
    REQUIRE(vkGetPhysicalDeviceSparseImageFormatProperties &&
        vkGetPhysicalDeviceSparseImageFormatProperties2KHR);
    VkPhysicalDeviceFeatures features{};
    vkGetPhysicalDeviceFeatures(physical, &features);
    CHECK(!features.sparseBinding && !features.sparseResidencyImage2D);
    for (const VkImageType type : {VK_IMAGE_TYPE_1D, VK_IMAGE_TYPE_2D}) {
        uint32_t count = 7;
        vkGetPhysicalDeviceSparseImageFormatProperties(physical, VK_FORMAT_R8_UNORM, type,
            VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_TILING_LINEAR,
            &count, nullptr);
        CHECK(count == 0);
        VkSparseImageFormatProperties values[3], untouched[3];
        std::memset(values, 0x5a, sizeof(values));
        std::memcpy(untouched, values, sizeof(values));
        count = 3;
        vkGetPhysicalDeviceSparseImageFormatProperties(physical, VK_FORMAT_R8_UNORM, type,
            VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_TILING_LINEAR,
            &count, values);
        CHECK(count == 0 && !std::memcmp(values, untouched, sizeof(values)));
        VkPhysicalDeviceSparseImageFormatInfo2 info{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SPARSE_IMAGE_FORMAT_INFO_2};
        info.format = VK_FORMAT_R8_UNORM; info.type = type;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT; info.tiling = VK_IMAGE_TILING_LINEAR;
        count = 7;
        vkGetPhysicalDeviceSparseImageFormatProperties2KHR(physical, &info, &count, nullptr);
        CHECK(count == 0);
        VkSparseImageFormatProperties2 values2[2]{};
        for (auto &value : values2)
            value.sType = VK_STRUCTURE_TYPE_SPARSE_IMAGE_FORMAT_PROPERTIES_2;
        count = 2;
        vkGetPhysicalDeviceSparseImageFormatProperties2KHR(physical, &info, &count, values2);
        CHECK(count == 0 && values2[0].properties.aspectMask == 0 && !values2[0].pNext);
    }
    end_section("vkGetPhysicalDeviceSparseImageFormatProperties "
        "vkGetPhysicalDeviceSparseImageFormatProperties2KHR");
}

// ---- devices ------------------------------------------------------------
static VkDevice make_device(const std::vector<const char *> &extensions)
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
    VkDevice created = VK_NULL_HANDLE;
    return vkCreateDevice(physical, &info, nullptr, &created) == VK_SUCCESS ?
        created : VK_NULL_HANDLE;
}

static void test_dispatch()
{
    begin_section("dispatch");
    INSTANCE_FN(vkGetDeviceProcAddr);
    gdpa = vkGetDeviceProcAddr;
    // No device extension is enabled, in particular not VK_KHR_maintenance1.
    device = make_device({});
    REQUIRE(device);
    for (const char *name : {"vkCreateImage", "vkDestroyImage", "vkGetImageMemoryRequirements",
             "vkBindImageMemory", "vkGetImageSubresourceLayout",
             "vkGetImageSparseMemoryRequirements", "vkCreateImageView", "vkDestroyImageView",
             "vkCreateBufferView", "vkDestroyBufferView", "vkCreateSampler", "vkDestroySampler",
             "vkCmdCopyBufferToImage", "vkCmdCopyImageToBuffer", "vkCmdCopyImage"}) {
        const bool through_device = gdpa(device, name) != nullptr;
        const bool through_instance = gipa(instance, name) != nullptr;
        if (!through_device || !through_instance)
            std::printf("missing %s device=%d instance=%d\n", name, through_device,
                through_instance);
        CHECK(through_device && through_instance);
    }
    for (const char *name : {"vkGetImageMemoryRequirements2KHR", "vkBindImageMemory2KHR",
             "vkGetImageSparseMemoryRequirements2KHR", "vkGetImageMemoryRequirements2",
             "vkBindImageMemory2", "vkGetImageSparseMemoryRequirements2"})
        CHECK(!gdpa(device, name));
    // Destroying a null handle is valid and does nothing.
    {
        DEVICE_FN(vkDestroyImage); DEVICE_FN(vkDestroyImageView);
        DEVICE_FN(vkDestroyBufferView); DEVICE_FN(vkDestroySampler);
        DEVICE_FN(vkDestroyDevice);
        if (vkDestroyImage) vkDestroyImage(device, VK_NULL_HANDLE, nullptr);
        if (vkDestroyImageView) vkDestroyImageView(device, VK_NULL_HANDLE, nullptr);
        if (vkDestroyBufferView) vkDestroyBufferView(device, VK_NULL_HANDLE, nullptr);
        if (vkDestroySampler) vkDestroySampler(device, VK_NULL_HANDLE, nullptr);
        vkDestroyDevice(device, nullptr);
    }
    // Transfer images need VK_KHR_maintenance1 on this driver (next section).
    device = make_device({VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME,
        VK_KHR_BIND_MEMORY_2_EXTENSION_NAME, VK_KHR_MAINTENANCE1_EXTENSION_NAME});
    REQUIRE(device);
    DEVICE_FN(vkGetDeviceQueue); DEVICE_FN(vkCreateCommandPool);
    vkGetDeviceQueue(device, 0, 0, &queue);
    REQUIRE(queue);
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    REQUIRE(vkCreateCommandPool(device, &pool, nullptr, &command_pool) == VK_SUCCESS);
    end_section("entry points");
}

static VkImageCreateInfo image_create_info(uint32_t width, uint32_t height,
    VkImageType type = VK_IMAGE_TYPE_2D);

// A safeguard, not conformance: the format queries report R8 transfer images
// without VK_KHR_maintenance1, and the driver keeps refusing to create them
// until an adapter capability reports a miniport that can run every copy shape.
// The color attachment path has no such requirement.
static void test_maintenance1_requirement()
{
    begin_section("maintenance1-requirement");
    const VkDevice plain = make_device({});
    REQUIRE(plain);
    const auto create = reinterpret_cast<PFN_vkCreateImage>(gdpa(plain, "vkCreateImage"));
    const auto destroy = reinterpret_cast<PFN_vkDestroyImage>(gdpa(plain, "vkDestroyImage"));
    const auto destroy_plain = reinterpret_cast<PFN_vkDestroyDevice>(
        gdpa(plain, "vkDestroyDevice"));
    REQUIRE(create && destroy && destroy_plain);
    for (const VkImageType type : {VK_IMAGE_TYPE_1D, VK_IMAGE_TYPE_2D})
        for (const VkImageUsageFlags usage : {VkImageUsageFlags{VK_IMAGE_USAGE_TRANSFER_SRC_BIT},
                 VkImageUsageFlags{VK_IMAGE_USAGE_TRANSFER_DST_BIT}, VkImageUsageFlags{
                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT}}) {
            VkImageCreateInfo info = image_create_info(64,
                type == VK_IMAGE_TYPE_1D ? 1 : 4, type);
            info.usage = usage;
            VkImage image = VK_NULL_HANDLE;
            const VkResult result = create(plain, &info, nullptr, &image);
            CHECK(result == VK_ERROR_FEATURE_NOT_PRESENT && !image);
            if (result == VK_SUCCESS) destroy(plain, image, nullptr);
        }
    if (graphics_profile) {
        VkImageCreateInfo info = image_create_info(32, 24);
        info.format = VK_FORMAT_R8G8B8A8_UNORM;
        info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkImage image = VK_NULL_HANDLE;
        CHECK(create(plain, &info, nullptr, &image) == VK_SUCCESS && image);
        if (image) destroy(plain, image, nullptr);
    }
    destroy_plain(plain, nullptr);
    end_section("vkCreateImage");
}

// ---- resources ----------------------------------------------------------
// Every allocation of this program goes through allocate() and release_memory(),
// which hold the live count within maxMemoryAllocationCount.
static uint32_t live_allocations, peak_allocations;

static VkDeviceMemory allocate(VkDeviceSize size)
{
    DEVICE_FN(vkAllocateMemory);
    REQUIRE(live_allocations < limits.maxMemoryAllocationCount);
    VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    info.allocationSize = size;
    info.memoryTypeIndex = host_type;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    REQUIRE(vkAllocateMemory(device, &info, nullptr, &memory) == VK_SUCCESS);
    if (++live_allocations > peak_allocations) peak_allocations = live_allocations;
    return memory;
}

static void release_memory(VkDeviceMemory memory)
{
    DEVICE_FN(vkFreeMemory);
    if (memory) {
        REQUIRE(live_allocations);
        --live_allocations;
    }
    vkFreeMemory(device, memory, nullptr);
}

// The type allocate() uses must be one the resource admits, checked before each
// bind.
static void require_bindable(const VkMemoryRequirements &requirements)
{
    REQUIRE(requirements.memoryTypeBits & (1u << host_type));
}

static VkImageCreateInfo image_create_info(uint32_t width, uint32_t height,
    VkImageType type)
{
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = type;
    info.format = VK_FORMAT_R8_UNORM;
    info.extent = {width, height, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_LINEAR;
    info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
    return info;
}

// A mapped allocation and the expected value of each of its bytes.
struct Mapped {
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint8_t *data = nullptr;
    std::vector<uint8_t> model;
    void create(VkDeviceSize size)
    {
        DEVICE_FN(vkMapMemory);
        memory = allocate(size);
        void *pointer = nullptr;
        REQUIRE(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &pointer) == VK_SUCCESS);
        data = static_cast<uint8_t *>(pointer);
        model.resize(static_cast<size_t>(size));
    }
    // Host writes happen only while the queue is idle.
    void reseed()
    {
        for (auto &byte : model) byte = static_cast<uint8_t>(next_random() >> 11);
        std::memcpy(data, model.data(), model.size());
    }
    bool matches(const char *what) const
    {
        for (size_t i = 0; i < model.size(); ++i)
            if (data[i] != model[i]) {
                std::printf("mismatch %s byte %zu got %02x want %02x\n", what, i, data[i],
                    model[i]);
                return false;
            }
        return true;
    }
    void destroy() { release_memory(memory); }
};

struct Buffer : Mapped {
    VkBuffer handle = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    void create_buffer(VkDeviceSize bytes)
    {
        DEVICE_FN(vkCreateBuffer); DEVICE_FN(vkGetBufferMemoryRequirements);
        DEVICE_FN(vkBindBufferMemory);
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = size = bytes;
        info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        REQUIRE(vkCreateBuffer(device, &info, nullptr, &handle) == VK_SUCCESS);
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(device, handle, &requirements);
        create(requirements.size);
        require_bindable(requirements);
        REQUIRE(vkBindBufferMemory(device, handle, memory, 0) == VK_SUCCESS);
    }
    void destroy_buffer()
    { DEVICE_FN(vkDestroyBuffer); vkDestroyBuffer(device, handle, nullptr); destroy(); }
};

struct Image : Mapped {
    VkImage handle = VK_NULL_HANDLE;
    uint32_t width = 0, height = 0;
    VkDeviceSize bind_offset = 0;
    VkSubresourceLayout layout{};
    VkImageLayout current = VK_IMAGE_LAYOUT_PREINITIALIZED;
    // Bound one alignment unit into its allocation, with guard bytes after it.
    bool create_image(uint32_t w, uint32_t h, VkImageType type = VK_IMAGE_TYPE_2D,
        const void *chain = nullptr)
    {
        DEVICE_FN(vkCreateImage); DEVICE_FN(vkGetImageMemoryRequirements);
        DEVICE_FN(vkBindImageMemory); DEVICE_FN(vkGetImageSubresourceLayout);
        width = w; height = h;
        VkImageCreateInfo info = image_create_info(w, h, type);
        info.pNext = chain;
        if (vkCreateImage(device, &info, nullptr, &handle) != VK_SUCCESS) return false;
        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(device, handle, &requirements);
        bind_offset = requirements.alignment;
        create(requirements.size + 2 * requirements.alignment);
        // Fatal: nothing may be recorded against an unbound image.
        require_bindable(requirements);
        REQUIRE(vkBindImageMemory(device, handle, memory, bind_offset) == VK_SUCCESS);
        const VkImageSubresource subresource{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
        vkGetImageSubresourceLayout(device, handle, &subresource, &layout);
        return true;
    }
    // Index into the allocation of texel (x, y), from the reported layout.
    size_t texel(uint32_t x, uint32_t y) const
    { return static_cast<size_t>(bind_offset + layout.offset + y * layout.rowPitch + x); }
    void destroy_image()
    { DEVICE_FN(vkDestroyImage); vkDestroyImage(device, handle, nullptr); destroy(); }
};

static void run_commands(const std::function<void(VkCommandBuffer)> &record)
{
    DEVICE_FN(vkAllocateCommandBuffers); DEVICE_FN(vkBeginCommandBuffer);
    DEVICE_FN(vkEndCommandBuffer); DEVICE_FN(vkQueueSubmit); DEVICE_FN(vkCreateFence);
    DEVICE_FN(vkWaitForFences); DEVICE_FN(vkDestroyFence);
    DEVICE_FN(vkFreeCommandBuffers); DEVICE_FN(vkCmdPipelineBarrier);
    VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    info.commandPool = command_pool;
    info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    info.commandBufferCount = 1;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    REQUIRE(vkAllocateCommandBuffers(device, &info, &commands) == VK_SUCCESS);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    REQUIRE(vkBeginCommandBuffer(commands, &begin) == VK_SUCCESS);
    record(commands);
    // Make transfer writes available to host reads before the fence signals.
    VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &host, 0, nullptr, 0, nullptr);
    const VkResult ended = vkEndCommandBuffer(commands);
    REQUIRE(ended == VK_SUCCESS);
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    REQUIRE(vkCreateFence(device, &fence_info, nullptr, &fence) == VK_SUCCESS);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &commands;
    const VkResult submitted = vkQueueSubmit(queue, 1, &submit, fence);
    if (submitted != VK_SUCCESS) std::printf("vkQueueSubmit result=%d\n", submitted);
    REQUIRE(submitted == VK_SUCCESS);
    REQUIRE(vkWaitForFences(device, 1, &fence, VK_TRUE, 60000000000ull) == VK_SUCCESS);
    vkDestroyFence(device, fence, nullptr);
    vkFreeCommandBuffers(device, command_pool, 1, &commands);
}

static void transition(VkCommandBuffer commands, Image &image, VkImageLayout layout)
{
    DEVICE_FN(vkCmdPipelineBarrier);
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.oldLayout = image.current;
    barrier.newLayout = layout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image.handle;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    image.current = layout;
}
// Return an image to GENERAL, the layout in which the host may access it.
static void release_to_host(VkCommandBuffer commands, Image &image)
{
    DEVICE_FN(vkCmdPipelineBarrier);
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_HOST_WRITE_BIT;
    barrier.oldLayout = image.current;
    barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image.handle;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 0, nullptr, 0, nullptr, 1, &barrier);
    image.current = VK_IMAGE_LAYOUT_GENERAL;
}
static void transfer_barrier(VkCommandBuffer commands)
{
    DEVICE_FN(vkCmdPipelineBarrier);
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
}

// ---- released miniport guard --------------------------------------------
// The ICD sends one packet per row (split at 65472 bytes). The 357 miniport
// rounds each base down to 64 and each pitch up to 64. Packets whose bases and
// pitches are multiples of 128 are the shapes that have passed on it.
static bool released_row_safe(uint64_t source, uint64_t destination, uint64_t bytes)
{
    while (bytes) {
        const uint64_t chunk = std::min<uint64_t>(bytes, 65472);
        for (const uint64_t offset : {source, destination}) {
            const uint64_t x = offset % 64;
            if ((offset - x) % 128 || ((x + chunk + 63) / 64 * 64) % 128) return false;
        }
        source += chunk; destination += chunk; bytes -= chunk;
    }
    return true;
}
static unsigned long long guarded_rows;

static bool buffer_region_safe(const Image &image, const VkBufferImageCopy &region)
{
    const uint64_t row = region.bufferRowLength ? region.bufferRowLength : region.imageExtent.width;
    for (uint32_t y = 0; y < region.imageExtent.height; ++y)
        if (!released_row_safe(region.bufferOffset + y * row,
                (region.imageOffset.y + y) * image.layout.rowPitch + region.imageOffset.x,
                region.imageExtent.width)) return false;
    return true;
}
// A copy within one image is staged through a buffer with tight rows.
static bool image_region_safe(const Image &source, const Image &destination,
    const VkImageCopy &region)
{
    const uint32_t width = region.extent.width;
    for (uint32_t y = 0; y < region.extent.height; ++y) {
        const uint64_t from = (region.srcOffset.y + y) * source.layout.rowPitch +
            region.srcOffset.x;
        const uint64_t to = (region.dstOffset.y + y) * destination.layout.rowPitch +
            region.dstOffset.x;
        if (&source == &destination) {
            if (!released_row_safe(from, uint64_t{y} * width, width) ||
                !released_row_safe(uint64_t{y} * width, to, width)) return false;
        } else if (!released_row_safe(from, to, width)) return false;
    }
    return true;
}
static void guard(bool safe, uint32_t rows)
{
    if (!any_shape) REQUIRE(safe);
    guarded_rows += rows;
}

// ---- image objects and memory -------------------------------------------
static void test_image_objects()
{
    begin_section("image-objects");
    DEVICE_FN(vkCreateImage); DEVICE_FN(vkDestroyImage);
    DEVICE_FN(vkGetImageMemoryRequirements); DEVICE_FN(vkGetImageMemoryRequirements2KHR);
    DEVICE_FN(vkGetImageSparseMemoryRequirements);
    DEVICE_FN(vkGetImageSparseMemoryRequirements2KHR);
    DEVICE_FN(vkGetImageSubresourceLayout);
    REQUIRE(vkCreateImage && vkDestroyImage && vkGetImageMemoryRequirements &&
        vkGetImageMemoryRequirements2KHR && vkGetImageSparseMemoryRequirements &&
        vkGetImageSparseMemoryRequirements2KHR && vkGetImageSubresourceLayout);
    std::vector<VkImageCreateInfo> shapes;
    for (const uint32_t width : {1u, 3u, 64u, 127u, 128u, 333u, 4096u, 65408u})
        for (const uint32_t height : {1u, 2u, 31u}) {
            shapes.push_back(image_create_info(width, height));
            if (height == 1) shapes.push_back(image_create_info(width, 1, VK_IMAGE_TYPE_1D));
        }
    shapes.push_back(image_create_info(4096, 4096));
    shapes[1].usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    shapes[2].usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    shapes[3].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    // The queue family list is ignored under exclusive sharing.
    const uint32_t family = 0;
    shapes[4].queueFamilyIndexCount = 1;
    shapes[4].pQueueFamilyIndices = &family;
    // Every usage combination that the format query reports for the formats
    // with a linear transfer feature.
    for (const VkFormat format : linear_transfer_formats) {
        CHECK(known_texel_bytes(format) != 0);
        if (!known_texel_bytes(format)) continue;
        const VkImageUsageFlags source = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        const VkImageUsageFlags destination = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        const VkImageUsageFlags color = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        unsigned combinations = 0;
        for (const VkImageUsageFlags usage : {source, destination, source | destination,
                 color, color | source}) {
            VkImageFormatProperties properties{};
            if (query_image_format(format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, usage, 0,
                    properties) != VK_SUCCESS)
                continue;
            REQUIRE(properties.maxExtent.width >= 16 && properties.maxExtent.height >= 4);
            VkImageCreateInfo info = image_create_info(16, 4);
            info.format = format;
            info.usage = usage;
            if (format != VK_FORMAT_R8_UNORM) {
                // The attachment path accepts only an UNDEFINED initial layout.
                info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                info.queueFamilyIndexCount = 1;
                info.pQueueFamilyIndices = &family;
            }
            shapes.push_back(info);
            ++combinations;
            std::printf("creating format=%d usage=0x%x\n", format, usage);
        }
        CHECK(combinations >= 1);
    }
    allocation_counter counter;
    const VkAllocationCallbacks callbacks = callbacks_for(counter);
    std::vector<VkImage> images;
    std::set<VkImage> distinct;
    for (const auto &info : shapes) {
        VkImage image = VK_NULL_HANDLE;
        const VkResult result = vkCreateImage(device, &info, &callbacks, &image);
        if (result != VK_SUCCESS)
            std::printf("vkCreateImage %ux%u format=%d result=%d\n", info.extent.width,
                info.extent.height, info.format, result);
        CHECK(result == VK_SUCCESS && image != VK_NULL_HANDLE);
        if (result != VK_SUCCESS) continue;
        images.push_back(image);
        distinct.insert(image);
        const VkDeviceSize texel_bytes = known_texel_bytes(info.format);
        REQUIRE(texel_bytes);
        VkMemoryRequirements first;
        std::memset(&first, 0xaa, sizeof(first));
        vkGetImageMemoryRequirements(device, image, &first);
        CHECK(first.size >= texel_bytes * info.extent.width * info.extent.height);
        CHECK(first.alignment && !(first.alignment & (first.alignment - 1)));
        CHECK(!(first.size % first.alignment));
        CHECK((first.memoryTypeBits & (1u << host_type)) != 0);
        VkImageMemoryRequirementsInfo2 requirement_info{
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2};
        requirement_info.image = image;
        VkMemoryRequirements2 second{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
        vkGetImageMemoryRequirements2KHR(device, &requirement_info, &second);
        CHECK(second.memoryRequirements.size == first.size &&
            second.memoryRequirements.alignment == first.alignment &&
            second.memoryRequirements.memoryTypeBits == first.memoryTypeBits);
        // A non-sparse image has no sparse memory requirements.
        uint32_t count = 5;
        vkGetImageSparseMemoryRequirements(device, image, &count, nullptr);
        CHECK(count == 0);
        VkSparseImageMemoryRequirements sparse, untouched;
        std::memset(&sparse, 0x5a, sizeof(sparse));
        untouched = sparse;
        count = 1;
        vkGetImageSparseMemoryRequirements(device, image, &count, &sparse);
        CHECK(count == 0 && !std::memcmp(&sparse, &untouched, sizeof(sparse)));
        VkImageSparseMemoryRequirementsInfo2 sparse_info{
            VK_STRUCTURE_TYPE_IMAGE_SPARSE_MEMORY_REQUIREMENTS_INFO_2};
        sparse_info.image = image;
        count = 5;
        vkGetImageSparseMemoryRequirements2KHR(device, &sparse_info, &count, nullptr);
        CHECK(count == 0);
        const VkImageSubresource subresource{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
        VkSubresourceLayout layout;
        std::memset(&layout, 0xaa, sizeof(layout));
        vkGetImageSubresourceLayout(device, image, &subresource, &layout);
        const VkDeviceSize row_bytes = texel_bytes * info.extent.width;
        CHECK(layout.rowPitch >= row_bytes);
        CHECK(layout.size >= layout.rowPitch * (info.extent.height - 1) + row_bytes);
        CHECK(layout.offset <= first.size && layout.size <= first.size - layout.offset);
    }
    CHECK(distinct.size() == images.size());
    CHECK(counter.live >= static_cast<long>(images.size()) && counter.total > 0);
    for (auto image : images) vkDestroyImage(device, image, &callbacks);
    CHECK(counter.live == 0);
    counter.fail = true;
    VkImage failed = VK_NULL_HANDLE;
    const VkImageCreateInfo info = image_create_info(64, 64);
    CHECK(vkCreateImage(device, &info, &callbacks, &failed) == VK_ERROR_OUT_OF_HOST_MEMORY);
    CHECK(failed == VK_NULL_HANDLE && counter.live == 0);
    end_section("vkCreateImage vkDestroyImage vkGetImageMemoryRequirements "
        "vkGetImageMemoryRequirements2KHR vkGetImageSparseMemoryRequirements "
        "vkGetImageSparseMemoryRequirements2KHR");
}

// Host writes through vkGetImageSubresourceLayout must be what the GPU reads,
// and GPU writes must appear where the layout says. This checks the binding
// offset and the layout together.
static void check_full_image_round_trip(Image &image)
{
    DEVICE_FN(vkCmdCopyImageToBuffer); DEVICE_FN(vkCmdCopyBufferToImage);
    Buffer buffer;
    buffer.create_buffer(uint64_t{image.width} * image.height);
    image.reseed();
    buffer.reseed();
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {image.width, image.height, 1};
    guard(buffer_region_safe(image, region), image.height);
    run_commands([&](VkCommandBuffer commands) {
        transition(commands, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        vkCmdCopyImageToBuffer(commands, image.handle, image.current, buffer.handle, 1, &region);
        release_to_host(commands, image);
    });
    for (uint32_t y = 0; y < image.height; ++y)
        std::memcpy(&buffer.model[size_t{y} * image.width], &image.model[image.texel(0, y)],
            image.width);
    CHECK(buffer.matches("image-to-buffer"));
    CHECK(image.matches("image after read"));
    buffer.reseed();
    guard(buffer_region_safe(image, region), image.height);
    run_commands([&](VkCommandBuffer commands) {
        transition(commands, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        vkCmdCopyBufferToImage(commands, buffer.handle, image.handle, image.current, 1, &region);
        release_to_host(commands, image);
    });
    for (uint32_t y = 0; y < image.height; ++y)
        std::memcpy(&image.model[image.texel(0, y)], &buffer.model[size_t{y} * image.width],
            image.width);
    CHECK(image.matches("buffer-to-image"));
    CHECK(buffer.matches("buffer after read"));
    buffer.destroy_buffer();
}

static void test_bind_and_layout()
{
    begin_section("bind-and-layout");
    DEVICE_FN(vkCreateImage); DEVICE_FN(vkDestroyImage);
    DEVICE_FN(vkGetImageMemoryRequirements); DEVICE_FN(vkBindImageMemory2KHR);
    DEVICE_FN(vkGetImageSubresourceLayout);
    struct shape { uint32_t width, height; VkImageType type; };
    std::vector<shape> shapes{{256, 32, VK_IMAGE_TYPE_2D}, {512, 7, VK_IMAGE_TYPE_2D},
        {640, 1, VK_IMAGE_TYPE_1D}, {128, 1, VK_IMAGE_TYPE_2D}, {65408, 3, VK_IMAGE_TYPE_2D}};
    if (any_shape) {
        shapes.push_back({333, 29, VK_IMAGE_TYPE_2D});
        shapes.push_back({1, 5, VK_IMAGE_TYPE_2D});
        shapes.push_back({200000, 2, VK_IMAGE_TYPE_2D});
    }
    for (const auto &value : shapes) {
        Image image;
        const bool created = image.create_image(value.width, value.height, value.type);
        CHECK(created);
        if (!created) continue;
        check_full_image_round_trip(image);
        image.destroy_image();
    }
    // One vkBindImageMemory2KHR call places two images in one allocation.
    Image pair[2];
    VkImage handles[2]{};
    VkMemoryRequirements requirements{};
    bool created = true;
    for (int i = 0; i < 2; ++i) {
        const VkImageCreateInfo info = image_create_info(256, 24);
        created &= vkCreateImage(device, &info, nullptr, &handles[i]) == VK_SUCCESS;
    }
    CHECK(created);
    if (created) {
        vkGetImageMemoryRequirements(device, handles[0], &requirements);
        Mapped shared;
        shared.create(requirements.size * 2 + requirements.alignment * 3);
        const VkDeviceSize offsets[2] = {requirements.alignment,
            requirements.size + requirements.alignment * 2};
        VkBindImageMemoryInfo binds[2]{};
        for (int i = 0; i < 2; ++i)
            binds[i] = {VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO, nullptr, handles[i],
                shared.memory, offsets[i]};
        // Fatal: nothing may be recorded against an unbound image.
        for (const VkImage handle : handles) {
            VkMemoryRequirements own{};
            vkGetImageMemoryRequirements(device, handle, &own);
            require_bindable(own);
        }
        REQUIRE(vkBindImageMemory2KHR(device, 2, binds) == VK_SUCCESS);
        for (int i = 0; i < 2; ++i) {
            pair[i].handle = handles[i];
            pair[i].width = 256; pair[i].height = 24;
            pair[i].bind_offset = offsets[i];
            const VkImageSubresource subresource{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
            vkGetImageSubresourceLayout(device, handles[i], &subresource, &pair[i].layout);
        }
        // Copy each placement to a buffer and compare with its own range.
        DEVICE_FN(vkCmdCopyImageToBuffer);
        Buffer buffer;
        buffer.create_buffer(2 * 256 * 24);
        shared.reseed();
        buffer.reseed();
        VkBufferImageCopy regions[2]{};
        for (int i = 0; i < 2; ++i) {
            regions[i].bufferOffset = i * 256u * 24u;
            regions[i].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            regions[i].imageExtent = {256, 24, 1};
            guard(buffer_region_safe(pair[i], regions[i]), 24);
        }
        run_commands([&](VkCommandBuffer commands) {
            for (int i = 0; i < 2; ++i) {
                transition(commands, pair[i], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
                vkCmdCopyImageToBuffer(commands, pair[i].handle, pair[i].current,
                    buffer.handle, 1, &regions[i]);
            }
            for (int i = 0; i < 2; ++i) release_to_host(commands, pair[i]);
        });
        for (int i = 0; i < 2; ++i)
            for (uint32_t y = 0; y < 24; ++y)
                std::memcpy(&buffer.model[i * 256u * 24u + y * 256u],
                    &shared.model[pair[i].texel(0, y)], 256);
        CHECK(buffer.matches("bind2 images to buffer"));
        CHECK(shared.matches("bind2 memory"));
        buffer.destroy_buffer();
        for (auto handle : handles) vkDestroyImage(device, handle, nullptr);
        shared.destroy();
    }
    end_section("vkBindImageMemory vkBindImageMemory2KHR vkGetImageSubresourceLayout");
}

// ---- image transfer commands --------------------------------------------
// A rectangle inside rows [band, band + band_height) of an image. Natively only
// shapes accepted by `usable` are returned.
static bool random_buffer_region(const Image &image, uint32_t band, uint32_t band_height,
    VkDeviceSize slice, VkDeviceSize slice_bytes, VkBufferImageCopy &region)
{
    for (int attempt = 0; attempt < 20000; ++attempt) {
        region = {};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        const uint32_t width = 1 + random_below(image.width);
        const uint32_t height = 1 + random_below(band_height);
        region.imageOffset = {static_cast<int32_t>(random_below(image.width - width + 1)),
            static_cast<int32_t>(band + random_below(band_height - height + 1)), 0};
        region.imageExtent = {width, height, 1};
        // Offline: any multiple of 4 and any pitch. Native: aligned pitches.
        const uint32_t row = any_shape ? width + random_below(40) :
            (width + 127) / 128 * 128 + 128 * random_below(2);
        region.bufferRowLength = random_below(4) ? row :
            (any_shape || !(width % 128) ? 0 : row);
        region.bufferImageHeight = random_below(2) ? height + random_below(3) : 0;
        region.bufferOffset = slice + (any_shape ? 4 * random_below(64) :
            128 * random_below(4) + 4 * random_below(16));
        const uint64_t pitch = region.bufferRowLength ? region.bufferRowLength : width;
        if (region.bufferOffset + (height - 1) * pitch + width > slice + slice_bytes) continue;
        if (any_shape || buffer_region_safe(image, region)) return true;
    }
    return false;
}

static void apply_buffer_region(Buffer &buffer, Image &image, const VkBufferImageCopy &region,
    bool to_image)
{
    const uint64_t row = region.bufferRowLength ? region.bufferRowLength :
        region.imageExtent.width;
    for (uint32_t y = 0; y < region.imageExtent.height; ++y) {
        uint8_t *in_buffer = &buffer.model[size_t(region.bufferOffset + y * row)];
        uint8_t *in_image = &image.model[image.texel(region.imageOffset.x,
            region.imageOffset.y + y)];
        if (to_image) std::memcpy(in_image, in_buffer, region.imageExtent.width);
        else std::memcpy(in_buffer, in_image, region.imageExtent.width);
    }
}

static void test_buffer_image_regions(bool to_image)
{
    begin_section(to_image ? "copy-buffer-to-image" : "copy-image-to-buffer");
    DEVICE_FN(vkCmdCopyImageToBuffer); DEVICE_FN(vkCmdCopyBufferToImage);
    constexpr uint32_t bands = 6, band_height = 8, rounds = 8;
    constexpr VkDeviceSize slice_bytes = 8192;
    for (const uint32_t width : {512u, any_shape ? 301u : 384u}) {
        Image image;
        const bool created = image.create_image(width, bands * band_height);
        CHECK(created);
        if (!created) continue;
        Buffer buffer;
        buffer.create_buffer(bands * slice_bytes);
        for (uint32_t round = 0; round < rounds; ++round) {
            image.reseed();
            buffer.reseed();
            VkBufferImageCopy regions[bands]{};
            for (uint32_t i = 0; i < bands; ++i) {
                REQUIRE(random_buffer_region(image, i * band_height, band_height,
                    i * slice_bytes, slice_bytes, regions[i]));
                guard(any_shape || buffer_region_safe(image, regions[i]),
                    regions[i].imageExtent.height);
            }
            run_commands([&](VkCommandBuffer commands) {
                transition(commands, image, to_image ?
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
                if (to_image)
                    vkCmdCopyBufferToImage(commands, buffer.handle, image.handle, image.current,
                        bands, regions);
                else
                    vkCmdCopyImageToBuffer(commands, image.handle, image.current, buffer.handle,
                        bands, regions);
                release_to_host(commands, image);
            });
            for (uint32_t i = 0; i < bands; ++i)
                apply_buffer_region(buffer, image, regions[i], to_image);
            CHECK(image.matches("image memory"));
            CHECK(buffer.matches("buffer memory"));
        }
        // The caller's region array is copied at record time.
        image.reseed();
        buffer.reseed();
        VkBufferImageCopy region{};
        REQUIRE(random_buffer_region(image, 0, band_height, 0, slice_bytes, region));
        guard(any_shape || buffer_region_safe(image, region), region.imageExtent.height);
        const VkBufferImageCopy expected = region;
        run_commands([&](VkCommandBuffer commands) {
            transition(commands, image, VK_IMAGE_LAYOUT_GENERAL);
            if (to_image)
                vkCmdCopyBufferToImage(commands, buffer.handle, image.handle,
                    VK_IMAGE_LAYOUT_GENERAL, 1, &region);
            else
                vkCmdCopyImageToBuffer(commands, image.handle, VK_IMAGE_LAYOUT_GENERAL,
                    buffer.handle, 1, &region);
            std::memset(&region, 0, sizeof(region));
            release_to_host(commands, image);
        });
        apply_buffer_region(buffer, image, expected, to_image);
        CHECK(image.matches("image memory after region reuse"));
        CHECK(buffer.matches("buffer memory after region reuse"));
        buffer.destroy_buffer();
        image.destroy_image();
    }
    end_section(to_image ? "vkCmdCopyBufferToImage" : "vkCmdCopyImageToBuffer");
}

static bool random_image_region(const Image &source, const Image &destination, uint32_t band,
    uint32_t band_height, uint32_t source_rows, VkImageCopy &region)
{
    for (int attempt = 0; attempt < 40000; ++attempt) {
        region = {};
        region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.dstSubresource = region.srcSubresource;
        const uint32_t limit = std::min(source.width, destination.width);
        const uint32_t width = 1 + random_below(limit);
        const uint32_t height = 1 + random_below(band_height);
        region.srcOffset = {static_cast<int32_t>(random_below(source.width - width + 1)),
            static_cast<int32_t>(random_below(source_rows - height + 1)), 0};
        region.dstOffset = {static_cast<int32_t>(random_below(destination.width - width + 1)),
            static_cast<int32_t>(band + random_below(band_height - height + 1)), 0};
        region.extent = {width, height, 1};
        if (any_shape || image_region_safe(source, destination, region)) return true;
    }
    return false;
}

static void apply_image_region(const Image &source, const std::vector<uint8_t> &before,
    Image &destination, const VkImageCopy &region)
{
    for (uint32_t y = 0; y < region.extent.height; ++y)
        std::memcpy(&destination.model[destination.texel(region.dstOffset.x,
                region.dstOffset.y + y)],
            &before[source.texel(region.srcOffset.x, region.srcOffset.y + y)],
            region.extent.width);
}

static void test_copy_image()
{
    begin_section("copy-image");
    DEVICE_FN(vkCmdCopyImage);
    constexpr uint32_t bands = 5, band_height = 8;
    Image source, destination;
    const bool created = source.create_image(512, 40) &&
        destination.create_image(any_shape ? 419 : 384, bands * band_height);
    CHECK(created);
    if (!created) { end_section("vkCmdCopyImage"); return; }
    for (uint32_t round = 0; round < 10; ++round) {
        source.reseed();
        destination.reseed();
        VkImageCopy regions[bands]{};
        for (uint32_t i = 0; i < bands; ++i) {
            REQUIRE(random_image_region(source, destination, i * band_height, band_height,
                source.height, regions[i]));
            guard(any_shape || image_region_safe(source, destination, regions[i]),
                regions[i].extent.height);
        }
        const bool general = round % 2;
        run_commands([&](VkCommandBuffer commands) {
            transition(commands, source, general ? VK_IMAGE_LAYOUT_GENERAL :
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            transition(commands, destination, general ? VK_IMAGE_LAYOUT_GENERAL :
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            vkCmdCopyImage(commands, source.handle, source.current, destination.handle,
                destination.current, bands, regions);
            release_to_host(commands, source);
            release_to_host(commands, destination);
        });
        for (uint32_t i = 0; i < bands; ++i)
            apply_image_region(source, source.model, destination, regions[i]);
        CHECK(source.matches("copy source"));
        CHECK(destination.matches("copy destination"));
    }
    // A chain A -> B -> A through a transfer dependency.
    source.reseed();
    destination.reseed();
    VkImageCopy first{}, second{};
    first.srcSubresource = first.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    first.extent = {256, 16, 1};
    second = first;
    second.dstOffset = {256, 20, 0};
    guard(image_region_safe(source, destination, first) &&
        image_region_safe(destination, source, second), 32);
    run_commands([&](VkCommandBuffer commands) {
        transition(commands, source, VK_IMAGE_LAYOUT_GENERAL);
        transition(commands, destination, VK_IMAGE_LAYOUT_GENERAL);
        vkCmdCopyImage(commands, source.handle, source.current, destination.handle,
            destination.current, 1, &first);
        transfer_barrier(commands);
        vkCmdCopyImage(commands, destination.handle, destination.current, source.handle,
            source.current, 1, &second);
        release_to_host(commands, source);
        release_to_host(commands, destination);
    });
    apply_image_region(source, source.model, destination, first);
    apply_image_region(destination, destination.model, source, second);
    CHECK(source.matches("chain source"));
    CHECK(destination.matches("chain destination"));
    // Disjoint regions of one image, which must be in the GENERAL layout.
    source.reseed();
    VkImageCopy within[2]{first, first};
    within[0].extent = {128, 12, 1};
    within[0].dstOffset = {256, 14, 0};
    within[1].extent = {256, 8, 1};
    within[1].srcOffset = {0, 28, 0};
    within[1].dstOffset = {256, 28, 0};
    for (const auto &region : within)
        guard(image_region_safe(source, source, region), region.extent.height * 2);
    run_commands([&](VkCommandBuffer commands) {
        transition(commands, source, VK_IMAGE_LAYOUT_GENERAL);
        vkCmdCopyImage(commands, source.handle, source.current, source.handle, source.current,
            2, within);
        release_to_host(commands, source);
    });
    const std::vector<uint8_t> before = source.model;
    for (const auto &region : within) apply_image_region(source, before, source, region);
    CHECK(source.matches("same image"));
    source.destroy_image();
    destination.destroy_image();
    std::printf("image rows copied=%llu\n", guarded_rows);
    end_section("vkCmdCopyImage");
}

// ---- samplers -----------------------------------------------------------
static VkSamplerCreateInfo sampler_info()
{
    VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    info.magFilter = info.minFilter = VK_FILTER_NEAREST;
    info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = info.addressModeV = info.addressModeW =
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.maxAnisotropy = 1.0f;
    return info;
}

// Without a graphics or compute queue vkCreateSampler is not valid usage
// (VUID-vkCreateSampler-device-09668).
static void test_sampler_entry_points()
{
    begin_section("samplers-without-capable-queue");
    DEVICE_FN(vkCreateSampler); DEVICE_FN(vkDestroySampler);
    CHECK(vkCreateSampler != nullptr && vkDestroySampler != nullptr);
    CHECK(gipa(instance, "vkCreateSampler") && gipa(instance, "vkDestroySampler"));
    CHECK(limits.maxSamplerAllocationCount >= 4000);
    CHECK(limits.maxSamplerLodBias >= 2.0f);
    if (vkDestroySampler) vkDestroySampler(device, VK_NULL_HANDLE, nullptr);
    std::puts("vkCreateSampler not called: no graphics or compute queue");
    end_section("lookup, limits and null destruction only");
}

static void test_samplers()
{
    begin_section("samplers");
    DEVICE_FN(vkCreateSampler); DEVICE_FN(vkDestroySampler);
    CHECK(vkCreateSampler != nullptr && vkDestroySampler != nullptr);
    CHECK(limits.maxSamplerAllocationCount >= 4000);
    CHECK(limits.maxSamplerLodBias >= 2.0f);
    if (!vkCreateSampler || !vkDestroySampler || limits.maxSamplerAllocationCount < 4000) {
        end_section("vkCreateSampler vkDestroySampler");
        return;
    }
    allocation_counter counter;
    const VkAllocationCallbacks callbacks = callbacks_for(counter);
    std::vector<VkSampler> samplers;
    std::set<VkSampler> distinct;
    const auto create = [&](const VkSamplerCreateInfo &info) {
        VkSampler sampler = VK_NULL_HANDLE;
        const VkResult result = vkCreateSampler(device, &info, &callbacks, &sampler);
        CHECK(result == VK_SUCCESS && sampler != VK_NULL_HANDLE);
        if (result == VK_SUCCESS) { samplers.push_back(sampler); distinct.insert(sampler); }
    };
    const VkSamplerAddressMode modes[] = {VK_SAMPLER_ADDRESS_MODE_REPEAT,
        VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER};
    for (int filters = 0; filters < 8; ++filters)
        for (int address = 0; address < 4; ++address)
            for (int compare = -1; compare <= VK_COMPARE_OP_ALWAYS; ++compare) {
                VkSamplerCreateInfo info = sampler_info();
                info.magFilter = static_cast<VkFilter>(filters & 1);
                info.minFilter = static_cast<VkFilter>((filters >> 1) & 1);
                info.mipmapMode = static_cast<VkSamplerMipmapMode>((filters >> 2) & 1);
                info.addressModeU = modes[address];
                info.addressModeV = modes[(address + 1) % 4];
                info.addressModeW = modes[(address + 2) % 4];
                info.borderColor = VK_BORDER_COLOR_INT_OPAQUE_BLACK;
                info.compareEnable = compare >= 0;
                // compareOp is ignored while compareEnable is false.
                info.compareOp = compare >= 0 ? static_cast<VkCompareOp>(compare) :
                    VK_COMPARE_OP_MAX_ENUM;
                info.maxLod = VK_LOD_CLAMP_NONE;
                create(info);
            }
    for (int border = 0; border <= VK_BORDER_COLOR_INT_OPAQUE_WHITE; ++border) {
        VkSamplerCreateInfo info = sampler_info();
        info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        info.borderColor = static_cast<VkBorderColor>(border);
        create(info);
    }
    for (const float bias : {-limits.maxSamplerLodBias, -0.5f, 0.25f, limits.maxSamplerLodBias}) {
        VkSamplerCreateInfo info = sampler_info();
        info.mipLodBias = bias;
        info.minLod = 1.0f; info.maxLod = 3.5f;
        // maxAnisotropy is ignored while anisotropy is disabled.
        info.maxAnisotropy = 0.0f;
        create(info);
    }
    VkSamplerCreateInfo unnormalized = sampler_info();
    unnormalized.unnormalizedCoordinates = VK_TRUE;
    create(unnormalized);
    CHECK(distinct.size() == samplers.size());
    CHECK(counter.live == static_cast<long>(samplers.size()));
    for (size_t i = 0; i < samplers.size(); i += 2)
        vkDestroySampler(device, samplers[i], &callbacks);
    for (size_t i = 1; i < samplers.size(); i += 2)
        vkDestroySampler(device, samplers[i], &callbacks);
    CHECK(counter.live == 0);
    std::printf("sampler states=%zu\n", samplers.size());
    counter.fail = true;
    VkSampler failed = VK_NULL_HANDLE;
    const VkSamplerCreateInfo info = sampler_info();
    CHECK(vkCreateSampler(device, &info, &callbacks, &failed) == VK_ERROR_OUT_OF_HOST_MEMORY);
    CHECK(failed == VK_NULL_HANDLE && counter.live == 0);
    counter.fail = false;
    // The full advertised count is usable with 4000 different states, so each
    // object takes its own quota entry, and destruction returns the entries.
    for (int round = 0; round < 2; ++round) {
        std::vector<VkSampler> all(4000, VK_NULL_HANDLE);
        unsigned created = 0;
        for (auto &sampler : all) {
            // Exact binary fractions in [-2, 1.91].
            VkSamplerCreateInfo state = sampler_info();
            state.mipLodBias = -2.0f + static_cast<float>(created * 2 + round) / 2048.0f;
            const VkResult result = vkCreateSampler(device, &state, nullptr, &sampler);
            if (result == VK_SUCCESS) ++created;
            else {
                std::printf("vkCreateSampler number %u result=%d\n", created + 1, result);
                break;
            }
        }
        CHECK(created == all.size());
        CHECK(std::set<VkSampler>(all.begin(), all.end()).size() == all.size());
        for (auto sampler : all) vkDestroySampler(device, sampler, nullptr);
    }
    end_section("vkCreateSampler vkDestroySampler");
}

// ---- image views --------------------------------------------------------
// Without a graphics, compute or video queue vkCreateImageView is not valid
// usage (VUID-vkCreateImageView-device-09667).
static void test_image_view_entry_points()
{
    begin_section("image-views-without-capable-queue");
    DEVICE_FN(vkCreateImageView); DEVICE_FN(vkDestroyImageView);
    CHECK(vkCreateImageView != nullptr && vkDestroyImageView != nullptr);
    if (vkDestroyImageView) vkDestroyImageView(device, VK_NULL_HANDLE, nullptr);
    std::puts("vkCreateImageView not called: no graphics, compute or video queue");
    end_section("lookup and null destruction only");
}

// Views of a linear RGBA8 color attachment, a format and usage the graphics
// profile reports as supported.
static void test_image_view_lifetimes()
{
    begin_section("image-view-lifetimes");
    DEVICE_FN(vkCreateImage); DEVICE_FN(vkDestroyImage);
    DEVICE_FN(vkGetImageMemoryRequirements); DEVICE_FN(vkBindImageMemory);
    DEVICE_FN(vkCreateImageView); DEVICE_FN(vkDestroyImageView);
    REQUIRE(vkCreateImageView && vkDestroyImageView);
    VkImageCreateInfo info = image_create_info(32, 24);
    info.format = VK_FORMAT_R8G8B8A8_UNORM;
    info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageFormatProperties supported{};
    REQUIRE(query_image_format(info.format, info.imageType, info.tiling, info.usage, 0,
        supported) == VK_SUCCESS);
    // First the usual order, then the image before one of its views.
    for (const bool image_first : {false, true}) {
        VkImage image = VK_NULL_HANDLE;
        REQUIRE(vkCreateImage(device, &info, nullptr, &image) == VK_SUCCESS && image);
        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(device, image, &requirements);
        VkDeviceMemory memory = allocate(requirements.size);
        require_bindable(requirements);
        REQUIRE(vkBindImageMemory(device, image, memory, 0) == VK_SUCCESS);
        VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view_info.image = image;
        view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view_info.format = info.format;
        view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        allocation_counter first_counter, second_counter;
        const VkAllocationCallbacks first = callbacks_for(first_counter);
        const VkAllocationCallbacks second = callbacks_for(second_counter);
        VkImageView one = VK_NULL_HANDLE, two = VK_NULL_HANDLE;
        first_counter.fail = true;
        CHECK(vkCreateImageView(device, &view_info, &first, &one) ==
            VK_ERROR_OUT_OF_HOST_MEMORY && !one && first_counter.live == 0);
        first_counter.fail = false;
        CHECK(vkCreateImageView(device, &view_info, &first, &one) == VK_SUCCESS && one);
        view_info.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        CHECK(vkCreateImageView(device, &view_info, &second, &two) == VK_SUCCESS && two);
        CHECK(one != two && first_counter.live == 1 && second_counter.live == 1);
        vkDestroyImageView(device, one, &first);
        CHECK(first_counter.live == 0 && second_counter.live == 1);
        if (image_first) {
            // The view handle stays valid until the application destroys it.
            vkDestroyImage(device, image, nullptr);
            CHECK(second_counter.live == 1);
            if (second_counter.live == 1) vkDestroyImageView(device, two, &second);
            CHECK(second_counter.live == 0);
        } else {
            vkDestroyImageView(device, two, &second);
            CHECK(second_counter.live == 0);
            vkDestroyImage(device, image, nullptr);
        }
        release_memory(memory);
    }
    end_section("vkCreateImageView vkDestroyImageView");
}

#ifdef OSVGPU_TEST_FAKE_KMT
extern "C" NTSTATUS osvgpu_vulkan_fixture_ensure_tiled_color(VkDevice, VkImage);

extern "C" bool osvgpu_vulkan_fixture_graphics_pipeline_state(const VkGraphicsPipelineCreateInfo &);

static void test_graphics_pipeline_chain(const VkBaseInStructure &layer_node, VkRenderPass pass = VK_NULL_HANDLE)
{
    const VkVertexInputBindingDescription binding{0, 16, VK_VERTEX_INPUT_RATE_VERTEX};
    const VkVertexInputAttributeDescription attribute{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0};
    const VkPipelineVertexInputStateCreateInfo vertex{
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, &layer_node, 0, 1, &binding, 1, &attribute};
    const VkPipelineInputAssemblyStateCreateInfo assembly{
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, &layer_node, 0,
        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    const VkViewport viewport{0, 0, 32, 24, 0, 1};
    const VkRect2D scissor{{0, 0}, {32, 24}};
    const VkPipelineViewportStateCreateInfo viewports{
        VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, &layer_node, 0, 1, &viewport, 1, &scissor};
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.pNext = &layer_node;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    samples.pNext = &layer_node;
    samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState target{};
    target.colorWriteMask = 15;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.pNext = &layer_node;
    blend.attachmentCount = 1;
    blend.pAttachments = &target;
    VkGraphicsPipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pipeline.pNext = &layer_node;
    pipeline.stageCount = 2;
    pipeline.pVertexInputState = &vertex;
    pipeline.pInputAssemblyState = &assembly;
    pipeline.pViewportState = &viewports;
    pipeline.pRasterizationState = &raster;
    pipeline.pMultisampleState = &samples;
    pipeline.pColorBlendState = &blend;
    CHECK(osvgpu_vulkan_fixture_graphics_pipeline_state(pipeline));
    if (!pass) return;

    begin_section("depth-uniform-pipeline");
    DEVICE_FN(vkCreateShaderModule); DEVICE_FN(vkDestroyShaderModule);
    DEVICE_FN(vkCreateDescriptorSetLayout); DEVICE_FN(vkDestroyDescriptorSetLayout);
    DEVICE_FN(vkCreatePipelineLayout); DEVICE_FN(vkDestroyPipelineLayout);
    DEVICE_FN(vkCreateGraphicsPipelines); DEVICE_FN(vkDestroyPipeline);
    const auto load_shader = [&](const char *path) {
        FILE *file = std::fopen(path, "rb");
        REQUIRE(file);
        uint32_t code[1024];
        const auto words = std::fread(code, sizeof(code[0]), ARRAYSIZE(code), file);
        REQUIRE(words >= 5 && std::feof(file) && !std::ferror(file));
        std::fclose(file);
        VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        info.codeSize = words * sizeof(code[0]);
        info.pCode = code;
        VkShaderModule shader{};
        REQUIRE(vkCreateShaderModule(device, &info, nullptr, &shader) == VK_SUCCESS);
        return shader;
    };
    const VkPipelineShaderStageCreateInfo stages[] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
            VK_SHADER_STAGE_VERTEX_BIT, load_shader("vertex.spv"), "copyPosition", nullptr},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
            VK_SHADER_STAGE_FRAGMENT_BIT, load_shader("uniform-combine.spv"), "shade", nullptr},
    };
    const VkDescriptorSetLayoutBinding uniform{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
        VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    const VkDescriptorSetLayoutCreateInfo set_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        nullptr, 0, 1, &uniform};
    VkDescriptorSetLayout set{};
    REQUIRE(vkCreateDescriptorSetLayout(device, &set_info, nullptr, &set) == VK_SUCCESS);
    const VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        nullptr, 0, 1, &set, 0, nullptr};
    VkPipelineLayout layout{};
    REQUIRE(vkCreatePipelineLayout(device, &layout_info, nullptr, &layout) == VK_SUCCESS);
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable = depth.depthWriteEnable = VK_TRUE;
    depth.depthCompareOp = VK_COMPARE_OP_LESS;
    pipeline.pStages = stages;
    pipeline.pDepthStencilState = &depth;
    pipeline.layout = layout;
    pipeline.renderPass = pass;
    VkPipeline handle{};
    const auto result = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pipeline, nullptr, &handle);
    const bool supported = osvgpu_fake_kmt::depth_uniform_capable;
    CHECK(result == (supported ? VK_SUCCESS : VK_ERROR_FEATURE_NOT_PRESENT));
    CHECK((handle != VK_NULL_HANDLE) == supported);
    if (handle) vkDestroyPipeline(device, handle, nullptr);
    vkDestroyPipelineLayout(device, layout, nullptr);
    vkDestroyDescriptorSetLayout(device, set, nullptr);
    for (const auto &stage : stages) vkDestroyShaderModule(device, stage.module, nullptr);
    end_section("depth and fragment uniform pipeline capability");

}

static void test_framebuffer_clear_guards()
{
    if (!osvgpu_fake_kmt::graphics_capable) return;
    begin_section("framebuffer-clear-guards");
    DEVICE_FN(vkCreateImage); DEVICE_FN(vkDestroyImage);
    DEVICE_FN(vkGetImageMemoryRequirements); DEVICE_FN(vkBindImageMemory);
    DEVICE_FN(vkCreateImageView); DEVICE_FN(vkDestroyImageView);
    DEVICE_FN(vkCreateRenderPass); DEVICE_FN(vkDestroyRenderPass);
    DEVICE_FN(vkCreateFramebuffer); DEVICE_FN(vkDestroyFramebuffer);
    DEVICE_FN(vkAllocateCommandBuffers); DEVICE_FN(vkBeginCommandBuffer);
    DEVICE_FN(vkEndCommandBuffer); DEVICE_FN(vkFreeCommandBuffers);
    DEVICE_FN(vkCmdBeginRenderPass); DEVICE_FN(vkCmdEndRenderPass);

    auto color = image_create_info(32, 24);
    color.format = VK_FORMAT_R8G8B8A8_UNORM;
    color.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    color.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage image{};
    REQUIRE(vkCreateImage(device, &color, nullptr, &image) == VK_SUCCESS);
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(device, image, &req);
    const auto memory = allocate(req.size);
    require_bindable(req);
    REQUIRE(vkBindImageMemory(device, image, memory, 0) == VK_SUCCESS);
    const auto target = osvgpu_fake_kmt::last_attachment;
    REQUIRE(target.backing && target.width == 32 && target.height == 24);
    std::memset(target.backing, 0x5a, target.bytes);
    VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view_info.image = image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = color.format;
    view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view{};
    REQUIRE(vkCreateImageView(device, &view_info, nullptr, &view) == VK_SUCCESS);
    VkBaseInStructure unknown{static_cast<VkStructureType>(0x7ffffffe), nullptr};
    view_info.pNext = &unknown;
    VkImageView extra_view{};
    CHECK(vkCreateImageView(device, &view_info, nullptr, &extra_view) == VK_SUCCESS &&
        extra_view);
    if (extra_view) vkDestroyImageView(device, extra_view, nullptr);
    extra_view = VK_NULL_HANDLE;
    unknown.pNext = &unknown;
    CHECK(vkCreateImageView(device, &view_info, nullptr, &extra_view) ==
        VK_ERROR_INITIALIZATION_FAILED && !extra_view);
    if (extra_view) vkDestroyImageView(device, extra_view, nullptr);
    const VkAttachmentDescription attachment{0, color.format, VK_SAMPLE_COUNT_1_BIT,
        VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
        VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
    const VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &ref;
    VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pass_info.attachmentCount = pass_info.subpassCount = 1;
    pass_info.pAttachments = &attachment;
    pass_info.pSubpasses = &subpass;
    VkRenderPass pass{};
    REQUIRE(vkCreateRenderPass(device, &pass_info, nullptr, &pass) == VK_SUCCESS);
    VkFramebufferCreateInfo fb_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fb_info.renderPass = pass;
    fb_info.attachmentCount = fb_info.layers = 1;
    fb_info.pAttachments = &view;
    fb_info.width = 31;
    fb_info.height = 23;
    VkFramebuffer framebuffer{};
    REQUIRE(vkCreateFramebuffer(device, &fb_info, nullptr, &framebuffer) == VK_SUCCESS);
    VkClearValue green{};
    green.color.float32[1] = green.color.float32[3] = 1;
    VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    begin.renderPass = pass;
    begin.framebuffer = framebuffer;
    begin.renderArea = {{0, 0}, {31, 23}};
    begin.clearValueCount = 1;
    begin.pClearValues = &green;

    const bool bounded = osvgpu_fake_kmt::depth_capable;
    const auto record = [&](VkCommandBuffer commands) {
        vkCmdBeginRenderPass(commands, &begin, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdEndRenderPass(commands);
    };
    if (bounded) {
        run_commands(record);
    } else {
        VkCommandBufferAllocateInfo allocation{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        allocation.commandPool = command_pool;
        allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocation.commandBufferCount = 1;
        VkCommandBuffer commands{};
        REQUIRE(vkAllocateCommandBuffers(device, &allocation, &commands) == VK_SUCCESS);
        const VkCommandBufferBeginInfo start{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        REQUIRE(vkBeginCommandBuffer(commands, &start) == VK_SUCCESS);
        record(commands);
        const VkResult ended = vkEndCommandBuffer(commands);
        CHECK(ended == VK_ERROR_INITIALIZATION_FAILED);
        vkFreeCommandBuffers(device, command_pool, 1, &commands);
        if (ended == VK_SUCCESS) run_commands(record);
    }
    const unsigned char guard[] = {0x5a, 0x5a, 0x5a, 0x5a};
    const unsigned char cleared[] = {0, 255, 0, 255};
    CHECK(!std::memcmp(target.backing + 22 * target.pitch + 30 * 4,
        bounded ? cleared : guard, 4));
    CHECK(!std::memcmp(target.backing + 22 * target.pitch + 31 * 4, guard, 4));
    CHECK(!std::memcmp(target.backing + 23 * target.pitch + 30 * 4, guard, 4));
    vkDestroyFramebuffer(device, framebuffer, nullptr);
    vkDestroyRenderPass(device, pass, nullptr);
    vkDestroyImageView(device, view, nullptr);
    vkDestroyImage(device, image, nullptr);
    release_memory(memory);
    end_section("legacy refusal and bounded framebuffer clear guards");
}

static void test_depth_attachment()
{
    begin_section("depth-attachment");
    INSTANCE_FN(vkGetPhysicalDeviceFormatProperties);
    DEVICE_FN(vkCreateImage); DEVICE_FN(vkDestroyImage);
    DEVICE_FN(vkGetImageMemoryRequirements); DEVICE_FN(vkBindImageMemory);
    DEVICE_FN(vkCreateImageView); DEVICE_FN(vkDestroyImageView);
    DEVICE_FN(vkCreateRenderPass); DEVICE_FN(vkDestroyRenderPass);
    DEVICE_FN(vkCreateFramebuffer); DEVICE_FN(vkDestroyFramebuffer);
    DEVICE_FN(vkCmdBeginRenderPass); DEVICE_FN(vkCmdEndRenderPass); DEVICE_FN(vkCmdClearAttachments);
    DEVICE_FN(vkCmdPipelineBarrier);

    const bool enabled = osvgpu_fake_kmt::depth_capable;
    VkImageCreateInfo depth = image_create_info(32, 24);
    depth.format = VK_FORMAT_D16_UNORM;
    depth.tiling = VK_IMAGE_TILING_OPTIMAL;
    depth.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    depth.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkFormatProperties features{};
    vkGetPhysicalDeviceFormatProperties(physical, depth.format, &features);
    CHECK(features.optimalTilingFeatures == (enabled ? VkFormatFeatureFlags{
        VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT} : 0u));
    CHECK(!features.linearTilingFeatures && !features.bufferFeatures);
    VkImageFormatProperties properties{};
    CHECK(query_image_format(depth.format, depth.imageType, depth.tiling, depth.usage, 0, properties) ==
        (enabled ? VK_SUCCESS : VK_ERROR_FORMAT_NOT_SUPPORTED));
    VkImage images[2]{};
    if (!enabled) {
        CHECK(vkCreateImage(device, &depth, nullptr, &images[1]) == VK_ERROR_FEATURE_NOT_PRESENT);
        end_section("D16 capability gate");
        return;
    }
    CHECK(query_image_format(depth.format, depth.imageType,
        depth.tiling, depth.usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0, properties) ==
        VK_ERROR_FORMAT_NOT_SUPPORTED);
    REQUIRE(query_image_format(depth.format, depth.imageType, depth.tiling, depth.usage, 0, properties) == VK_SUCCESS);
    CHECK(properties.maxResourceSize >= (VkDeviceSize{1} << 31));
    const VkBaseInStructure layer_node{static_cast<VkStructureType>(0x7ffffffe), nullptr};
    test_graphics_pipeline_chain(layer_node);
    depth.pNext = &layer_node;
    VkImageCreateInfo color = depth;
    color.format = VK_FORMAT_R8G8B8A8_UNORM;
    color.tiling = VK_IMAGE_TILING_LINEAR;
    color.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    const VkImageCreateInfo descriptions[] = {color, depth};
    VkBaseInStructure loop{layer_node.sType, nullptr};
    loop.pNext = &loop;
    for (auto invalid : descriptions) {
        invalid.pNext = &loop;
        VkImage image{};
        CHECK(vkCreateImage(device, &invalid, nullptr, &image) == VK_ERROR_FEATURE_NOT_PRESENT);
        CHECK(!image);
    }
    const VkImageAspectFlags aspects[] = {VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_ASPECT_DEPTH_BIT};
    VkImageView views[2]{};
    VkDeviceMemory memory[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        REQUIRE(vkCreateImage(device, &descriptions[i], nullptr, &images[i]) == VK_SUCCESS);
        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(device, images[i], &requirements);
        if (i == 1) CHECK(requirements.size == 4096 && requirements.alignment == 4096);
        memory[i] = allocate(requirements.size);
        require_bindable(requirements);
        REQUIRE(vkBindImageMemory(device, images[i], memory[i], 0) == VK_SUCCESS);
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = images[i];
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = descriptions[i].format;
        view.pNext = i == 1 ? &layer_node : nullptr;
        view.subresourceRange = {aspects[i], 0, 1, 0, 1};
        view.components = {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G,
            VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A};
        REQUIRE(vkCreateImageView(device, &view, nullptr, &views[i]) == VK_SUCCESS);
    }
    CHECK(osvgpu_fake_kmt::depth_allocations == 1);
    const VkExtent3D depth_extents[] = {{1, 1, 1}, {17, 9, 1}, {257, 129, 1}, properties.maxExtent};
    for (const auto extent : depth_extents) {
        auto edge = depth;
        edge.extent = extent;
        VkImage edge_image{};
        REQUIRE(vkCreateImage(device, &edge, nullptr, &edge_image) == VK_SUCCESS);
        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(device, edge_image, &requirements);
        const VkDeviceSize pitch = (extent.width * 2u + 63u) & ~63u;
        const VkDeviceSize rows = (extent.height + 7u) & ~7u;
        CHECK(requirements.alignment == 4096 && requirements.size ==
            ((pitch * rows + 4095u) & ~VkDeviceSize{4095}));
        const auto edge_memory = allocate(requirements.size);
        require_bindable(requirements);
        REQUIRE(vkBindImageMemory(device, edge_image, edge_memory, 0) == VK_SUCCESS);
        vkDestroyImage(device, edge_image, nullptr);
        release_memory(edge_memory);
    }
    CHECK(osvgpu_fake_kmt::depth_allocations == 5);
    osvgpu_fake_kmt::fail_tiled_create = osvgpu_fake_kmt::fail_tiled_destroy = true;
    CHECK(osvgpu_vulkan_fixture_ensure_tiled_color(device, images[0]) == STATUS_NO_MEMORY);
    CHECK(osvgpu_fake_kmt::tiled_failed_destroys == 1);
    CHECK(osvgpu_vulkan_fixture_ensure_tiled_color(device, images[0]) == STATUS_SUCCESS);
    CHECK(osvgpu_vulkan_fixture_ensure_tiled_color(device, images[0]) == STATUS_SUCCESS);
    CHECK(osvgpu_fake_kmt::tiled_creates == 2);
    const auto color_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    const auto depth_layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkAttachmentDescription attachments[2]{};
    attachments[0] = {0, color.format, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR,
        VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, color_layout};
    attachments[1] = {0, depth.format, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR,
        VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        VK_ATTACHMENT_STORE_OP_DONT_CARE, depth_layout, depth_layout};
    const VkAttachmentReference color_ref{0, color_layout}, depth_ref{1, depth_layout};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color_ref;
    subpass.pDepthStencilAttachment = &depth_ref;
    VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pass_info.attachmentCount = 2;
    pass_info.pAttachments = attachments;
    pass_info.subpassCount = 1;
    pass_info.pSubpasses = &subpass;
    VkRenderPass pass{}, compatible{};
    REQUIRE(vkCreateRenderPass(device, &pass_info, nullptr, &pass) == VK_SUCCESS);
    attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    REQUIRE(vkCreateRenderPass(device, &pass_info, nullptr, &compatible) == VK_SUCCESS);
    VkFramebufferCreateInfo framebuffer_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer_info.renderPass = compatible;
    framebuffer_info.attachmentCount = 2;
    framebuffer_info.pAttachments = views;
    framebuffer_info.width = 32;
    framebuffer_info.height = 23;
    framebuffer_info.layers = 1;
    VkFramebuffer framebuffer{};
    REQUIRE(vkCreateFramebuffer(device, &framebuffer_info, nullptr, &framebuffer) == VK_SUCCESS);
    vkDestroyRenderPass(device, compatible, nullptr);

    run_commands([&](VkCommandBuffer command) {
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout = depth_layout;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = images[1];
        barrier.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, VK_REMAINING_MIP_LEVELS,
            0, VK_REMAINING_ARRAY_LAYERS};
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        begin.pNext = &layer_node;
        begin.renderPass = pass;
        begin.framebuffer = framebuffer;
        begin.renderArea = {{1, 2}, {30, 20}};
        VkClearValue values[2]{};
        values[1].depthStencil.depth = 1.0f;
        begin.clearValueCount = 2;
        begin.pClearValues = values;
        vkCmdBeginRenderPass(command, &begin, VK_SUBPASS_CONTENTS_INLINE);
        VkClearAttachment clear{};
        clear.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        clear.clearValue.depthStencil.depth = 1.0f;
        const VkClearRect rects[] = {{{{2, 3}, {4, 5}}, 0, 1}, {{{7, 8}, {9, 10}}, 0, 1}};
        vkCmdClearAttachments(command, 1, &clear, 2, rects);
        vkCmdEndRenderPass(command);
    });
    CHECK(osvgpu_fake_kmt::depth_clears == 3);
    const int32_t bounds[][4] = {{1, 2, 31, 22}, {2, 3, 6, 8}, {7, 8, 16, 18}};
    CHECK(!std::memcmp(bounds, osvgpu_fake_kmt::depth_clear_bounds, sizeof(bounds)));
    if (osvgpu_fake_kmt::graphics_uniform_capable) test_graphics_pipeline_chain(layer_node, pass);
    vkDestroyFramebuffer(device, framebuffer, nullptr);
    vkDestroyRenderPass(device, pass, nullptr);
    for (unsigned i = 0; i < 2; ++i) {
        vkDestroyImageView(device, views[i], nullptr);
        vkDestroyImage(device, images[i], nullptr);
        release_memory(memory[i]);
    }
    end_section("D16 typed binding, compatible framebuffer and clears");
}
#endif

#include "vulkan_optimal_image_test.inc"

// ---- VK_KHR_image_format_list -------------------------------------------
// Images here are never format-mutable, so the list may be empty or name the
// image's own format. It must change nothing: not the format query, not the
// memory requirements or layout, and not the bytes copied through the image.
static void test_image_format_list()
{
    begin_section("image-format-list");
    INSTANCE_FN(vkEnumerateDeviceExtensionProperties);
    INSTANCE_FN(vkGetPhysicalDeviceImageFormatProperties2KHR);
    uint32_t count = 0;
    REQUIRE(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr) ==
        VK_SUCCESS);
    std::vector<VkExtensionProperties> available(count);
    REQUIRE(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, available.data()) ==
        VK_SUCCESS);
    unsigned listed = 0;
    for (const auto &entry : available)
        if (!std::strcmp(entry.extensionName, VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME) &&
            entry.specVersion == VK_KHR_IMAGE_FORMAT_LIST_SPEC_VERSION) ++listed;
    REQUIRE(listed == 1);

    const VkFormat r8 = VK_FORMAT_R8_UNORM, rgba = VK_FORMAT_R8G8B8A8_UNORM;
    VkImageFormatListCreateInfoKHR none{VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO_KHR};
    VkImageFormatListCreateInfoKHR own{VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO_KHR};
    own.viewFormatCount = 1;
    own.pViewFormats = &r8;
    struct shape { uint32_t width, height; VkImageType type; };
    const shape shapes[] = {{256, 32, VK_IMAGE_TYPE_2D}, {640, 1, VK_IMAGE_TYPE_1D}};
    // The image tuples the group creates, and the same query with a list.
    for (const auto &value : shapes) {
        const VkImageCreateInfo wanted = image_create_info(value.width, value.height,
            value.type);
        VkImageFormatProperties plain{};
        REQUIRE(query_image_format(wanted.format, wanted.imageType, wanted.tiling,
            wanted.usage, wanted.flags, plain) == VK_SUCCESS);
        REQUIRE(plain.maxExtent.width >= value.width &&
            plain.maxExtent.height >= value.height);
        for (const auto *chain : {&none, &own}) {
            VkPhysicalDeviceImageFormatInfo2 info{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};
            info.pNext = chain;
            info.format = wanted.format; info.type = wanted.imageType;
            info.tiling = wanted.tiling; info.usage = wanted.usage;
            info.flags = wanted.flags;
            VkImageFormatProperties2 with{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
            CHECK(vkGetPhysicalDeviceImageFormatProperties2KHR(physical, &info, &with) ==
                VK_SUCCESS);
            const auto &other = with.imageFormatProperties;
            CHECK(other.maxExtent.width == plain.maxExtent.width &&
                other.maxExtent.height == plain.maxExtent.height &&
                other.maxExtent.depth == plain.maxExtent.depth &&
                other.maxMipLevels == plain.maxMipLevels &&
                other.maxArrayLayers == plain.maxArrayLayers &&
                other.sampleCounts == plain.sampleCounts &&
                other.maxResourceSize == plain.maxResourceSize);
        }
    }

    // The group's own device, with the extension, in place of the shared one.
    const VkDevice shared = device;
    const VkQueue shared_queue = queue;
    const VkCommandPool shared_pool = command_pool;
    device = make_device({VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME,
        VK_KHR_BIND_MEMORY_2_EXTENSION_NAME, VK_KHR_MAINTENANCE1_EXTENSION_NAME,
        VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME});
    REQUIRE(device);
    {
        DEVICE_FN(vkGetDeviceQueue); DEVICE_FN(vkCreateCommandPool);
        DEVICE_FN(vkCreateImage); DEVICE_FN(vkDestroyImage);
        DEVICE_FN(vkGetImageMemoryRequirements); DEVICE_FN(vkGetImageSubresourceLayout);
        vkGetDeviceQueue(device, 0, 0, &queue);
        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        REQUIRE(queue &&
            vkCreateCommandPool(device, &pool, nullptr, &command_pool) == VK_SUCCESS);
        unsigned round_trips = 0;
        for (const auto &value : shapes) {
            const VkImageCreateInfo base = image_create_info(value.width, value.height,
                value.type);
            VkImage reference = VK_NULL_HANDLE;
            REQUIRE(vkCreateImage(device, &base, nullptr, &reference) == VK_SUCCESS);
            VkMemoryRequirements want{};
            vkGetImageMemoryRequirements(device, reference, &want);
            const VkImageSubresource subresource{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
            VkSubresourceLayout want_layout{};
            vkGetImageSubresourceLayout(device, reference, &subresource, &want_layout);
            vkDestroyImage(device, reference, nullptr);
            for (const auto *chain : {&none, &own}) {
                Image image;
                REQUIRE(image.create_image(value.width, value.height, value.type, chain));
                VkMemoryRequirements got{};
                vkGetImageMemoryRequirements(device, image.handle, &got);
                CHECK(got.size == want.size && got.alignment == want.alignment &&
                    got.memoryTypeBits == want.memoryTypeBits);
                CHECK(image.layout.offset == want_layout.offset &&
                    image.layout.size == want_layout.size &&
                    image.layout.rowPitch == want_layout.rowPitch);
                check_full_image_round_trip(image);
                image.destroy_image();
                ++round_trips;
            }
        }
        if (graphics_profile) {
            VkImageCreateInfo info = image_create_info(32, 24);
            info.format = rgba;
            info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
            info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            VkImageFormatProperties limits_of{};
            REQUIRE(query_image_format(info.format, info.imageType, info.tiling, info.usage,
                info.flags, limits_of) == VK_SUCCESS);
            REQUIRE(limits_of.maxExtent.width >= 32 && limits_of.maxExtent.height >= 24);
            VkImage plain = VK_NULL_HANDLE, listed_image = VK_NULL_HANDLE;
            REQUIRE(vkCreateImage(device, &info, nullptr, &plain) == VK_SUCCESS);
            VkImageFormatListCreateInfoKHR color = own;
            color.pViewFormats = &rgba;
            info.pNext = &color;
            REQUIRE(vkCreateImage(device, &info, nullptr, &listed_image) == VK_SUCCESS);
            VkMemoryRequirements want{}, got{};
            vkGetImageMemoryRequirements(device, plain, &want);
            vkGetImageMemoryRequirements(device, listed_image, &got);
            CHECK(got.size == want.size && got.alignment == want.alignment &&
                got.memoryTypeBits == want.memoryTypeBits);
            vkDestroyImage(device, listed_image, nullptr);
            vkDestroyImage(device, plain, nullptr);
        }
        std::printf("image-format-list round trips=%u color-attachment=%s\n", round_trips,
            graphics_profile ? "checked" : "no-graphics");
        DEVICE_FN(vkDestroyCommandPool); DEVICE_FN(vkDestroyDevice);
        vkDestroyCommandPool(device, command_pool, nullptr);
        vkDestroyDevice(device, nullptr);
    }
    device = shared;
    queue = shared_queue;
    command_pool = shared_pool;
    end_section("vkCreateImage vkGetPhysicalDeviceImageFormatProperties2KHR");
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    bool optimal_only = false, optimal_blit = false, optimal_formats = false, linear_filter = false;
#ifdef OSVGPU_TEST_FAKE_KMT
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--released-shapes")) any_shape = osvgpu_fake_kmt::fixed_copy = false;
        else if (!std::strcmp(argv[i], "--linear-filter")) {
            optimal_only = optimal_blit = optimal_formats = linear_filter = true;
            osvgpu_fake_kmt::graphics_capable = graphics_profile = true;
            osvgpu_fake_kmt::graphics_uniform_capable = true;
            osvgpu_fake_kmt::extra_adapter_bits |= OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_COPY |
                OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_BLIT | OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_FORMATS |
                OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED | OSVGPU_UMD_FEATURE2_SPIRV_INDEXED |
                OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK | OSVGPU_UMD_FEATURE2_SPIRV_RASTER_STATE |
                OSVGPU_UMD_FEATURE2_SPIRV_OUTPUT_STATE | OSVGPU_UMD_FEATURE2_SPIRV_SAMPLED |
                OSVGPU_UMD_FEATURE2_SPIRV_OPTIMAL_SAMPLED;
        } else if (!std::strcmp(argv[i], "--optimal-blit") ||
            !std::strcmp(argv[i], "--optimal-formats")) {
            optimal_formats = !std::strcmp(argv[i], "--optimal-formats");
            if (optimal_formats)
                osvgpu_fake_kmt::extra_adapter_bits |= OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_FORMATS;
            optimal_only = optimal_blit = true;
            osvgpu_fake_kmt::graphics_capable = graphics_profile = true;
            osvgpu_fake_kmt::extra_adapter_bits |= OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_COPY |
                OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_BLIT;
        } else if (!std::strcmp(argv[i], "--optimal")) {
            optimal_only = true;
            osvgpu_fake_kmt::extra_adapter_bits |= OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_COPY;
        } else if (!std::strcmp(argv[i], "--graphics"))
            osvgpu_fake_kmt::graphics_capable = graphics_profile = true;
        else if (!std::strcmp(argv[i], "--depth-resources")) {
            osvgpu_fake_kmt::graphics_uniform_capable = true;
            osvgpu_fake_kmt::depth_capable = osvgpu_fake_kmt::graphics_capable = graphics_profile = true;
        } else if (!std::strcmp(argv[i], "--depth-uniform"))
            osvgpu_fake_kmt::depth_uniform_capable = true;
        else if (!std::strcmp(argv[i], "--depth"))
            osvgpu_fake_kmt::depth_capable = osvgpu_fake_kmt::graphics_capable = graphics_profile = true;
        else { std::printf("unknown argument %s\n", argv[i]); return 2; }
    }
    create_instance_and_pick(nullptr, nullptr);
#else
    if (argc != 4 || (std::strcmp(argv[3], "transfer-only") &&
            std::strcmp(argv[3], "graphics") && std::strcmp(argv[3], "optimal") &&
            std::strcmp(argv[3], "optimal-blit") && std::strcmp(argv[3], "optimal-formats") &&
            std::strcmp(argv[3], "linear-filter") && std::strcmp(argv[3], "format-audit"))) {
        std::puts("usage: test_vulkan_images <vulkan-1.dll> <icd.dll> <transfer-only|graphics|optimal|optimal-blit|optimal-formats|linear-filter|format-audit>");
        return 2;
    }
    linear_filter = !std::strcmp(argv[3], "linear-filter");
    optimal_formats = linear_filter || !std::strcmp(argv[3], "optimal-formats");
    optimal_blit = optimal_formats || !std::strcmp(argv[3], "optimal-blit");
    optimal_only = optimal_blit || !std::strcmp(argv[3], "optimal");
    graphics_profile = optimal_only || !std::strcmp(argv[3], "graphics");
    if (!std::strcmp(argv[3], "format-audit")) graphics_profile = true;
    create_instance_and_pick(argv[1], argv[2]);
    if (!std::strcmp(argv[3], "format-audit")) {
        INSTANCE_FN(vkGetPhysicalDeviceFormatProperties);
        for (int number = 1; number <= 184; ++number) {
            VkFormatProperties props{};
            vkGetPhysicalDeviceFormatProperties(physical, static_cast<VkFormat>(number), &props);
            std::printf("FORMAT,%d,%08x,%08x,%08x\n", number, props.linearTilingFeatures,
                props.optimalTilingFeatures, props.bufferFeatures);
        }
        return failures ? 1 : 0;
    }
#endif
    if (optimal_only) {
        test_optimal_color(optimal_blit, optimal_formats, linear_filter);
        if (linear_filter) test_optimal_color(true, true, true, false);
        DEVICE_FN(vkDestroyCommandPool); DEVICE_FN(vkDestroyDevice);
        vkDestroyCommandPool(device, command_pool, nullptr);
        vkDestroyDevice(device, nullptr);
        INSTANCE_FN(vkDestroyInstance);
        vkDestroyInstance(instance, nullptr);
        CHECK(!live_allocations);
        std::printf("allocations peak=%u limit=%u live-at-end=%u\n", peak_allocations,
            limits.maxMemoryAllocationCount, live_allocations);
        std::printf("RESULT %s checks=%u failures=%u profile=optimal-color\n",
            failures ? "fail" : "pass", checks, failures);
        return failures ? 1 : 0;
    }
    check_allocation_callbacks();
    test_format_properties();
    test_image_format_properties();
    test_sparse_format_queries();
    test_dispatch();
    test_maintenance1_requirement();
    if (graphics_profile) test_samplers();
    else test_sampler_entry_points();
    test_image_objects();
    test_bind_and_layout();
    test_buffer_image_regions(true);
    test_buffer_image_regions(false);
    test_copy_image();
    test_image_format_list();
    if (graphics_profile) test_image_view_lifetimes();
    else test_image_view_entry_points();
#ifdef OSVGPU_TEST_FAKE_KMT
    test_depth_attachment();
    test_framebuffer_clear_guards();
    if (osvgpu_fake_kmt::rejected_renders) {
        ++failures;
        std::printf("FAIL fake KMT rejected %lu packets\n", osvgpu_fake_kmt::rejected_renders);
    }
    std::printf("packets=%lu outside_released_shapes=%lu shapes=%s\n",
        osvgpu_fake_kmt::renders, osvgpu_fake_kmt::unaligned_packets,
        any_shape ? "any" : "released");
    if (!any_shape && osvgpu_fake_kmt::unaligned_packets) ++failures;
#endif
    DEVICE_FN(vkDestroyCommandPool); DEVICE_FN(vkDestroyDevice);
    vkDestroyCommandPool(device, command_pool, nullptr);
    vkDestroyDevice(device, nullptr);
    INSTANCE_FN(vkDestroyInstance);
    vkDestroyInstance(instance, nullptr);
    CHECK(!live_allocations);
    std::printf("allocations peak=%u limit=%u live-at-end=%u\n", peak_allocations,
        limits.maxMemoryAllocationCount, live_allocations);
    std::printf("RESULT %s checks=%u failures=%u profile=%s\n", failures ? "fail" : "pass",
        checks, failures, graphics_profile ? "graphics" : "transfer-only");
    return failures ? 1 : 0;
}
