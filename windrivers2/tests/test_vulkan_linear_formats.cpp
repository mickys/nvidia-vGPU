// SPDX-License-Identifier: MIT
// Linear transfer images in VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8B8A8_UNORM and
// VK_FORMAT_B8G8R8A8_UNORM: format queries, creation and layout, buffer and
// image copies, vkCmdClearColorImage, VK_EXT_host_image_copy, blits (with
// format conversion), and copies and blits out of an RGBA8 color attachment.
//
// Native:  test_vulkan_linear_formats.exe <vulkan-1.dll> <icd.dll> <profile> [--icd-direct]
//              [--blend]
//   Through the Khronos loader with VK_LUNARG_direct_driver_loading;
//   --icd-direct calls the ICD without the loader. --installed uses the
//   loader's own discovery of the installed driver; <icd.dll> is then the
//   installed file. --blend, after any of these, says that the miniport was
//   built with blend state (OSVGPU_INTERNAL_SPIRV_OUTPUT_STATE=1): RGBA8 must
//   then report COLOR_ATTACHMENT_BLEND, and without --blend it must not.
// Offline: test_vulkan_linear_formats_fixture.exe <profile>, linked with the
//   fixture ICD. tests/vulkan_image_fake_kmt.hpp performs the copy packets on
//   the CPU; it executes no render pass, so offline the test itself writes the
//   bytes that the render pass would produce into the attachment.
//
// <profile> is what the miniport must turn out to be:
//   released  2026.11.27.357: transfer queue without the copy fix. Only
//             queries, creation and layouts run: most copy shapes of these
//             images are not safe on that miniport.
//   fixed     transfer queue with the copy fix
//   graphics  graphics and transfer queue, with the copy fix
//   compute   compute and transfer queue, with the copy fix
//   both      graphics, compute and transfer queue, with the copy fix
//
// All resources live in one host-visible, host-coherent allocation compared byte
// for byte with a CPU model, including the bytes between rows and resources.
// Every image is used in VK_IMAGE_LAYOUT_GENERAL, so the host may access it.
// Before each submission every byte it will write is set to a value that is not
// the expected one. The test computes expected bytes itself, from component
// values, independently of the driver's conversion code.
//
// The numbered sections use valid Vulkan only. Invalid usage is confined to the
// last section, "robustness", counted separately.
#ifdef OSVGPU_TEST_FAKE_KMT
#include "vulkan_image_fake_kmt.hpp"
#else
#include <windows.h>
#include "vulkan_native_probe.hpp"
#endif
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifdef OSVGPU_TEST_FAKE_KMT
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetInstanceProcAddr(VkInstance, const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(
    VkInstance, const osvgpu_vulkan_discovery_backend *);
#endif

#ifndef OSVGPU_TEST_FAKE_KMT
static constexpr const char *probe_name = "vulkan linear formats";
#endif

[[noreturn]] static void fatal()
{
#ifdef OSVGPU_TEST_FAKE_KMT
    std::exit(1);
#else
    vulkan_probe::stop(probe_name, 1);
#endif
}

static unsigned failures, checks, robustness_failures, robustness_checks;
static const char *section = "setup";
static unsigned section_failures, section_reports;
static void report(const char *kind, int line, const char *what)
{
    if (section_reports++ < 12)
        std::printf("%s [%s] line %d: %s\n", kind, section, line, what);
}
[[noreturn]] static void required_check_failed()
{
#ifdef OSVGPU_TEST_FAKE_KMT
    std::puts("RESULT fail");
#endif
    fatal();
}

#define CHECK(expression) do { ++checks; if (!(expression)) { \
    ++failures; ++section_failures; report("FAIL", __LINE__, #expression); } } while (0)
#define REQUIRE(expression) do { ++checks; if (!(expression)) { \
    std::printf("FATAL [%s] line %d: %s\n", section, __LINE__, #expression); \
    required_check_failed(); } } while (0)
#define ROBUST(expression) do { ++robustness_checks; if (!(expression)) { \
    ++robustness_failures; ++section_failures; report("FAIL", __LINE__, #expression); } } while (0)

static void begin_section(const char *name)
{ section = name; section_failures = section_reports = 0; }
static void end_section(const char *what)
{
    std::printf("%s [%s] %s\n", section_failures ? "FAILED" : "ok", section, what);
    std::fflush(stdout);
}

// ---- profiles -----------------------------------------------------------------
enum class profile_kind { released, fixed, graphics, compute, both };
static profile_kind profile;
static bool copy_fix() { return profile != profile_kind::released; }
static bool blend_state; // --blend; no profile name implies it
static bool has_graphics()
{ return profile == profile_kind::graphics || profile == profile_kind::both; }
static bool has_compute()
{ return profile == profile_kind::compute || profile == profile_kind::both; }

// ---- formats, as this test understands them -----------------------------------
struct Format {
    VkFormat value;
    const char *name;
    uint32_t texel;
    // Memory order: which component of (r, g, b, a) each byte holds.
    int order[4];
};
static const Format formats[3] = {
    {VK_FORMAT_R8_UNORM, "R8", 1, {0, -1, -1, -1}},
    {VK_FORMAT_R8G8B8A8_UNORM, "RGBA8", 4, {0, 1, 2, 3}},
    {VK_FORMAT_B8G8R8A8_UNORM, "BGRA8", 4, {2, 1, 0, 3}},
};
static constexpr int format_r8 = 0, format_rgba = 1, format_bgra = 2;

// ---- instance and device --------------------------------------------------------
static PFN_vkGetInstanceProcAddr gipa;
static VkInstance instance;
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static PFN_vkGetDeviceProcAddr gdpa;
static VkPhysicalDeviceMemoryProperties memory_properties;
static bool direct_icd;
// --installed: the loader finds the installed driver itself. <icd.dll> names
// the file it must have loaded.
[[maybe_unused]] static bool installed_icd;

#define INSTANCE_FN(name) auto name = reinterpret_cast<PFN_##name>(gipa(instance, #name))
#define DEVICE_FN(name) auto name = reinterpret_cast<PFN_##name>(gdpa(device, #name))

static uint32_t random_state = 0x2545f491u;
static uint8_t next_byte()
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return static_cast<uint8_t>(random_state >> 9);
}
static std::vector<uint8_t> random_bytes(size_t size)
{
    std::vector<uint8_t> result(size);
    for (auto &byte : result) byte = next_byte();
    return result;
}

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
    std::puts("mode=offline-fixture");
#else
    HMODULE icd = LoadLibraryA(icd_path);
    REQUIRE(icd);
    const auto icd_entry = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void *>(GetProcAddress(icd, "vk_icdGetInstanceProcAddr")));
    REQUIRE(icd_entry);
    VkDirectDriverLoadingInfoLUNARG driver{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    driver.pfnGetInstanceProcAddr =
        reinterpret_cast<PFN_vkGetInstanceProcAddrLUNARG>(icd_entry);
    VkDirectDriverLoadingListLUNARG list{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
    list.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
    list.driverCount = 1;
    list.pDrivers = &driver;
    if (direct_icd) {
        const auto negotiate = reinterpret_cast<PFN_vkNegotiateLoaderICDInterfaceVersion>(
            reinterpret_cast<void *>(GetProcAddress(icd,
                "vk_icdNegotiateLoaderICDInterfaceVersion")));
        uint32_t version = 7;
        REQUIRE(negotiate && negotiate(&version) == VK_SUCCESS);
        gipa = icd_entry;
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
        std::puts("mode=native loader");
    }
    char module_path[MAX_PATH]{};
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
    std::printf("device=%s api=%u.%u\n", properties.deviceName,
        VK_VERSION_MAJOR(properties.apiVersion), VK_VERSION_MINOR(properties.apiVersion));
    REQUIRE(properties.vendorID == 0x10de && properties.deviceID == 0x26b1);
}

// The device used by every section: maintenance1, and with the copy fix also
// the *2 copy commands and host image copy.
static void open_device()
{
    std::vector<const char *> extensions{VK_KHR_MAINTENANCE1_EXTENSION_NAME};
    VkPhysicalDeviceHostImageCopyFeaturesEXT host{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_FEATURES_EXT, nullptr, VK_TRUE};
    if (copy_fix())
        extensions.insert(extensions.end(), {VK_KHR_COPY_COMMANDS_2_EXTENSION_NAME,
            VK_KHR_FORMAT_FEATURE_FLAGS_2_EXTENSION_NAME,
            VK_EXT_HOST_IMAGE_COPY_EXTENSION_NAME});
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.pNext = copy_fix() ? &host : nullptr;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue_info;
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    INSTANCE_FN(vkCreateDevice);
    REQUIRE(vkCreateDevice(physical, &info, nullptr, &device) == VK_SUCCESS);
    gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(instance, "vkGetDeviceProcAddr"));
    REQUIRE(gdpa);
    DEVICE_FN(vkGetDeviceQueue);
    vkGetDeviceQueue(device, 0, 0, &queue);
    REQUIRE(queue);
}
static void close_device()
{
    DEVICE_FN(vkDestroyDevice);
    vkDestroyDevice(device, nullptr);
    device = VK_NULL_HANDLE;
}

// ---- arena ----------------------------------------------------------------------
struct Buffer { VkBuffer handle; size_t offset, size; };
struct Image {
    VkImage handle;
    const Format *format;
    size_t offset, pitch, reserved;
    uint32_t width, height;
    size_t at(uint32_t x, uint32_t y) const { return offset + y * pitch + x * format->texel; }
};

static VkImageCreateInfo image_info(const Format &format, uint32_t width, uint32_t height,
    VkImageUsageFlags usage, VkImageType type = VK_IMAGE_TYPE_2D)
{
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = type;
    info.format = format.value;
    info.extent = {width, height, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_LINEAR;
    info.usage = usage;
    info.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
    return info;
}

static constexpr VkImageUsageFlags transfer_usage =
    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
static VkImageUsageFlags all_usage()
{
    return transfer_usage | (copy_fix() ? VK_IMAGE_USAGE_HOST_TRANSFER_BIT_EXT : 0);
}

struct Arena {
    static constexpr size_t bytes = 16u << 20;
    static constexpr size_t gap = 4096;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint8_t *mapped = nullptr;
    std::vector<uint8_t> model, compared, written, read_before_write;
    struct either_byte { size_t offset; uint8_t low, high; };
    std::vector<either_byte> either;
    size_t cursor = gap;
    std::vector<VkBuffer> buffers;
    std::vector<Image> images;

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
        model = random_bytes(bytes);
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
    // Creates and binds an image; positions come from vkGetImageSubresourceLayout.
    Image add(const Format &format, const VkImageCreateInfo &info)
    {
        DEVICE_FN(vkCreateImage); DEVICE_FN(vkGetImageMemoryRequirements);
        DEVICE_FN(vkBindImageMemory); DEVICE_FN(vkGetImageSubresourceLayout);
        Image result{VK_NULL_HANDLE, &format, 0, 0, 0, info.extent.width, info.extent.height};
        const VkResult created = vkCreateImage(device, &info, nullptr, &result.handle);
        if (created != VK_SUCCESS)
            std::printf("vkCreateImage %s %ux%u usage=0x%x: %d\n", format.name,
                info.extent.width, info.extent.height, info.usage, created);
        REQUIRE(created == VK_SUCCESS);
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
        const size_t row = size_t{info.extent.width} * format.texel;
        REQUIRE(result.pitch >= row && layout.offset + (info.extent.height - 1) * result.pitch +
            row <= requirements.size);
        REQUIRE(layout.size >= (info.extent.height - 1) * result.pitch + row);
        // Only texel bytes of the image's memory are compared.
        std::memset(compared.data() + binding, 0, result.reserved);
        for (uint32_t y = 0; y < info.extent.height; ++y)
            std::memset(compared.data() + result.at(0, y), 1, row);
        images.push_back(result);
        return result;
    }
    Image image(const Format &format, uint32_t width, uint32_t height,
        VkImageType type = VK_IMAGE_TYPE_2D)
    {
        return add(format, image_info(format, width, height, all_usage(), type));
    }
    void expect(size_t offset, uint8_t value)
    {
        if (read_before_write[offset]) {
            std::printf("FATAL test error: byte %zu is read, then written\n", offset);
            fatal();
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
    // The byte a queue command would read.
    uint8_t read(size_t offset)
    {
        if (!written[offset]) read_before_write[offset] = 1;
        return model[offset];
    }
    void copy(size_t source, size_t destination, size_t size)
    {
        for (size_t i = 0; i < size; ++i) expect(destination + i, read(source + i));
    }
    void seed()
    {
        for (size_t i = 0; i < bytes; ++i)
            if (written[i]) mapped[i] = static_cast<uint8_t>(~model[i]);
        for (const auto &byte : either) {
            uint8_t other = static_cast<uint8_t>(byte.low + 97);
            if (other == byte.high) ++other;
            mapped[byte.offset] = other;
        }
    }
    // Writes bytes through the mapping, as the application may in GENERAL.
    void host_write(size_t offset, uint8_t value) { mapped[offset] = model[offset] = value; }
    bool matches(const std::string &label)
    {
        for (const auto &byte : either)
            if (mapped[byte.offset] == byte.high) model[byte.offset] = byte.high;
        either.clear();
        std::memset(written.data(), 0, bytes);
        std::memset(read_before_write.data(), 0, bytes);
        size_t differences = 0, first = 0;
        for (size_t i = 0; i < bytes; ++i)
            if (compared[i] && mapped[i] != model[i]) { if (!differences++) first = i; }
        if (!differences) return true;
        std::printf("%s: %zu bytes differ, first at %zu: got %02x expected %02x\n",
            label.c_str(), differences, first, mapped[first], model[first]);
        for (const Image &item : images)
            if (first >= item.offset && first < item.offset + item.reserved)
                std::printf("  in a %s %ux%u image at row %zu byte %zu\n", item.format->name,
                    item.width, item.height, (first - item.offset) / item.pitch,
                    (first - item.offset) % item.pitch);
        for (size_t i = 0; i < bytes; ++i) if (compared[i]) model[i] = mapped[i];
        return false;
    }
    void destroy()
    {
        DEVICE_FN(vkDestroyBuffer); DEVICE_FN(vkDestroyImage); DEVICE_FN(vkFreeMemory);
        for (VkBuffer item : buffers) vkDestroyBuffer(device, item, nullptr);
        for (const Image &item : images) vkDestroyImage(device, item.handle, nullptr);
        vkFreeMemory(device, memory, nullptr);
        buffers.clear(); images.clear(); cursor = gap;
    }
};

// ---- commands -------------------------------------------------------------------
struct Commands {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer buffer = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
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
        REQUIRE(vkAllocateCommandBuffers(device, &info, &buffer) == VK_SUCCESS);
        VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        REQUIRE(vkCreateFence(device, &fence_info, nullptr, &fence) == VK_SUCCESS);
    }
    void barrier(VkPipelineStageFlags from, VkAccessFlags available,
        VkPipelineStageFlags to, VkAccessFlags visible)
    {
        DEVICE_FN(vkCmdPipelineBarrier);
        VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        memory.srcAccessMask = available;
        memory.dstAccessMask = visible;
        vkCmdPipelineBarrier(buffer, from, to, 0, 1, &memory, 0, nullptr, 0, nullptr);
    }
    // Between two transfer commands that touch the same bytes.
    void next()
    {
        barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
    }
    void begin()
    {
        DEVICE_FN(vkBeginCommandBuffer); DEVICE_FN(vkResetCommandBuffer);
        REQUIRE(vkResetCommandBuffer(buffer, 0) == VK_SUCCESS);
        VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        REQUIRE(vkBeginCommandBuffer(buffer, &info) == VK_SUCCESS);
        barrier(VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
    }
    VkResult finish()
    {
        DEVICE_FN(vkEndCommandBuffer);
        barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT | VK_ACCESS_HOST_WRITE_BIT);
        return vkEndCommandBuffer(buffer);
    }
    VkResult submit()
    {
        DEVICE_FN(vkQueueSubmit); DEVICE_FN(vkWaitForFences); DEVICE_FN(vkResetFences);
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.commandBufferCount = 1;
        info.pCommandBuffers = &buffer;
        VkResult result = vkQueueSubmit(queue, 1, &info, fence);
        if (result == VK_SUCCESS)
            result = vkWaitForFences(device, 1, &fence, VK_TRUE, 30000000000ull);
        if (result == VK_SUCCESS) result = vkResetFences(device, 1, &fence);
        return result;
    }
    // Ends, submits and compares. A refused recording or a failed submission is
    // a failure; a lost device ends the program.
    bool run(Arena &arena, const std::string &label)
    {
        const VkResult ended = finish();
        if (ended != VK_SUCCESS) {
            std::printf("%s: vkEndCommandBuffer=%d\n", label.c_str(), ended);
            std::memset(arena.written.data(), 0, Arena::bytes);
            arena.either.clear();
            // The model took the writes that will not happen.
            std::memcpy(arena.model.data(), arena.mapped, Arena::bytes);
            std::memset(arena.read_before_write.data(), 0, Arena::bytes);
            return false;
        }
        arena.seed();
        const VkResult result = submit();
        if (result != VK_SUCCESS) {
            std::printf("%s: submit/wait=%d\n", label.c_str(), result);
            REQUIRE(result != VK_ERROR_DEVICE_LOST);
        }
        return arena.matches(label) && result == VK_SUCCESS;
    }
    void destroy()
    {
        DEVICE_FN(vkDestroyCommandPool); DEVICE_FN(vkDestroyFence);
        vkDestroyFence(device, fence, nullptr);
        vkDestroyCommandPool(device, pool, nullptr);
    }
};

static void make_general(Commands &commands, Arena &arena, size_t first = 0)
{
    commands.begin();
    DEVICE_FN(vkCmdPipelineBarrier);
    for (size_t i = first; i < arena.images.size(); ++i) {
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
        barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = arena.images[i].handle;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(commands.buffer, VK_PIPELINE_STAGE_HOST_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    }
    REQUIRE(commands.run(arena, "preinitialized -> general"));
}

static const VkImageSubresourceLayers whole_layers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};

// ---- models ---------------------------------------------------------------------
static void model_upload(Arena &arena, const Buffer &buffer, const Image &image,
    const VkBufferImageCopy &region)
{
    const size_t texel = image.format->texel;
    const size_t row = region.bufferRowLength ? region.bufferRowLength : region.imageExtent.width;
    for (uint32_t y = 0; y < region.imageExtent.height; ++y)
        arena.copy(buffer.offset + region.bufferOffset + y * row * texel,
            image.at(region.imageOffset.x, region.imageOffset.y + y),
            region.imageExtent.width * texel);
}
static void model_download(Arena &arena, const Image &image, const Buffer &buffer,
    const VkBufferImageCopy &region)
{
    const size_t texel = image.format->texel;
    const size_t row = region.bufferRowLength ? region.bufferRowLength : region.imageExtent.width;
    for (uint32_t y = 0; y < region.imageExtent.height; ++y)
        arena.copy(image.at(region.imageOffset.x, region.imageOffset.y + y),
            buffer.offset + region.bufferOffset + y * row * texel,
            region.imageExtent.width * texel);
}
// Copies move bytes unchanged, also between RGBA8 and BGRA8.
static void model_image_copy(Arena &arena, const Image &from, const Image &to,
    const VkImageCopy &region)
{
    for (uint32_t y = 0; y < region.extent.height; ++y)
        arena.copy(from.at(region.srcOffset.x, region.srcOffset.y + y),
            to.at(region.dstOffset.x, region.dstOffset.y + y),
            region.extent.width * from.format->texel);
}

// One texel's components (r, g, b, a) as read from `bytes`; a missing
// component reads as 0, and a missing alpha as 1.
static void decode(const Format &format, const uint8_t *bytes, uint8_t rgba[4])
{
    rgba[0] = rgba[1] = rgba[2] = 0;
    rgba[3] = 255;
    for (uint32_t i = 0; i < format.texel; ++i) rgba[format.order[i]] = bytes[i];
}

// The source index of destination index `at`: the specification's
// u = src0 + (at + 1/2 - dst0) * (src1 - src0) / (dst1 - dst0), rounded down.
// The test uses only regions where no destination centre maps onto a texel
// boundary, so each expected texel is the only permitted nearest one.
static int nearest(int at, int source0, int source1, int destination0, int destination1)
{
    const double u = source0 + (at + 0.5 - destination0) *
        static_cast<double>(source1 - source0) / (destination1 - destination0);
    const double down = static_cast<double>(static_cast<long long>(u));
    if (u - down < 1e-9 || down + 1 - u < 1e-9) {
        std::printf("FATAL test error: ambiguous nearest texel %f\n", u);
        fatal();
    }
    return static_cast<int>(down);
}
static void model_blit(Arena &arena, const Image &from, const Image &to, const VkImageBlit &region)
{
    const VkOffset3D *s = region.srcOffsets, *d = region.dstOffsets;
    const int x0 = d[0].x < d[1].x ? d[0].x : d[1].x, x1 = d[0].x < d[1].x ? d[1].x : d[0].x;
    const int y0 = d[0].y < d[1].y ? d[0].y : d[1].y, y1 = d[0].y < d[1].y ? d[1].y : d[0].y;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
            const int sx = nearest(x, s[0].x, s[1].x, d[0].x, d[1].x);
            const int sy = nearest(y, s[0].y, s[1].y, d[0].y, d[1].y);
            uint8_t bytes[4]{}, rgba[4];
            for (uint32_t i = 0; i < from.format->texel; ++i)
                bytes[i] = arena.read(from.at(sx, sy) + i);
            decode(*from.format, bytes, rgba);
            for (uint32_t i = 0; i < to.format->texel; ++i)
                arena.expect(to.at(x, y) + i, rgba[to.format->order[i]]);
        }
}

// The texels of a clear. Each component is clamped and scaled by 255; where that
// is not a whole number, either neighbour is allowed.
static void model_clear(Arena &arena, const Image &image, const float color[4])
{
    uint8_t low[4], high[4];
    for (int c = 0; c < 4; ++c) {
        const double value = color[c] < 0.0f ? 0.0 : color[c] > 1.0f ? 1.0 :
            static_cast<double>(color[c]);
        const double scaled = value * 255.0;
        low[c] = static_cast<uint8_t>(static_cast<int>(scaled));
        high[c] = static_cast<uint8_t>(low[c] + (scaled > low[c] ? 1 : 0));
    }
    for (uint32_t y = 0; y < image.height; ++y)
        for (uint32_t x = 0; x < image.width; ++x)
            for (uint32_t i = 0; i < image.format->texel; ++i)
                arena.expect_either(image.at(x, y) + i, low[image.format->order[i]],
                    high[image.format->order[i]]);
}

// ---- 1. format queries ----------------------------------------------------------
static void test_queries()
{
    begin_section("queries");
    INSTANCE_FN(vkGetPhysicalDeviceFormatProperties);
    INSTANCE_FN(vkGetPhysicalDeviceFormatProperties2KHR);
    INSTANCE_FN(vkGetPhysicalDeviceImageFormatProperties);
    INSTANCE_FN(vkGetPhysicalDeviceImageFormatProperties2KHR);
    INSTANCE_FN(vkGetPhysicalDeviceQueueFamilyProperties);
    uint32_t families = 1;
    VkQueueFamilyProperties family{};
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, &family);
    std::printf("queue flags=0x%x\n", family.queueFlags);
    REQUIRE(family.queueFlags == (VkQueueFlags{VK_QUEUE_TRANSFER_BIT} |
        (has_graphics() ? VkQueueFlags{VK_QUEUE_GRAPHICS_BIT} : VkQueueFlags{0}) |
        (has_compute() ? VkQueueFlags{VK_QUEUE_COMPUTE_BIT} : VkQueueFlags{0})));
    const VkFormatFeatureFlags copy_bits = VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
        VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    // A blit needs a graphics queue and the copy fix.
    const VkFormatFeatureFlags blit_bits = has_graphics() && copy_fix() ?
        VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT : 0;
    // A miniport with the sampled path samples all three formats. The fixture
    // build has its own private R8 profile instead.
    bool sampling = false;
#ifndef OSVGPU_TEST_FAKE_KMT
    {
        VkFormatProperties properties{};
        vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM, &properties);
        sampling = has_graphics() &&
            (properties.linearTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0;
    }
#endif
    for (const Format &format : formats) {
        VkFormatProperties properties{};
        vkGetPhysicalDeviceFormatProperties(physical, format.value, &properties);
        VkFormatFeatureFlags expected = copy_bits | blit_bits;
        if (sampling)
            expected |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        if (format.value == VK_FORMAT_R8G8B8A8_UNORM && has_graphics())
            expected |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
        // --blend: the adapter's miniport was built with blend state.
        if (format.value == VK_FORMAT_R8G8B8A8_UNORM && has_graphics() && blend_state)
            expected |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
        VkFormatFeatureFlags actual = properties.linearTilingFeatures;
#ifdef OSVGPU_TEST_FAKE_KMT
        // The fixture build's private sampled profile for R8.
        if (format.value == VK_FORMAT_R8_UNORM)
            actual &= ~VkFormatFeatureFlags{VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT};
#endif
        std::printf("%s linear=0x%x expected=0x%x optimal=0x%x buffer=0x%x\n", format.name,
            properties.linearTilingFeatures, expected, properties.optimalTilingFeatures,
            properties.bufferFeatures);
        CHECK(actual == expected);
        // The sampled path also reads uniform texel buffers.
        CHECK(!properties.optimalTilingFeatures && properties.bufferFeatures ==
            (sampling ? VkFormatFeatureFlags{VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT}
                : VkFormatFeatureFlags{0}));
        if (copy_fix()) {
            // 64-bit flags: the same bits, plus host transfer.
            VkFormatProperties3KHR wide{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3_KHR};
            VkFormatProperties2KHR two{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2_KHR, &wide, {}};
            vkGetPhysicalDeviceFormatProperties2KHR(physical, format.value, &two);
            CHECK(two.formatProperties.linearTilingFeatures == properties.linearTilingFeatures);
            CHECK(wide.linearTilingFeatures & VK_FORMAT_FEATURE_2_HOST_IMAGE_TRANSFER_BIT_EXT);
#ifdef OSVGPU_TEST_FAKE_KMT
            if (format.value != VK_FORMAT_R8_UNORM)
#endif
                CHECK(wide.linearTilingFeatures == (VkFormatFeatureFlags2KHR{
                    properties.linearTilingFeatures} |
                    VK_FORMAT_FEATURE_2_HOST_IMAGE_TRANSFER_BIT_EXT));
        }
        // Image format queries: exactly the transfer usages, with host transfer
        // where the extension is offered, and the RGBA8 color attachment.
        struct Case { VkImageUsageFlags usage; bool supported; };
        const VkImageUsageFlags src = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        const VkImageUsageFlags dst = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        const VkImageUsageFlags host = VK_IMAGE_USAGE_HOST_TRANSFER_BIT_EXT;
        const VkImageUsageFlags color = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        const bool rgba = format.value == VK_FORMAT_R8G8B8A8_UNORM;
#ifdef OSVGPU_TEST_FAKE_KMT
        // The fixture build accepts host transfer usage for its private profile.
        const bool host_usage_offered = true;
#else
        const bool host_usage_offered = copy_fix();
#endif
        const Case cases[] = {{src, true}, {dst, true}, {src | dst, true},
            {src | host, host_usage_offered}, {dst | host, host_usage_offered},
            {src | dst | host, host_usage_offered},
            {color, rgba && has_graphics()}, {color | src, rgba && has_graphics()},
            {color | dst, false}, {VK_IMAGE_USAGE_STORAGE_BIT, false},
#ifndef OSVGPU_TEST_FAKE_KMT
            {VK_IMAGE_USAGE_SAMPLED_BIT, sampling},
#endif
        };
        for (const VkImageType type : {VK_IMAGE_TYPE_1D, VK_IMAGE_TYPE_2D, VK_IMAGE_TYPE_3D})
            for (const Case &item : cases) {
                const bool attachment = item.usage & color;
                // Attachments and sampled images are 2D.
                const bool wanted = item.supported && type != VK_IMAGE_TYPE_3D &&
                    !((attachment || (item.usage & VK_IMAGE_USAGE_SAMPLED_BIT)) &&
                        type != VK_IMAGE_TYPE_2D);
                VkImageFormatProperties out{};
                const VkResult result = vkGetPhysicalDeviceImageFormatProperties(physical,
                    format.value, type, VK_IMAGE_TILING_LINEAR, item.usage, 0, &out);
                if (result != (wanted ? VK_SUCCESS : VK_ERROR_FORMAT_NOT_SUPPORTED))
                    std::printf("%s type=%d usage=0x%x: result=%d\n", format.name, type,
                        item.usage, result);
                CHECK(result == (wanted ? VK_SUCCESS : VK_ERROR_FORMAT_NOT_SUPPORTED));
                const VkPhysicalDeviceImageFormatInfo2KHR query{
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2_KHR, nullptr,
                    format.value, type, VK_IMAGE_TILING_LINEAR, item.usage, 0};
                VkImageFormatProperties2KHR two{
                    VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2_KHR, nullptr, {}};
                CHECK(vkGetPhysicalDeviceImageFormatProperties2KHR(physical, &query, &two) ==
                    result);
                if (result == VK_SUCCESS && wanted) {
                    CHECK(!std::memcmp(&two.imageFormatProperties, &out, sizeof(out)));
                    CHECK(out.sampleCounts == VK_SAMPLE_COUNT_1_BIT && out.maxMipLevels == 1 &&
                        out.maxArrayLayers == 1 && out.maxExtent.depth == 1);
                    CHECK(type == VK_IMAGE_TYPE_1D ? out.maxExtent.height == 1 : true);
                    if (!attachment) {
                        CHECK(out.maxExtent.width >= 4096);
                        // A row of the largest width fits the resource limit.
                        CHECK(uint64_t{out.maxExtent.width} * format.texel <=
                            out.maxResourceSize);
                    }
                }
            }
        VkImageFormatProperties out{};
        CHECK(vkGetPhysicalDeviceImageFormatProperties(physical, format.value,
            VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, src | dst, 0, &out) ==
            VK_ERROR_FORMAT_NOT_SUPPORTED);
    }
    // The sRGB forms would need the transfer function in clears and blits.
    for (const VkFormat srgb : {VK_FORMAT_R8_SRGB, VK_FORMAT_R8G8B8A8_SRGB,
             VK_FORMAT_B8G8R8A8_SRGB}) {
        VkFormatProperties properties{};
        vkGetPhysicalDeviceFormatProperties(physical, srgb, &properties);
        CHECK(!properties.linearTilingFeatures && !properties.optimalTilingFeatures);
        VkImageFormatProperties out{};
        CHECK(vkGetPhysicalDeviceImageFormatProperties(physical, srgb, VK_IMAGE_TYPE_2D,
            VK_IMAGE_TILING_LINEAR, transfer_usage, 0, &out) == VK_ERROR_FORMAT_NOT_SUPPORTED);
    }
    end_section("format and image format properties report the three UNORM linear formats");
}

// ---- 2. creation and layout -----------------------------------------------------
static void test_layout()
{
    begin_section("layout");
    DEVICE_FN(vkCreateImage); DEVICE_FN(vkDestroyImage); DEVICE_FN(vkGetImageSubresourceLayout);
    DEVICE_FN(vkGetImageMemoryRequirements);
    PFN_vkGetImageSubresourceLayout2EXT layout2 = nullptr;
    if (copy_fix()) layout2 = reinterpret_cast<PFN_vkGetImageSubresourceLayout2EXT>(
        gdpa(device, "vkGetImageSubresourceLayout2EXT"));
    const struct { VkImageType type; uint32_t width, height; } shapes[] = {
        {VK_IMAGE_TYPE_2D, 1, 1}, {VK_IMAGE_TYPE_2D, 31, 3}, {VK_IMAGE_TYPE_2D, 33, 7},
        {VK_IMAGE_TYPE_2D, 37, 19}, {VK_IMAGE_TYPE_2D, 129, 2}, {VK_IMAGE_TYPE_2D, 4097, 3},
        {VK_IMAGE_TYPE_1D, 33, 1}, {VK_IMAGE_TYPE_2D, 17001, 3}};
    for (const Format &format : formats)
        for (const auto &shape : shapes) {
            const VkImageCreateInfo info = image_info(format, shape.width, shape.height,
                all_usage(), shape.type);
            VkImage image = VK_NULL_HANDLE;
            const VkResult created = vkCreateImage(device, &info, nullptr, &image);
            if (created != VK_SUCCESS)
                std::printf("%s %ux%u: vkCreateImage=%d\n", format.name, shape.width,
                    shape.height, created);
            CHECK(created == VK_SUCCESS);
            if (created != VK_SUCCESS) continue;
            const VkImageSubresource subresource{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
            VkSubresourceLayout layout{};
            vkGetImageSubresourceLayout(device, image, &subresource, &layout);
            VkMemoryRequirements requirements{};
            vkGetImageMemoryRequirements(device, image, &requirements);
            const uint64_t row = uint64_t{shape.width} * format.texel;
            CHECK(layout.rowPitch >= row);
            CHECK(layout.size >= (shape.height - 1) * layout.rowPitch + row);
            CHECK(requirements.size >= layout.offset + layout.size);
            if (layout2) {
                VkSubresourceHostMemcpySizeEXT size{
                    VK_STRUCTURE_TYPE_SUBRESOURCE_HOST_MEMCPY_SIZE_EXT};
                VkSubresourceLayout2EXT two{VK_STRUCTURE_TYPE_SUBRESOURCE_LAYOUT_2_EXT, &size,
                    {}};
                const VkImageSubresource2EXT query{VK_STRUCTURE_TYPE_IMAGE_SUBRESOURCE_2_EXT,
                    nullptr, subresource};
                layout2(device, image, &query, &two);
                CHECK(two.subresourceLayout.rowPitch == layout.rowPitch &&
                    two.subresourceLayout.size == layout.size && size.size == layout.size);
            }
            vkDestroyImage(device, image, nullptr);
        }
    end_section("vkCreateImage vkGetImageSubresourceLayout vkGetImageMemoryRequirements "
        "for pitches that are not multiples of 128");
}

// The row pitch the copies below rely on is checked by them: a pitch that did
// not match where the GPU writes would move bytes in the compared memory.
struct Set {
    Image a, b, line, wide, wide2;
};
static Set make_set(Arena &arena, const Format &format)
{
    return {arena.image(format, 37, 19), arena.image(format, 41, 13),
        arena.image(format, 4099, 1, VK_IMAGE_TYPE_1D), arena.image(format, 17001, 3),
        arena.image(format, 17001, 3)};
}

// ---- 3. buffer <-> image --------------------------------------------------------
static VkBufferImageCopy region_of(VkDeviceSize offset, uint32_t row_length, int x, int y,
    uint32_t width, uint32_t height)
{
    return {offset, row_length, 0, whole_layers, {x, y, 0}, {width, height, 1}};
}
static VkBufferImageCopy2KHR to_two(const VkBufferImageCopy &r)
{
    return {VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2_KHR, nullptr, r.bufferOffset,
        r.bufferRowLength, r.bufferImageHeight, r.imageSubresource, r.imageOffset,
        r.imageExtent};
}

static void test_buffer_image()
{
    begin_section("buffer-image");
    DEVICE_FN(vkCmdCopyBufferToImage); DEVICE_FN(vkCmdCopyImageToBuffer);
    DEVICE_FN(vkCmdCopyBufferToImage2KHR); DEVICE_FN(vkCmdCopyImageToBuffer2KHR);
    for (const Format &format : formats) {
        Arena arena; arena.create();
        const Set set = make_set(arena, format);
        const Buffer source = arena.buffer(1u << 19), result = arena.buffer(1u << 19);
        Commands commands; commands.create();
        make_general(commands, arena);
        const uint32_t t = format.texel;
        // The smallest legal offsets that are not multiples of 128: a multiple of
        // the texel size, and on a transfer-only queue also of four.
        const bool shader_queue = has_graphics() || has_compute();
        const VkDeviceSize odd = shader_queue ? t * 3 : (t == 4 ? 12 : 12);
        const VkDeviceSize far_offset = 30000 + (shader_queue ? t : 4);
        const std::string name = format.name;
        // Upload: two regions with a padded row length and an offset image, and 1D.
        {
            const VkBufferImageCopy regions[2] = {region_of(odd, 43, 3, 2, 31, 7),
                region_of(far_offset, 0, 5, 11, 29, 8)};
            const VkBufferImageCopy line = region_of(60000 + odd, 0, 1, 0, 4097, 1);
            commands.begin();
            vkCmdCopyBufferToImage(commands.buffer, source.handle, set.a.handle,
                VK_IMAGE_LAYOUT_GENERAL, 2, regions);
            vkCmdCopyBufferToImage(commands.buffer, source.handle, set.line.handle,
                VK_IMAGE_LAYOUT_GENERAL, 1, &line);
            for (const auto &r : regions) model_upload(arena, source, set.a, r);
            model_upload(arena, source, set.line, line);
            CHECK(commands.run(arena, name + " upload"));
        }
        // Download from what the upload wrote.
        {
            const VkBufferImageCopy regions[2] = {region_of(odd, 39, 1, 1, 35, 17),
                region_of(far_offset, 0, 0, 0, 37, 19)};
            const VkBufferImageCopy line = region_of(60000 + odd, 0, 0, 0, 4099, 1);
            commands.begin();
            vkCmdCopyImageToBuffer(commands.buffer, set.a.handle, VK_IMAGE_LAYOUT_GENERAL,
                result.handle, 2, regions);
            vkCmdCopyImageToBuffer(commands.buffer, set.line.handle, VK_IMAGE_LAYOUT_GENERAL,
                result.handle, 1, &line);
            for (const auto &r : regions) model_download(arena, set.a, result, r);
            model_download(arena, set.line, result, line);
            CHECK(commands.run(arena, name + " download"));
        }
        // Rows longer than one copy packet (68004 bytes for the 4-byte formats
        // and 17001 for R8), then the same through the KHR commands.
        {
            const VkBufferImageCopy up = region_of(100000 + odd, 0, 0, 0, 17001, 3);
            const VkBufferImageCopy down = region_of(100000 + odd, 17005, 1, 1, 16999, 2);
            commands.begin();
            vkCmdCopyBufferToImage(commands.buffer, source.handle, set.wide.handle,
                VK_IMAGE_LAYOUT_GENERAL, 1, &up);
            commands.next();
            vkCmdCopyImageToBuffer(commands.buffer, set.wide.handle, VK_IMAGE_LAYOUT_GENERAL,
                result.handle, 1, &down);
            model_upload(arena, source, set.wide, up);
            model_download(arena, set.wide, result, down);
            CHECK(commands.run(arena, name + " long rows"));
        }
        {
            const VkBufferImageCopy up = region_of(odd, 33, 2, 3, 31, 9);
            const VkBufferImageCopy down = region_of(odd + 1000 * t, 45, 2, 3, 33, 9);
            const VkBufferImageCopy2KHR up2 = to_two(up), down2 = to_two(down);
            const VkCopyBufferToImageInfo2KHR up_info{
                VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2_KHR, nullptr, source.handle,
                set.b.handle, VK_IMAGE_LAYOUT_GENERAL, 1, &up2};
            const VkCopyImageToBufferInfo2KHR down_info{
                VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2_KHR, nullptr, set.b.handle,
                VK_IMAGE_LAYOUT_GENERAL, result.handle, 1, &down2};
            commands.begin();
            vkCmdCopyBufferToImage2KHR(commands.buffer, &up_info);
            commands.next();
            vkCmdCopyImageToBuffer2KHR(commands.buffer, &down_info);
            model_upload(arena, source, set.b, up);
            model_download(arena, set.b, result, down);
            CHECK(commands.run(arena, name + " KHR forms"));
        }
        commands.destroy();
        arena.destroy();
    }
    end_section("vkCmdCopyBufferToImage vkCmdCopyImageToBuffer (+2KHR), byte-exact for "
        "R8, RGBA8, BGRA8");
}

// ---- 4. image -> image ----------------------------------------------------------
static void test_image_image()
{
    begin_section("image-image");
    DEVICE_FN(vkCmdCopyImage); DEVICE_FN(vkCmdCopyImage2KHR);
    // Every pair with equal texel size; RGBA8 <-> BGRA8 copies bytes unchanged.
    const int pairs[5][2] = {{format_r8, format_r8}, {format_rgba, format_rgba},
        {format_bgra, format_bgra}, {format_rgba, format_bgra}, {format_bgra, format_rgba}};
    for (const auto &pair : pairs) {
        const Format &from = formats[pair[0]], &to = formats[pair[1]];
        Arena arena; arena.create();
        const Image a = arena.image(from, 37, 19), b = arena.image(to, 41, 23);
        const Image wide = arena.image(from, 17001, 3), wide_out = arena.image(to, 17001, 3);
        Commands commands; commands.create();
        make_general(commands, arena);
        const std::string name = std::string(from.name) + " to " + to.name;
        const VkImageCopy regions[2] = {
            {whole_layers, {1, 2, 0}, whole_layers, {5, 3, 0}, {31, 11, 1}},
            {whole_layers, {0, 14, 0}, whole_layers, {2, 17, 0}, {37, 5, 1}}};
        const VkImageCopy long_rows{whole_layers, {1, 0, 0}, whole_layers, {0, 0, 0},
            {17000, 3, 1}};
        commands.begin();
        vkCmdCopyImage(commands.buffer, a.handle, VK_IMAGE_LAYOUT_GENERAL, b.handle,
            VK_IMAGE_LAYOUT_GENERAL, 2, regions);
        vkCmdCopyImage(commands.buffer, wide.handle, VK_IMAGE_LAYOUT_GENERAL, wide_out.handle,
            VK_IMAGE_LAYOUT_GENERAL, 1, &long_rows);
        for (const auto &r : regions) model_image_copy(arena, a, b, r);
        model_image_copy(arena, wide, wide_out, long_rows);
        CHECK(commands.run(arena, name));
        if (&from == &to) {
            // Disjoint rectangles of one image.
            const VkImageCopy within{whole_layers, {1, 1, 0}, whole_layers, {19, 9, 0},
                {17, 7, 1}};
            const VkImageCopy2KHR within2{VK_STRUCTURE_TYPE_IMAGE_COPY_2_KHR, nullptr,
                within.srcSubresource, within.srcOffset, within.dstSubresource,
                within.dstOffset, within.extent};
            const VkCopyImageInfo2KHR info{VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2_KHR, nullptr,
                a.handle, VK_IMAGE_LAYOUT_GENERAL, a.handle, VK_IMAGE_LAYOUT_GENERAL, 1,
                &within2};
            commands.begin();
            vkCmdCopyImage2KHR(commands.buffer, &info);
            model_image_copy(arena, a, a, within);
            CHECK(commands.run(arena, name + " within one image"));
        }
        commands.destroy();
        arena.destroy();
    }
    end_section("vkCmdCopyImage vkCmdCopyImage2KHR for equal texel sizes");
}

// ---- 5. vkCmdClearColorImage ----------------------------------------------------
static void test_clear()
{
    begin_section("clear");
    DEVICE_FN(vkCmdClearColorImage);
    REQUIRE(vkCmdClearColorImage);
    Arena arena; arena.create();
    std::vector<Image> targets;
    for (const Format &format : formats) {
        targets.push_back(arena.image(format, 33, 7));
        targets.push_back(arena.image(format, 17001, 2));
        targets.push_back(arena.image(format, 129, 1, VK_IMAGE_TYPE_1D));
    }
    const Buffer readback = arena.buffer(33 * 7 * 4);
    Commands commands; commands.create();
    make_general(commands, arena);
    const float infinity = __builtin_huge_valf();
    // Each of the first five has one result per component; each sets a
    // different component pattern, so a swapped or dropped channel shows.
    const float colors[][4] = {{1, 0, 0, 1}, {0, 1, 0, 0}, {0, 0, 1, 1}, {1, 1, 0, 0},
        {2.0f, -1.0f, infinity, -infinity}, {0.25f, 0.5f, 0.75f, 0.2f},
        {200.0f / 255.0f, 1.0f / 255.0f, 128.0f / 255.0f, 77.0f / 255.0f}};
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    for (size_t c = 0; c < sizeof(colors) / sizeof(colors[0]); ++c) {
        commands.begin();
        for (const Image &target : targets) {
            VkClearColorValue value{};
            std::memcpy(value.float32, colors[c], sizeof(value.float32));
            vkCmdClearColorImage(commands.buffer, target.handle, VK_IMAGE_LAYOUT_GENERAL,
                &value, 1, &range);
            model_clear(arena, target, colors[c]);
        }
        CHECK(commands.run(arena, "clear color " + std::to_string(c)));
    }
    // A later copy reads cleared texels: BGRA8 stores blue first.
    {
        DEVICE_FN(vkCmdCopyImageToBuffer);
        const Image &bgra = targets[6];
        VkClearColorValue value{{1.0f, 0.0f, 0.0f, 1.0f}};
        const VkBufferImageCopy whole = region_of(0, 0, 0, 0, 33, 7);
        commands.begin();
        vkCmdClearColorImage(commands.buffer, bgra.handle, VK_IMAGE_LAYOUT_GENERAL, &value, 1,
            &range);
        commands.next();
        vkCmdCopyImageToBuffer(commands.buffer, bgra.handle, VK_IMAGE_LAYOUT_GENERAL,
            readback.handle, 1, &whole);
        const uint8_t texel[4] = {0, 0, 255, 255};
        for (uint32_t i = 0; i < 33 * 7 * 4; ++i) {
            const size_t y = i / (33 * 4), x = i % (33 * 4);
            arena.expect(bgra.at(0, static_cast<uint32_t>(y)) + x, texel[i % 4]);
            arena.expect(readback.offset + i, texel[i % 4]);
        }
        CHECK(commands.run(arena, "red in BGRA8"));
    }
    commands.destroy();
    arena.destroy();
    end_section("vkCmdClearColorImage, byte-exact channel order for R8, RGBA8, BGRA8");
}

// ---- 6. VK_EXT_host_image_copy --------------------------------------------------
static void test_host_copies()
{
    begin_section("host-copy");
    DEVICE_FN(vkCopyMemoryToImageEXT); DEVICE_FN(vkCopyImageToMemoryEXT);
    DEVICE_FN(vkCopyImageToImageEXT); DEVICE_FN(vkTransitionImageLayoutEXT);
    DEVICE_FN(vkGetImageSubresourceLayout2EXT); DEVICE_FN(vkCmdCopyImageToBuffer);
    REQUIRE(vkCopyMemoryToImageEXT && vkCopyImageToMemoryEXT && vkCopyImageToImageEXT &&
        vkTransitionImageLayoutEXT && vkGetImageSubresourceLayout2EXT);
    for (const Format &format : formats) {
        Arena arena; arena.create();
        const Image a = arena.image(format, 37, 19), b = arena.image(format, 37, 19);
        const Image c = arena.image(format, 37, 19);
        const Buffer back = arena.buffer(37 * 19 * 4);
        Commands commands; commands.create();
        const std::string name = format.name;
        const uint32_t t = format.texel;
        VkHostImageLayoutTransitionInfoEXT transitions[3];
        const Image *all[3] = {&a, &b, &c};
        for (int i = 0; i < 3; ++i)
            transitions[i] = {VK_STRUCTURE_TYPE_HOST_IMAGE_LAYOUT_TRANSITION_INFO_EXT, nullptr,
                all[i]->handle, VK_IMAGE_LAYOUT_PREINITIALIZED, VK_IMAGE_LAYOUT_GENERAL,
                {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        CHECK(vkTransitionImageLayoutEXT(device, 3, transitions) == VK_SUCCESS);
        // Memory to image from an odd address with a padded row.
        {
            const std::vector<uint8_t> host = random_bytes(64 * 1024);
            const VkMemoryToImageCopyEXT region{VK_STRUCTURE_TYPE_MEMORY_TO_IMAGE_COPY_EXT,
                nullptr, host.data() + 3, 41, 0, whole_layers, {3, 2, 0}, {31, 13, 1}};
            const VkCopyMemoryToImageInfoEXT info{
                VK_STRUCTURE_TYPE_COPY_MEMORY_TO_IMAGE_INFO_EXT, nullptr, 0, a.handle,
                VK_IMAGE_LAYOUT_GENERAL, 1, &region};
            const VkResult result = vkCopyMemoryToImageEXT(device, &info);
            CHECK(result == VK_SUCCESS);
            if (result == VK_SUCCESS)
                for (uint32_t y = 0; y < 13; ++y)
                    std::memcpy(&arena.model[a.at(3, 2 + y)], host.data() + 3 + y * 41 * t,
                        31 * t);
            CHECK(arena.matches(name + " host upload"));
        }
        // Image to memory to an odd address; the bytes around it stay.
        {
            std::vector<uint8_t> host(64 * 1024, 0x5a), expected(host);
            const VkImageToMemoryCopyEXT region{VK_STRUCTURE_TYPE_IMAGE_TO_MEMORY_COPY_EXT,
                nullptr, host.data() + 5, 39, 0, whole_layers, {1, 1, 0}, {35, 17, 1}};
            const VkCopyImageToMemoryInfoEXT info{
                VK_STRUCTURE_TYPE_COPY_IMAGE_TO_MEMORY_INFO_EXT, nullptr, 0, a.handle,
                VK_IMAGE_LAYOUT_GENERAL, 1, &region};
            const VkResult result = vkCopyImageToMemoryEXT(device, &info);
            CHECK(result == VK_SUCCESS);
            for (uint32_t y = 0; y < 17; ++y)
                std::memcpy(expected.data() + 5 + y * 39 * t, &arena.model[a.at(1, 1 + y)],
                    35 * t);
            CHECK(host == expected);
        }
        // Image to image on the host.
        {
            const VkImageCopy2KHR region{VK_STRUCTURE_TYPE_IMAGE_COPY_2_KHR, nullptr,
                whole_layers, {3, 1, 0}, whole_layers, {1, 5, 0}, {31, 13, 1}};
            const VkCopyImageToImageInfoEXT info{
                VK_STRUCTURE_TYPE_COPY_IMAGE_TO_IMAGE_INFO_EXT, nullptr, 0, a.handle,
                VK_IMAGE_LAYOUT_GENERAL, b.handle, VK_IMAGE_LAYOUT_GENERAL, 1, &region};
            const VkResult result = vkCopyImageToImageEXT(device, &info);
            CHECK(result == VK_SUCCESS);
            if (result == VK_SUCCESS)
                for (uint32_t y = 0; y < 13; ++y)
                    std::memcpy(&arena.model[b.at(1, 5 + y)], &arena.model[a.at(3, 1 + y)],
                        31 * t);
            CHECK(arena.matches(name + " host image to image"));
        }
        // VK_HOST_IMAGE_COPY_MEMCPY: the size of the layout query, and a round
        // trip into a second image of the same creation parameters.
        {
            VkSubresourceHostMemcpySizeEXT size{
                VK_STRUCTURE_TYPE_SUBRESOURCE_HOST_MEMCPY_SIZE_EXT};
            VkSubresourceLayout2EXT layout{VK_STRUCTURE_TYPE_SUBRESOURCE_LAYOUT_2_EXT, &size,
                {}};
            const VkImageSubresource2EXT subresource{
                VK_STRUCTURE_TYPE_IMAGE_SUBRESOURCE_2_EXT, nullptr,
                {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0}};
            vkGetImageSubresourceLayout2EXT(device, a.handle, &subresource, &layout);
            CHECK(size.size >= uint64_t{18} * a.pitch + 37 * t && size.size <= a.reserved);
            std::vector<uint8_t> raw(static_cast<size_t>(size.size) + 1, 0x33);
            const VkImageToMemoryCopyEXT down{VK_STRUCTURE_TYPE_IMAGE_TO_MEMORY_COPY_EXT,
                nullptr, raw.data(), 0, 0, whole_layers, {0, 0, 0}, {37, 19, 1}};
            const VkCopyImageToMemoryInfoEXT down_info{
                VK_STRUCTURE_TYPE_COPY_IMAGE_TO_MEMORY_INFO_EXT, nullptr,
                VK_HOST_IMAGE_COPY_MEMCPY_BIT_EXT, a.handle, VK_IMAGE_LAYOUT_GENERAL, 1,
                &down};
            CHECK(vkCopyImageToMemoryEXT(device, &down_info) == VK_SUCCESS);
            CHECK(raw.back() == 0x33);
            const VkMemoryToImageCopyEXT up{VK_STRUCTURE_TYPE_MEMORY_TO_IMAGE_COPY_EXT,
                nullptr, raw.data(), 0, 0, whole_layers, {0, 0, 0}, {37, 19, 1}};
            const VkCopyMemoryToImageInfoEXT up_info{
                VK_STRUCTURE_TYPE_COPY_MEMORY_TO_IMAGE_INFO_EXT, nullptr,
                VK_HOST_IMAGE_COPY_MEMCPY_BIT_EXT, c.handle, VK_IMAGE_LAYOUT_GENERAL, 1, &up};
            CHECK(vkCopyMemoryToImageEXT(device, &up_info) == VK_SUCCESS);
            for (uint32_t y = 0; y < 19; ++y)
                std::memcpy(&arena.model[c.at(0, y)], &arena.model[a.at(0, y)], 37 * t);
            CHECK(arena.matches(name + " memcpy round trip"));
        }
        // The GPU reads what the host wrote.
        {
            const VkBufferImageCopy whole = region_of(0, 0, 0, 0, 37, 19);
            commands.begin();
            vkCmdCopyImageToBuffer(commands.buffer, b.handle, VK_IMAGE_LAYOUT_GENERAL,
                back.handle, 1, &whole);
            model_download(arena, b, back, whole);
            CHECK(commands.run(arena, name + " GPU readback"));
        }
        commands.destroy();
        arena.destroy();
    }
    end_section("vkCopyMemoryToImageEXT vkCopyImageToMemoryEXT vkCopyImageToImageEXT "
        "vkTransitionImageLayoutEXT vkGetImageSubresourceLayout2EXT for the three formats");
}

// ---- 7. blits -------------------------------------------------------------------
static void test_blits()
{
    begin_section("blit");
    DEVICE_FN(vkCmdBlitImage); DEVICE_FN(vkCmdBlitImage2KHR);
    REQUIRE(vkCmdBlitImage && vkCmdBlitImage2KHR);
    // Every pair: each format reports BLIT_SRC and BLIT_DST, and all three are
    // UNORM, so each can be blitted into each.
    for (int s = 0; s < 3; ++s)
        for (int d = 0; d < 3; ++d) {
            const Format &from = formats[s], &to = formats[d];
            Arena arena; arena.create();
            const Image a = arena.image(from, 29, 11), b = arena.image(to, 61, 23);
            const Image c = arena.image(to, 61, 23);
            Commands commands; commands.create();
            make_general(commands, arena);
            const std::string name = std::string(from.name) + " blit to " + to.name;
            // Unscaled with offsets, then enlarged and mirrored in x. The source
            // extents are odd, so no destination centre falls on a texel edge.
            const VkImageBlit plain{whole_layers, {{1, 1, 0}, {28, 10, 1}}, whole_layers,
                {{5, 3, 0}, {32, 12, 1}}};
            const VkImageBlit scaled{whole_layers, {{0, 0, 0}, {29, 11, 1}}, whole_layers,
                {{59, 2, 0}, {12, 21, 1}}};
            commands.begin();
            vkCmdBlitImage(commands.buffer, a.handle, VK_IMAGE_LAYOUT_GENERAL, b.handle,
                VK_IMAGE_LAYOUT_GENERAL, 1, &plain, VK_FILTER_NEAREST);
            model_blit(arena, a, b, plain);
            CHECK(commands.run(arena, name + " unscaled"));
            const VkImageBlit2KHR two{VK_STRUCTURE_TYPE_IMAGE_BLIT_2_KHR, nullptr,
                scaled.srcSubresource, {scaled.srcOffsets[0], scaled.srcOffsets[1]},
                scaled.dstSubresource, {scaled.dstOffsets[0], scaled.dstOffsets[1]}};
            const VkBlitImageInfo2KHR info{VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2_KHR, nullptr,
                a.handle, VK_IMAGE_LAYOUT_GENERAL, c.handle, VK_IMAGE_LAYOUT_GENERAL, 1, &two,
                VK_FILTER_NEAREST};
            commands.begin();
            vkCmdBlitImage2KHR(commands.buffer, &info);
            model_blit(arena, a, c, scaled);
            CHECK(commands.run(arena, name + " scaled, mirrored, 2KHR"));
            commands.destroy();
            arena.destroy();
        }
    // Rows longer than one packet with a channel swap, two regions in one call
    // with an earlier copy in the same submission, and one image to itself.
    {
        Arena arena; arena.create();
        const Image a = arena.image(formats[format_rgba], 17001, 2);
        const Image b = arena.image(formats[format_bgra], 17001, 2);
        const Image c = arena.image(formats[format_bgra], 37, 19);
        const Image d = arena.image(formats[format_rgba], 37, 19);
        const Buffer source = arena.buffer(37 * 19 * 4);
        Commands commands; commands.create();
        make_general(commands, arena);
        const VkImageBlit long_rows{whole_layers, {{0, 0, 0}, {17001, 2, 1}}, whole_layers,
            {{0, 0, 0}, {17001, 2, 1}}};
        commands.begin();
        vkCmdBlitImage(commands.buffer, a.handle, VK_IMAGE_LAYOUT_GENERAL, b.handle,
            VK_IMAGE_LAYOUT_GENERAL, 1, &long_rows, VK_FILTER_NEAREST);
        model_blit(arena, a, b, long_rows);
        CHECK(commands.run(arena, "long RGBA8 to BGRA8 rows"));
        DEVICE_FN(vkCmdCopyBufferToImage);
        const VkBufferImageCopy up = region_of(0, 0, 0, 0, 37, 19);
        const VkImageBlit swaps[2] = {
            {whole_layers, {{0, 0, 0}, {17, 19, 1}}, whole_layers, {{0, 0, 0}, {17, 19, 1}}},
            {whole_layers, {{17, 0, 0}, {37, 19, 1}}, whole_layers, {{37, 19, 0}, {17, 0, 1}}}};
        commands.begin();
        vkCmdCopyBufferToImage(commands.buffer, source.handle, c.handle,
            VK_IMAGE_LAYOUT_GENERAL, 1, &up);
        model_upload(arena, source, c, up);
        commands.next();
        vkCmdBlitImage(commands.buffer, c.handle, VK_IMAGE_LAYOUT_GENERAL, d.handle,
            VK_IMAGE_LAYOUT_GENERAL, 2, swaps, VK_FILTER_NEAREST);
        for (const auto &region : swaps) model_blit(arena, c, d, region);
        CHECK(commands.run(arena, "copy, then two BGRA8 to RGBA8 regions"));
        const VkImageBlit self{whole_layers, {{0, 0, 0}, {15, 9, 1}}, whole_layers,
            {{16, 10, 0}, {37, 19, 1}}};
        commands.begin();
        vkCmdBlitImage(commands.buffer, d.handle, VK_IMAGE_LAYOUT_GENERAL, d.handle,
            VK_IMAGE_LAYOUT_GENERAL, 1, &self, VK_FILTER_NEAREST);
        model_blit(arena, d, d, self);
        CHECK(commands.run(arena, "RGBA8 onto itself"));
        commands.destroy();
        arena.destroy();
    }
    end_section("vkCmdBlitImage vkCmdBlitImage2KHR between all pairs of R8, RGBA8, BGRA8");
}

// ---- 8. reading an RGBA8 color attachment ---------------------------------------
// A linear RGBA8 image with a color attachment use has its own allocation layout.
// A render pass clears it red and then clears one rectangle to cyan; transfers
// then read it.
static constexpr uint32_t target_width = 48, target_height = 32;
static const VkRect2D target_rect{{5, 3}, {17, 9}};
static void attachment_texel(uint32_t x, uint32_t y, uint8_t rgba[4])
{
    const bool inside = x >= 5 && x < 22 && y >= 3 && y < 12;
    rgba[0] = inside ? 0 : 255;
    rgba[1] = rgba[2] = inside ? 255 : 0;
    rgba[3] = 255;
}

static void test_attachment_source()
{
    begin_section("attachment-source");
    DEVICE_FN(vkCreateImageView); DEVICE_FN(vkDestroyImageView);
    DEVICE_FN(vkCreateRenderPass); DEVICE_FN(vkDestroyRenderPass);
    DEVICE_FN(vkCreateFramebuffer); DEVICE_FN(vkDestroyFramebuffer);
    DEVICE_FN(vkCmdBeginRenderPass); DEVICE_FN(vkCmdEndRenderPass);
    DEVICE_FN(vkCmdClearAttachments); DEVICE_FN(vkCmdCopyImage);
    DEVICE_FN(vkCmdCopyImageToBuffer); DEVICE_FN(vkCmdBlitImage);
    REQUIRE(vkCreateRenderPass && vkCmdBeginRenderPass && vkCmdClearAttachments);
    Arena arena; arena.create();
    const Format &rgba = formats[format_rgba];
    VkImageCreateInfo info = image_info(rgba, target_width, target_height,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    const Image attachment = arena.add(rgba, info);
    // The render pass writes the attachment; only transfers' results are compared.
    for (uint32_t y = 0; y < target_height; ++y)
        std::memset(arena.compared.data() + attachment.at(0, y), 0, target_width * 4);
    const Image copy_rgba = arena.image(rgba, 53, 35);
    const Image copy_bgra = arena.image(formats[format_bgra], 53, 35);
    const Image blit_bgra = arena.image(formats[format_bgra], 53, 35);
    const Image blit_r8 = arena.image(formats[format_r8], 53, 35);
    const Image blit_scaled = arena.image(rgba, 97, 61);
    const Buffer readback = arena.buffer(target_width * target_height * 4 + 64);
    Commands commands; commands.create();
    make_general(commands, arena, 1);

    VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view_info.image = attachment.handle;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = rgba.value;
    view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view = VK_NULL_HANDLE;
    REQUIRE(vkCreateImageView(device, &view_info, nullptr, &view) == VK_SUCCESS);
    VkAttachmentDescription description{};
    description.format = rgba.value;
    description.samples = VK_SAMPLE_COUNT_1_BIT;
    description.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    description.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    description.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    description.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    // The render pass path of this driver ends in TRANSFER_SRC_OPTIMAL or the
    // color layout; the transfers below read it in TRANSFER_SRC_OPTIMAL.
    description.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    const VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &reference;
    const VkSubpassDependency leave{0, VK_SUBPASS_EXTERNAL,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, 0};
    VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pass_info.attachmentCount = 1;
    pass_info.pAttachments = &description;
    pass_info.subpassCount = 1;
    pass_info.pSubpasses = &subpass;
    pass_info.dependencyCount = 1;
    pass_info.pDependencies = &leave;
    VkRenderPass pass = VK_NULL_HANDLE;
    REQUIRE(vkCreateRenderPass(device, &pass_info, nullptr, &pass) == VK_SUCCESS);
    VkFramebufferCreateInfo framebuffer_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer_info.renderPass = pass;
    framebuffer_info.attachmentCount = 1;
    framebuffer_info.pAttachments = &view;
    framebuffer_info.width = target_width;
    framebuffer_info.height = target_height;
    framebuffer_info.layers = 1;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    REQUIRE(vkCreateFramebuffer(device, &framebuffer_info, nullptr, &framebuffer) ==
        VK_SUCCESS);
#ifdef OSVGPU_TEST_FAKE_KMT
    // The fake executes no render pass: stand in for its result.
    for (uint32_t y = 0; y < target_height; ++y)
        for (uint32_t x = 0; x < target_width; ++x) {
            uint8_t texel[4];
            attachment_texel(x, y, texel);
            std::memcpy(arena.mapped + attachment.at(x, y), texel, 4);
        }
    const unsigned long locks_before = osvgpu_fake_kmt::locks;
#endif
    // The model of the attachment, which the transfers below read.
    for (uint32_t y = 0; y < target_height; ++y)
        for (uint32_t x = 0; x < target_width; ++x) {
            uint8_t texel[4];
            attachment_texel(x, y, texel);
            std::memcpy(arena.model.data() + attachment.at(x, y), texel, 4);
        }

    const VkImageCopy copy{whole_layers, {1, 1, 0}, whole_layers, {4, 2, 0}, {45, 29, 1}};
    const VkImageBlit blit{whole_layers, {{1, 1, 0}, {46, 30, 1}}, whole_layers,
        {{4, 2, 0}, {49, 31, 1}}};
    const VkImageBlit scaled{whole_layers, {{0, 0, 0}, {47, 31, 1}}, whole_layers,
        {{95, 2, 0}, {3, 59, 1}}};
    const VkBufferImageCopy download = region_of(0, 0, 0, 0, target_width, target_height);
    commands.begin();
    {
        VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        begin.renderPass = pass;
        begin.framebuffer = framebuffer;
        begin.renderArea = {{0, 0}, {target_width, target_height}};
        VkClearValue red{};
        red.color.float32[0] = red.color.float32[3] = 1.0f;
        begin.clearValueCount = 1;
        begin.pClearValues = &red;
        vkCmdBeginRenderPass(commands.buffer, &begin, VK_SUBPASS_CONTENTS_INLINE);
        VkClearAttachment cyan{VK_IMAGE_ASPECT_COLOR_BIT, 0, {}};
        cyan.clearValue.color.float32[1] = cyan.clearValue.color.float32[2] =
            cyan.clearValue.color.float32[3] = 1.0f;
        const VkClearRect rect{target_rect, 0, 1};
        vkCmdClearAttachments(commands.buffer, 1, &cyan, 1, &rect);
        vkCmdEndRenderPass(commands.buffer);
    }
    vkCmdCopyImage(commands.buffer, attachment.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        copy_rgba.handle, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    vkCmdCopyImage(commands.buffer, attachment.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        copy_bgra.handle, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    vkCmdBlitImage(commands.buffer, attachment.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        blit_bgra.handle, VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_NEAREST);
    vkCmdBlitImage(commands.buffer, attachment.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        blit_r8.handle, VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_NEAREST);
    vkCmdBlitImage(commands.buffer, attachment.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        blit_scaled.handle, VK_IMAGE_LAYOUT_GENERAL, 1, &scaled, VK_FILTER_NEAREST);
    vkCmdCopyImageToBuffer(commands.buffer, attachment.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        readback.handle, 1, &download);
    model_image_copy(arena, attachment, copy_rgba, copy);
    // A copy into BGRA8 keeps the bytes; the blit into BGRA8 swaps red and blue.
    model_image_copy(arena, attachment, copy_bgra, copy);
    model_blit(arena, attachment, blit_bgra, blit);
    model_blit(arena, attachment, blit_r8, blit);
    model_blit(arena, attachment, blit_scaled, scaled);
    model_download(arena, attachment, readback, download);
    CHECK(commands.run(arena, "attachment to copies, blits and a buffer"));
#ifdef OSVGPU_TEST_FAKE_KMT
    CHECK(osvgpu_fake_kmt::locks > locks_before &&
        osvgpu_fake_kmt::locks == osvgpu_fake_kmt::unlocks);
#endif
    vkDestroyFramebuffer(device, framebuffer, nullptr);
    vkDestroyRenderPass(device, pass, nullptr);
    vkDestroyImageView(device, view, nullptr);
    commands.destroy();
    arena.destroy();
    end_section("vkCmdCopyImage vkCmdBlitImage vkCmdCopyImageToBuffer from an RGBA8 color "
        "attachment");
}

// ---- robustness: invalid usage ---------------------------------------------------
static void test_robustness()
{
    begin_section("robustness");
    open_device();
    DEVICE_FN(vkCmdCopyImage); DEVICE_FN(vkCmdCopyBufferToImage);
    DEVICE_FN(vkCreateImage); DEVICE_FN(vkDestroyImage);
    Arena arena; arena.create();
    const Image r8 = arena.image(formats[format_r8], 32, 8);
    const Image rgba = arena.image(formats[format_rgba], 32, 8);
    const Image bgra = arena.image(formats[format_bgra], 32, 8);
    const Buffer buffer = arena.buffer(4096);
    Commands commands; commands.create();
    make_general(commands, arena);
    const auto refused = [&](const char *what, auto record) {
        commands.begin();
        record();
        const VkResult ended = commands.finish();
        if (ended == VK_SUCCESS) std::printf("%s was recorded\n", what);
        ROBUST(ended != VK_SUCCESS);
        std::memset(arena.written.data(), 0, Arena::bytes);
    };
    // A texel of one byte and one of four are not copy-compatible.
    for (const auto &pair : {std::pair<const Image *, const Image *>{&r8, &rgba},
             {&bgra, &r8}})
        refused("a copy between texel sizes", [&] {
            const VkImageCopy region{whole_layers, {0, 0, 0}, whole_layers, {0, 0, 0},
                {4, 4, 1}};
            vkCmdCopyImage(commands.buffer, pair.first->handle, VK_IMAGE_LAYOUT_GENERAL,
                pair.second->handle, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
        });
    if (copy_fix())
        for (const VkDeviceSize offset : {VkDeviceSize{1}, VkDeviceSize{2}, VkDeviceSize{6}})
            refused("a 4-byte copy at an offset that splits a texel", [&] {
                const VkBufferImageCopy region = region_of(offset, 0, 0, 0, 4, 4);
                vkCmdCopyBufferToImage(commands.buffer, buffer.handle, rgba.handle,
                    VK_IMAGE_LAYOUT_GENERAL, 1, &region);
            });
#ifdef OSVGPU_TEST_FAKE_KMT
    refused("a same-image copy whose source and destination unions overlap", [&] {
        const VkImageCopy regions[] = {
            {whole_layers, {0, 0, 0}, whole_layers, {8, 0, 0}, {4, 4, 1}},
            {whole_layers, {16, 0, 0}, whole_layers, {2, 0, 0}, {4, 4, 1}},
        };
        vkCmdCopyImage(commands.buffer, rgba.handle, VK_IMAGE_LAYOUT_GENERAL,
            rgba.handle, VK_IMAGE_LAYOUT_GENERAL, 2, regions);
    });
#endif
    refused("a buffer too small for four-byte texels", [&] {
        const VkBufferImageCopy region = region_of(3900, 0, 0, 0, 32, 8);
        vkCmdCopyBufferToImage(commands.buffer, buffer.handle, bgra.handle,
            VK_IMAGE_LAYOUT_GENERAL, 1, &region);
    });
    for (const VkFormat srgb : {VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_B8G8R8A8_SRGB}) {
        VkImageCreateInfo info = image_info(formats[format_rgba], 8, 8, transfer_usage);
        info.format = srgb;
        VkImage image = VK_NULL_HANDLE;
        ROBUST(vkCreateImage(device, &info, nullptr, &image) != VK_SUCCESS && !image);
        if (image) vkDestroyImage(device, image, nullptr);
    }
    ROBUST(arena.matches("after refused commands"));
    commands.destroy();
    arena.destroy();
    close_device();
    end_section("invalid calls are refused (no conformance claim)");
}

// Keep the staging buffer small while writing and reading all 64 MiB.
static void test_large_image(bool full_cube)
{
    begin_section(full_cube ? "4096x4096 six-face RGBA8 cube" : "4096x4096 RGBA8 backing");
    constexpr uint32_t edge = 4096;
    constexpr uint32_t stripe_rows = 64;
    constexpr uint32_t row_bytes = edge * 4;
    constexpr uint32_t stripe_bytes = stripe_rows * row_bytes;
    constexpr uint32_t source_y = 1023, destination_y = 2047;
    constexpr uint32_t copy_rows = 2;
    static_assert((source_y + 1) * row_bytes == (16u << 20));
    static_assert((destination_y + 1) * row_bytes == (32u << 20));
    DEVICE_FN(vkAllocateMemory); DEVICE_FN(vkFreeMemory);
    DEVICE_FN(vkCreateImage); DEVICE_FN(vkDestroyImage);
    DEVICE_FN(vkGetImageMemoryRequirements); DEVICE_FN(vkBindImageMemory);
    DEVICE_FN(vkCreateBuffer); DEVICE_FN(vkDestroyBuffer);
    DEVICE_FN(vkGetBufferMemoryRequirements); DEVICE_FN(vkBindBufferMemory);
    DEVICE_FN(vkMapMemory); DEVICE_FN(vkUnmapMemory);
    DEVICE_FN(vkCmdPipelineBarrier); DEVICE_FN(vkCmdCopyBufferToImage);
    DEVICE_FN(vkCmdCopyImageToBuffer); DEVICE_FN(vkCmdCopyImage);

    auto allocate = [&](const VkMemoryRequirements &req) {
        VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        info.allocationSize = req.size;
        constexpr auto flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        while (info.memoryTypeIndex < memory_properties.memoryTypeCount &&
            (!(req.memoryTypeBits & (1u << info.memoryTypeIndex)) ||
             (memory_properties.memoryTypes[info.memoryTypeIndex].propertyFlags & flags) != flags))
            ++info.memoryTypeIndex;
        REQUIRE(info.memoryTypeIndex < memory_properties.memoryTypeCount);
        VkDeviceMemory memory = VK_NULL_HANDLE;
        REQUIRE(vkAllocateMemory(device, &info, nullptr, &memory) == VK_SUCCESS);
        return memory;
    };

    INSTANCE_FN(vkGetPhysicalDeviceImageFormatProperties);
    INSTANCE_FN(vkGetPhysicalDeviceProperties);
    const uint32_t face_count = full_cube ? 6 : 1;
    const VkImageCreateFlags flags = full_cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    if (full_cube) {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(physical, &properties);
        CHECK(properties.limits.maxImageDimensionCube == edge);
    }
    VkImageFormatProperties limits{};
    REQUIRE(vkGetPhysicalDeviceImageFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM,
        VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, transfer_usage, flags, &limits) == VK_SUCCESS);
    CHECK(limits.maxExtent.width >= edge && limits.maxExtent.height >= edge);
    CHECK(limits.maxResourceSize >= uint64_t{row_bytes} * edge * face_count);
    CHECK(limits.maxArrayLayers >= face_count);
    auto info = image_info(formats[format_rgba], edge, edge, transfer_usage);
    info.flags = flags;
    info.arrayLayers = face_count;
    VkImage image = VK_NULL_HANDLE;
    REQUIRE(vkCreateImage(device, &info, nullptr, &image) == VK_SUCCESS);
    VkMemoryRequirements image_req{};
    vkGetImageMemoryRequirements(device, image, &image_req);
    CHECK(image_req.size >= uint64_t{row_bytes} * edge * face_count);
    VkDeviceMemory image_memory = allocate(image_req);
    REQUIRE(vkBindImageMemory(device, image, image_memory, 0) == VK_SUCCESS);
    VkImage target = image;
    VkDeviceMemory target_memory = VK_NULL_HANDLE;
    if (full_cube) {
        info.flags = 0;
        info.arrayLayers = 1;
        REQUIRE(vkCreateImage(device, &info, nullptr, &target) == VK_SUCCESS);
        VkMemoryRequirements target_req{};
        vkGetImageMemoryRequirements(device, target, &target_req);
        target_memory = allocate(target_req);
        REQUIRE(vkBindImageMemory(device, target, target_memory, 0) == VK_SUCCESS);
    }

    VkBufferCreateInfo buffer_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer_info.size = stripe_bytes;
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buffer = VK_NULL_HANDLE;
    REQUIRE(vkCreateBuffer(device, &buffer_info, nullptr, &buffer) == VK_SUCCESS);
    VkMemoryRequirements buffer_req{};
    vkGetBufferMemoryRequirements(device, buffer, &buffer_req);
    VkDeviceMemory buffer_memory = allocate(buffer_req);
    REQUIRE(vkBindBufferMemory(device, buffer, buffer_memory, 0) == VK_SUCCESS);
    void *mapped = nullptr;
    REQUIRE(vkMapMemory(device, buffer_memory, 0, stripe_bytes, 0, &mapped) == VK_SUCCESS);
    auto *bytes = static_cast<uint8_t *>(mapped);
    auto pattern = [](uint32_t y, uint32_t x) {
        const uint32_t value = (y * row_bytes + x) * 0x9e3779b9u;
        return static_cast<uint8_t>((value ^ (value >> 13) ^ (value >> 25)) & 0x7fu);
    };

    Commands commands;
    commands.create();
    commands.begin();
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
    barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, face_count};
    vkCmdPipelineBarrier(commands.buffer, VK_PIPELINE_STAGE_HOST_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    if (full_cube) {
        barrier.image = target;
        barrier.subresourceRange.layerCount = 1;
        vkCmdPipelineBarrier(commands.buffer, VK_PIPELINE_STAGE_HOST_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    }
    auto submit = [&] {
        REQUIRE(commands.finish() == VK_SUCCESS);
        REQUIRE(commands.submit() == VK_SUCCESS);
    };
    submit();
    for (uint32_t y = 0; y < edge; y += stripe_rows) {
        for (uint32_t i = 0; i < stripe_bytes; ++i)
            bytes[i] = pattern(y + i / row_bytes, i % row_bytes);
        auto region = region_of(0, 0, 0, y, edge, stripe_rows);
        region.imageSubresource.baseArrayLayer = face_count - 1;
        commands.begin();
        vkCmdCopyBufferToImage(commands.buffer, buffer, image, VK_IMAGE_LAYOUT_GENERAL,
            1, &region);
        submit();
    }

    auto readback = [&](bool after_copy) {
        size_t mismatches = 0;
        for (uint32_t y = 0; y < edge; y += stripe_rows) {
            std::memset(bytes, 0xff, stripe_bytes);
            const auto region = region_of(0, 0, 0, y, edge, stripe_rows);
            commands.begin();
            vkCmdCopyImageToBuffer(commands.buffer, target, VK_IMAGE_LAYOUT_GENERAL,
                buffer, 1, &region);
            submit();
            for (uint32_t i = 0; i < stripe_bytes; ++i) {
                const uint32_t row = y + i / row_bytes;
                const uint32_t expected_row = !full_cube && after_copy && row >= destination_y &&
                    row - destination_y < copy_rows ? source_y + row - destination_y : row;
                if (bytes[i] != pattern(expected_row, i % row_bytes) && mismatches++ == 0)
                    std::printf("First mismatch at row %u byte %u after_copy=%d\n",
                        row, i % row_bytes, after_copy);
            }
        }
        CHECK(mismatches == 0);
    };
    if (!full_cube) readback(false);
    VkImageCopy copy{whole_layers, {0, source_y, 0},
        whole_layers, {0, destination_y, 0}, {edge, copy_rows, 1}};
    if (full_cube) {
        copy.srcSubresource.baseArrayLayer = face_count - 1;
        copy.srcOffset = copy.dstOffset = {};
        copy.extent = {edge, edge, 1};
    }
    commands.begin();
    vkCmdCopyImage(commands.buffer, image, VK_IMAGE_LAYOUT_GENERAL, target,
        VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    submit();
    readback(true);
    commands.destroy();
    vkUnmapMemory(device, buffer_memory);
    vkDestroyBuffer(device, buffer, nullptr);
    vkFreeMemory(device, buffer_memory, nullptr);
    if (full_cube) {
        vkDestroyImage(device, target, nullptr);
        vkFreeMemory(device, target_memory, nullptr);
    }
    vkDestroyImage(device, image, nullptr);
    vkFreeMemory(device, image_memory, nullptr);
    end_section(full_cube ? "last face uploaded, copied in full, and verified byte for byte" :
        "full upload and readback, then checked copy straddling 16 MiB and 32 MiB");
}

static void test_volume_and_cube(bool same_image)
{
    DEVICE_FN(vkAllocateMemory); DEVICE_FN(vkFreeMemory);
    DEVICE_FN(vkCreateImage); DEVICE_FN(vkDestroyImage);
    DEVICE_FN(vkGetImageMemoryRequirements); DEVICE_FN(vkBindImageMemory);
    DEVICE_FN(vkGetImageSubresourceLayout); DEVICE_FN(vkCmdPipelineBarrier);
    DEVICE_FN(vkCmdCopyBufferToImage); DEVICE_FN(vkCmdCopyImageToBuffer);
    DEVICE_FN(vkCmdCopyImage);
    INSTANCE_FN(vkGetPhysicalDeviceProperties);
    INSTANCE_FN(vkGetPhysicalDeviceImageFormatProperties);
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical, &properties);
    CHECK(properties.limits.maxImageDimension3D == 256);
    CHECK(properties.limits.maxImageDimensionCube == 1672 || properties.limits.maxImageDimensionCube == 4096);
    CHECK(properties.limits.maxImageArrayLayers >= 6);
    for (const bool cube : {false, true}) {
        begin_section(cube ? "six cube faces" : "3D volume");
        const uint32_t edge = same_image ? 8 : cube ? 1672 :
            properties.limits.maxImageDimension3D;
        REQUIRE(edge && edge <= 4096);
        const uint32_t layers = cube ? 6 : 1;
        const auto type = cube ? VK_IMAGE_TYPE_2D : VK_IMAGE_TYPE_3D;
        auto info = image_info(formats[format_rgba], edge, edge, transfer_usage, type);
        info.extent.depth = cube ? 1 : edge;
        info.arrayLayers = layers;
        info.flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
        VkImageFormatProperties image_limits{};
        REQUIRE(vkGetPhysicalDeviceImageFormatProperties(physical, info.format, type,
            info.tiling, info.usage, info.flags, &image_limits) == VK_SUCCESS);
        CHECK(image_limits.maxExtent.width >= edge && image_limits.maxExtent.height >= edge);
        CHECK(image_limits.maxExtent.depth >= info.extent.depth);
        CHECK(image_limits.maxArrayLayers == layers);

        VkImage images[2]{};
        VkDeviceMemory memories[2]{};
        const unsigned image_count = same_image ? 1 : 2;
        for (unsigned i = 0; i < image_count; ++i) {
            REQUIRE(vkCreateImage(device, &info, nullptr, &images[i]) == VK_SUCCESS);
            VkMemoryRequirements req{};
            vkGetImageMemoryRequirements(device, images[i], &req);
            constexpr size_t max_backing = 64u << 20;
            CHECK(req.size >= VkDeviceSize{edge} * edge * 4 * layers * info.extent.depth);
            CHECK(req.size <= max_backing);
            REQUIRE(req.memoryTypeBits & 1u);
            VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size, 0};
            REQUIRE(vkAllocateMemory(device, &alloc, nullptr, &memories[i]) == VK_SUCCESS);
            REQUIRE(vkBindImageMemory(device, images[i], memories[i], 0) == VK_SUCCESS);
        }
        const VkSubresourceLayout expected{cube ? VkDeviceSize{5} * edge * edge * 4 : 0,
            VkDeviceSize{edge} * edge * 4 * info.extent.depth, VkDeviceSize{edge} * 4,
            VkDeviceSize{edge} * edge * 4 * info.extent.depth, VkDeviceSize{edge} * edge * 4};
        VkImageSubresource subresource{VK_IMAGE_ASPECT_COLOR_BIT, 0, layers - 1};
        VkSubresourceLayout actual{};
        vkGetImageSubresourceLayout(device, images[0], &subresource, &actual);
        CHECK(actual.offset == expected.offset && actual.size == expected.size &&
            actual.rowPitch == expected.rowPitch && actual.arrayPitch == expected.arrayPitch &&
            actual.depthPitch == expected.depthPitch);

        Arena arena;
        arena.create();
        const auto upload = arena.buffer(4096);
        const auto download = arena.buffer(4096);
        Commands commands;
        commands.create();
        commands.begin();
        for (unsigned i = 0; i < image_count; ++i) {
            VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.oldLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
            barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = images[i];
            barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers};
            vkCmdPipelineBarrier(commands.buffer, VK_PIPELINE_STAGE_HOST_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        }
        const VkImageSubresourceLayers source_layers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0,
            same_image ? 1u : layers};
        auto destination_layers = source_layers;
        if (same_image && cube) destination_layers.baseArrayLayer = 5;
        const VkExtent3D extent{3, 2, cube || same_image ? 1u : 3u};
        const VkOffset3D source{int32_t(edge - 3), int32_t(edge - 2), cube ? 0 : int32_t(edge - 3)};
        const VkOffset3D destination = same_image ?
            VkOffset3D{source.x, source.y, cube ? 0 : source.z + 1} : VkOffset3D{1, 3, cube ? 0 : 7};
        const VkBufferImageCopy write{16, 7, 5, source_layers, source, extent};
        const VkBufferImageCopy read{32, 8, 6, destination_layers, destination, extent};
        for (uint32_t plane = 0; plane < (cube ? source_layers.layerCount : extent.depth); ++plane)
            for (uint32_t y = 0; y < extent.height; ++y) {
                const size_t from = upload.offset + write.bufferOffset +
                    (plane * write.bufferImageHeight + y) * write.bufferRowLength * 4;
                const size_t to = download.offset + read.bufferOffset +
                    (plane * read.bufferImageHeight + y) * read.bufferRowLength * 4;
                for (uint32_t byte = 0; byte < extent.width * 4; ++byte)
                    arena.host_write(from + byte, static_cast<uint8_t>(plane * 29 + y * 13 + byte));
                arena.copy(from, to, extent.width * 4);
            }
        vkCmdCopyBufferToImage(commands.buffer, upload.handle, images[0], VK_IMAGE_LAYOUT_GENERAL, 1, &write);
        commands.next();
        const VkImage target = images[same_image ? 0 : 1];
        if (same_image) {
            auto seed = read;
            seed.bufferOffset = 512;
            for (uint32_t y = 0; y < extent.height; ++y)
                for (uint32_t byte = 0; byte < extent.width * 4; ++byte)
                    arena.host_write(upload.offset + seed.bufferOffset + y * seed.bufferRowLength * 4 + byte, 0xff);
            vkCmdCopyBufferToImage(commands.buffer, upload.handle, target, VK_IMAGE_LAYOUT_GENERAL, 1, &seed);
            commands.next();
        }
        const VkImageCopy region{source_layers, source, destination_layers, destination, extent};
        vkCmdCopyImage(commands.buffer, images[0], VK_IMAGE_LAYOUT_GENERAL,
            target, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
        commands.next();
        vkCmdCopyImageToBuffer(commands.buffer, target, VK_IMAGE_LAYOUT_GENERAL, download.handle, 1, &read);
        CHECK(commands.run(arena, "guarded per-plane transfer"));
        commands.destroy();
        arena.destroy();
        for (unsigned i = 0; i < image_count; ++i) {
            vkDestroyImage(device, images[i], nullptr);
            vkFreeMemory(device, memories[i], nullptr);
        }
        end_section(same_image ? "same-image identical XY copy passed" : "maximum extent bound and guarded transfer readback passed");
    }
}

static void test_array_layers(bool attachment)
{
    begin_section(attachment ? "256 RGBA8 attachment layers" : "256 RGBA8 transfer layers");
    INSTANCE_FN(vkGetPhysicalDeviceProperties);
    INSTANCE_FN(vkGetPhysicalDeviceImageFormatProperties);
    DEVICE_FN(vkCreateImage); DEVICE_FN(vkDestroyImage);
    DEVICE_FN(vkGetImageMemoryRequirements); DEVICE_FN(vkBindImageMemory);
    DEVICE_FN(vkGetImageSubresourceLayout); DEVICE_FN(vkCmdPipelineBarrier);
    DEVICE_FN(vkCmdCopyBufferToImage); DEVICE_FN(vkCmdCopyImageToBuffer);

    constexpr uint32_t layers = 256, width = 32, plane_bytes = width * 4;
    auto info = image_info(formats[format_rgba], width, 1, transfer_usage);
    info.arrayLayers = layers;
    if (attachment) {
        info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    }
    const size_t stride = attachment ? 4096u : plane_bytes;
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical, &properties);
    REQUIRE(properties.limits.maxImageArrayLayers == layers);
    VkImageFormatProperties limits{};
    REQUIRE(vkGetPhysicalDeviceImageFormatProperties(physical, info.format, info.imageType,
        info.tiling, info.usage, info.flags, &limits) == VK_SUCCESS);
    REQUIRE(limits.maxArrayLayers == layers);

    Arena arena;
    arena.create();
    VkImage image = VK_NULL_HANDLE;
    REQUIRE(vkCreateImage(device, &info, nullptr, &image) == VK_SUCCESS);
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device, image, &requirements);
    REQUIRE(requirements.size == layers * stride);
    const size_t binding = arena.take(requirements);
    REQUIRE(vkBindImageMemory(device, image, arena.memory, binding) == VK_SUCCESS);
    // Access the image through Vulkan commands. Compare the staging buffers
    // and their guard bytes independently of the image's allocation.
    std::memset(arena.compared.data() + binding, 0, requirements.size);
    const auto upload = attachment ? Buffer{} : arena.buffer(layers * plane_bytes);
    const auto download = arena.buffer(layers * plane_bytes);
    Commands commands;
    commands.create();
    commands.begin();
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcAccessMask = attachment ? 0 : VK_ACCESS_HOST_WRITE_BIT;
    barrier.dstAccessMask = attachment ? VK_ACCESS_HOST_WRITE_BIT :
        VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.oldLayout = info.initialLayout;
    barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers};
    vkCmdPipelineBarrier(commands.buffer, attachment ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT :
        VK_PIPELINE_STAGE_HOST_BIT, attachment ? VK_PIPELINE_STAGE_HOST_BIT :
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    if (attachment) {
        REQUIRE(commands.finish() == VK_SUCCESS);
        REQUIRE(commands.submit() == VK_SUCCESS);
        commands.begin();
    }

    for (uint32_t layer = 0; layer < layers; ++layer) {
        const VkSubresourceLayout sentinel{UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX};
        auto layout = sentinel;
        const VkImageSubresource subresource{VK_IMAGE_ASPECT_COLOR_BIT, 0, layer};
        vkGetImageSubresourceLayout(device, image, &subresource, &layout);
        // The typed color surface has a 256-byte Windows row pitch.
        const size_t expected_row_pitch = attachment ? 256u : plane_bytes;
        CHECK(layout.offset == layer * stride && layout.size == expected_row_pitch &&
            layout.rowPitch == expected_row_pitch && layout.arrayPitch == stride);
        const size_t source = attachment ? binding + layer * stride : upload.offset + layer * plane_bytes;
        for (uint32_t byte = 0; byte < plane_bytes; ++byte)
            arena.host_write(source + byte,
                static_cast<uint8_t>(layer + 29 * byte));
        const uint32_t reverse_layer = layers - 1 - layer;
        arena.copy(source, download.offset + reverse_layer * plane_bytes, plane_bytes);
    }

    if (!attachment) {
        VkBufferImageCopy upload_all{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, layers},
            {}, info.extent};
        vkCmdCopyBufferToImage(commands.buffer, upload.handle, image, VK_IMAGE_LAYOUT_GENERAL, 1, &upload_all);
        commands.next();
    }
    for (uint32_t layer = 0; layer < layers; ++layer) {
        const VkBufferImageCopy read{VkDeviceSize{layers - 1 - layer} * plane_bytes,
            0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, layer, 1}, {}, info.extent};
        vkCmdCopyImageToBuffer(commands.buffer, image, VK_IMAGE_LAYOUT_GENERAL, download.handle, 1, &read);
    }
    CHECK(commands.run(arena, "all layers, reverse readback order"));
    commands.destroy();
    vkDestroyImage(device, image, nullptr);
    arena.destroy();
    end_section("256 independently addressed layers and staging guards compared");
}

struct Selection {
    bool large_image_only = false;
    bool volume_cube_only = false;
    bool full_cube_only = false;
    bool self_copy_only = false;
    bool array_only = false;
    bool attachment_array_only = false;

    bool consume(const char *arg)
    {
        if (!std::strcmp(arg, "--blend")) blend_state = true;
        else if (!std::strcmp(arg, "--large-image-only")) large_image_only = true;
        else if (!std::strcmp(arg, "--volume-cube-only")) volume_cube_only = true;
        else if (!std::strcmp(arg, "--full-cube-only")) full_cube_only = true;
        else if (!std::strcmp(arg, "--self-copy-only")) self_copy_only = true;
        else if (!std::strcmp(arg, "--array-only")) array_only = true;
        else if (!std::strcmp(arg, "--attachment-array-only")) attachment_array_only = true;
        else return false;
        return true;
    }
};

#ifndef OSVGPU_TEST_FAKE_KMT
static bool parse_native(int argc, char **argv, const char *(&positional)[3], Selection &selection)
{
    struct State {
        const char *(&positional)[3];
        Selection &selection;
        unsigned count = 0;
        bool first_option = true;
    } state{positional, selection};

    const auto consume = [](int, char *const *items, void *data) {
        auto &state = *static_cast<State *>(data);
        const char *arg = items[0];
        if (state.count < 3) {
            if (!vulkan_probe::path(arg))
                return 0;
            state.positional[state.count++] = arg;
            return 1;
        }
        if (state.first_option) {
            state.first_option = false;
            direct_icd = !std::strcmp(arg, "--icd-direct");
            installed_icd = !std::strcmp(arg, "--installed");
            if (direct_icd || installed_icd)
                return 1;
        }
        return state.selection.consume(arg) ? 1 : 0;
    };

    probe_options options{};
    return probe_parse(argc, argv, consume, &state, &options) &&
        options.adapter == PROBE_OURS && state.count == 3;
}
#endif

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    Selection selection;
#ifdef OSVGPU_TEST_FAKE_KMT
    const char *loader_path = nullptr, *icd_path = nullptr;
    if (argc < 2) { std::puts("usage: <released|fixed|graphics|compute|both>"); return 2; }
    const char *wanted = argv[1];
    for (int i = 2; i < argc; ++i)
        selection.consume(argv[i]);
#else
    const char *positional[3]{};
    if (!parse_native(argc, argv, positional, selection))
        return vulkan_probe::finish("arguments", 2);
    const char *loader_path = positional[0], *icd_path = positional[1], *wanted = positional[2];
#endif
    if (!std::strcmp(wanted, "released")) profile = profile_kind::released;
    else if (!std::strcmp(wanted, "fixed")) profile = profile_kind::fixed;
    else if (!std::strcmp(wanted, "graphics")) profile = profile_kind::graphics;
    else if (!std::strcmp(wanted, "compute")) profile = profile_kind::compute;
    else if (!std::strcmp(wanted, "both")) profile = profile_kind::both;
    else {
#ifdef OSVGPU_TEST_FAKE_KMT
        std::puts("unknown profile");
        return 2;
#else
        return vulkan_probe::finish("arguments", 2);
#endif
    }
#ifdef OSVGPU_TEST_FAKE_KMT
    osvgpu_fake_kmt::graphics_capable = has_graphics();
    osvgpu_fake_kmt::fixed_copy = copy_fix();
    osvgpu_fake_kmt::extra_adapter_bits =
        (has_compute() ? OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE : 0u) |
        (has_graphics() ? OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK |
            OSVGPU_UMD_FEATURE2_SPIRV_INDEXED | OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED : 0u);
    osvgpu_fake_kmt::accept_other_packets = true;
    osvgpu_fake_kmt::readable_locks = true;
#endif
    std::printf("profile=%s\n", wanted);
    create_instance_and_pick(loader_path, icd_path);
    open_device();
    if (selection.large_image_only || selection.volume_cube_only || selection.full_cube_only ||
        selection.self_copy_only || selection.array_only || selection.attachment_array_only) {
        if (selection.array_only || selection.attachment_array_only)
            test_array_layers(selection.attachment_array_only);
        else if (selection.volume_cube_only || selection.self_copy_only)
            test_volume_and_cube(selection.self_copy_only);
        else
            test_large_image(selection.full_cube_only);
        close_device();
        INSTANCE_FN(vkDestroyInstance);
        vkDestroyInstance(instance, nullptr);
#ifdef OSVGPU_TEST_FAKE_KMT
        return failures ? 1 : 0;
#else
        return vulkan_probe::finish(probe_name, failures ? 1 : 0);
#endif
    }
    test_queries();
    test_layout();
    if (copy_fix()) {
        test_buffer_image();
        test_image_image();
        test_host_copies();
    } else {
        std::puts("skipped: copies and host copies (not safe, or not offered, without the "
            "copy fix)");
    }
    if (has_graphics() || has_compute()) test_clear();
    else std::puts("skipped: clear (no graphics or compute queue)");
    if (has_graphics()) {
        test_blits();
        test_attachment_source();
    } else {
        std::puts("skipped: blit and attachment-source (no graphics queue)");
    }
    close_device();
    const unsigned valid_checks = checks, valid_failures = failures;
    test_robustness();
    INSTANCE_FN(vkDestroyInstance);
    vkDestroyInstance(instance, nullptr);
#ifdef OSVGPU_TEST_FAKE_KMT
    std::printf("fake KMT: renders=%lu rejected=%lu other=%lu live_allocations=%lu\n",
        osvgpu_fake_kmt::renders, osvgpu_fake_kmt::rejected_renders,
        osvgpu_fake_kmt::other_packets, osvgpu_fake_kmt::live_allocations);
    if (osvgpu_fake_kmt::rejected_renders || osvgpu_fake_kmt::live_allocations) ++failures;
#endif
    std::printf("valid-usage checks=%u failures=%u\n", valid_checks, valid_failures);
    std::printf("robustness (invalid input) checks=%u failures=%u\n", robustness_checks,
        robustness_failures);
    const int code = failures || robustness_failures ? 1 : 0;
#ifdef OSVGPU_TEST_FAKE_KMT
    std::printf("RESULT %s\n", code ? "fail" : "pass");
    return code;
#else
    return vulkan_probe::finish(probe_name, code);
#endif
}
