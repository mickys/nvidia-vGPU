// SPDX-License-Identifier: MIT
// Checks for VK_KHR_surface, VK_KHR_win32_surface and VK_EXT_debug_utils.
// Shared by the offline WDDM fixture and the runner that drives the shipped ICD
// natively, directly or through a Vulkan loader.
//
// A loader supplies no-op fallbacks for debug-utils device commands, so a
// successful return proves nothing there. The checks observe the driver
// instead: name, tag and label storage comes from the application's device or
// command-pool allocator, and failing that allocator must surface as
// VK_ERROR_OUT_OF_HOST_MEMORY.
#pragma once
#include "vulkan_debug_alloc.hpp"
#include "vulkan_debug_split_label_checks.hpp"

#include <initializer_list>

namespace wsi_checks {

struct Messages {
    unsigned utils = 0, report = 0;
    unsigned created = 0, destroyed = 0, report_created = 0, report_destroyed = 0;
    char last_utils[128] = {}, last_report[128] = {};
};

inline VKAPI_ATTR VkBool32 VKAPI_CALL on_utils(VkDebugUtilsMessageSeverityFlagBitsEXT,
    VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT *data,
    void *user)
{
    auto *messages = static_cast<Messages *>(user);
    const char *id = data->pMessageIdName ? data->pMessageIdName : "";
    if (!std::strcmp(id, "OSVGPU-INSTANCE-CREATED")) ++messages->created;
    else if (!std::strcmp(id, "OSVGPU-INSTANCE-DESTROYED")) ++messages->destroyed;
    else if (!std::strcmp(id, "wsi-check")) {
        ++messages->utils;
        std::snprintf(messages->last_utils, sizeof(messages->last_utils), "%s", data->pMessage);
    }
    return VK_FALSE;
}

inline VKAPI_ATTR VkBool32 VKAPI_CALL on_report(VkDebugReportFlagsEXT, VkDebugReportObjectTypeEXT,
    uint64_t, size_t, int32_t, const char *prefix, const char *message, void *user)
{
    auto *messages = static_cast<Messages *>(user);
    if (!std::strcmp(prefix, "OSVGPU") && !std::strcmp(message, "instance created"))
        ++messages->report_created;
    else if (!std::strcmp(prefix, "OSVGPU") && !std::strcmp(message, "instance destroyed"))
        ++messages->report_destroyed;
    else if (!std::strcmp(prefix, "wsi-check")) {
        ++messages->report;
        std::snprintf(messages->last_report, sizeof(messages->last_report), "%s", message);
    }
    return VK_FALSE;
}

static const char *const instance_extensions[] = {
    VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
    VK_KHR_DEVICE_GROUP_CREATION_EXTENSION_NAME,
    VK_NV_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME,
    VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME,
    VK_EXT_DEBUG_UTILS_EXTENSION_NAME, VK_EXT_DEBUG_REPORT_EXTENSION_NAME};
constexpr uint32_t instance_extension_count =
    sizeof(instance_extensions) / sizeof(instance_extensions[0]);

inline void check_advertised(PFN_vkGetInstanceProcAddr gipa)
{
    const VkInstance instance = VK_NULL_HANDLE;
    WSI_INSTANCE_FN(vkEnumerateInstanceExtensionProperties);
    uint32_t count = 64;
    VkExtensionProperties properties[64]{};
    WSI_CHECK(vkEnumerateInstanceExtensionProperties(nullptr, &count, properties) == VK_SUCCESS);
    for (const char *name : instance_extensions) {
        unsigned found = 0;
        for (uint32_t i = 0; i < count; ++i)
            found += !std::strcmp(properties[i].extensionName, name);
        std::printf("advertised %s=%u\n", name, found);
        WSI_CHECK(found == 1);
    }
}

// Creates an instance with both creation-time debug callbacks chained. Each
// must hear the driver's own creation message.
inline VkInstance create_instance(PFN_vkGetInstanceProcAddr gipa, Messages &lifecycle)
{
    static VkDebugReportCallbackCreateInfoEXT report;
    static VkDebugUtilsMessengerCreateInfoEXT utils;
    report = {VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT, nullptr,
        VK_DEBUG_REPORT_INFORMATION_BIT_EXT, on_report, &lifecycle};
    utils = {VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT, &report, 0,
        VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT,
        VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, on_utils, &lifecycle};
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, &utils, 0, nullptr,
        0, nullptr, instance_extension_count, instance_extensions};
    VkInstance instance = VK_NULL_HANDLE;
    const auto vkCreateInstance = reinterpret_cast<PFN_vkCreateInstance>(
        gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    WSI_CHECK(vkCreateInstance);
    WSI_CHECK(vkCreateInstance(&info, nullptr, &instance) == VK_SUCCESS && instance);
    std::printf("creation messages utils=%u report=%u\n", lifecycle.created,
        lifecycle.report_created);
    WSI_CHECK(lifecycle.created >= 1 && lifecycle.report_created >= 1);
    return instance;
}

inline HWND make_window(int width, int height)
{
    RECT rect{0, 0, width, height};
    AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);
    return CreateWindowExA(0, "STATIC", "osvgpu surface check", WS_OVERLAPPEDWINDOW, 40, 40,
        rect.right - rect.left, rect.bottom - rect.top, nullptr, nullptr,
        GetModuleHandleA(nullptr), nullptr);
}

// Surface creation failure is injected only when the driver is loaded directly:
// a loader keeps its own surface state, so a failure seen through it would not
// be known to be the driver's.
inline void check_surface(PFN_vkGetInstanceProcAddr gipa, VkInstance instance,
    VkPhysicalDevice physical, bool direct)
{
    WSI_INSTANCE_FN(vkCreateWin32SurfaceKHR);
    WSI_INSTANCE_FN(vkDestroySurfaceKHR);
    WSI_INSTANCE_FN(vkGetPhysicalDeviceSurfaceSupportKHR);
    WSI_INSTANCE_FN(vkGetPhysicalDeviceWin32PresentationSupportKHR);
    WSI_INSTANCE_FN(vkGetPhysicalDeviceQueueFamilyProperties);

    const HWND window = make_window(320, 200);
    WSI_CHECK(window);
    Allocator allocator;
    VkWin32SurfaceCreateInfoKHR info{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR, nullptr, 0,
        GetModuleHandleA(nullptr), window};
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    if (direct) {
        allocator.fail = true;
        WSI_CHECK(vkCreateWin32SurfaceKHR(instance, &info, &allocator.callbacks, &surface) ==
            VK_ERROR_OUT_OF_HOST_MEMORY && !surface);
        WSI_CHECK(!allocator.live() && allocator.refused);
        allocator.fail = false;
        std::puts("PASS vkCreateWin32SurfaceKHR: driver reports allocator failure");
    }
    WSI_CHECK(vkCreateWin32SurfaceKHR(instance, &info, &allocator.callbacks, &surface) ==
        VK_SUCCESS && surface);
    // A loader may call the driver with other callbacks, so only a direct run
    // says where the driver's surface storage came from. The support query
    // below succeeds for nothing but a surface this driver created.
    std::printf("surface blocks in the application allocator=%u\n", allocator.live());
    WSI_CHECK(!direct || allocator.live() == 1);
    std::puts("PASS vkCreateWin32SurfaceKHR: created");

    uint32_t families = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, nullptr);
    WSI_CHECK(families >= 1);
    for (uint32_t family = 0; family < families; ++family) {
        WSI_CHECK(vkGetPhysicalDeviceWin32PresentationSupportKHR(physical, family) == VK_FALSE);
        VkBool32 supported = VK_TRUE;
        WSI_CHECK(vkGetPhysicalDeviceSurfaceSupportKHR(physical, family, surface, &supported) ==
            VK_SUCCESS && supported == VK_FALSE);
    }
    std::printf("PASS presentation support: Win32=0 and surface=0 on all %u queue families\n",
        families);

    // The capability, format and present-mode queries are valid only for a
    // supported surface (VUID-vkGetPhysicalDeviceSurfaceCapabilitiesKHR-
    // surface-06211, ...Formats/PresentModesKHR-surface-06525), and there is
    // none. VK_KHR_surface requires them to resolve; they are not called, and
    // nothing here is evidence for their behaviour. A change that reports
    // support must add queries for the supported surface and check them.
    for (const char *name : {"vkGetPhysicalDeviceSurfaceCapabilitiesKHR",
             "vkGetPhysicalDeviceSurfaceFormatsKHR",
             "vkGetPhysicalDeviceSurfacePresentModesKHR"})
        WSI_CHECK(gipa(instance, name));
    std::puts("surface capability/format/present-mode queries: resolve, not called "
        "(no supported surface)");

    WSI_CHECK(DestroyWindow(window));
    VkBool32 supported = VK_TRUE;
    WSI_CHECK(vkGetPhysicalDeviceSurfaceSupportKHR(physical, 0, surface, &supported) ==
        VK_ERROR_SURFACE_LOST_KHR && supported == VK_FALSE);
    std::puts("PASS vkGetPhysicalDeviceSurfaceSupportKHR: destroyed window is "
        "VK_ERROR_SURFACE_LOST_KHR");
    vkDestroySurfaceKHR(instance, surface, &allocator.callbacks);
    vkDestroySurfaceKHR(instance, VK_NULL_HANDLE, nullptr);
    WSI_CHECK(!allocator.live() && allocator.ledger.crossed.empty());
    std::puts("PASS vkDestroySurfaceKHR: allocator balanced");
}

// Debug-utils messengers and message submission, on an instance whose own
// allocations are tracked too (see check_object_allocations).
inline void check_messenger(PFN_vkGetInstanceProcAddr gipa, bool direct)
{
    Allocator instance_blocks;
    Allocator messenger_blocks(instance_blocks.ledger);
    const char *extension = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    VkInstance instance = VK_NULL_HANDLE;
    {
        WSI_INSTANCE_FN(vkCreateInstance);
        VkInstanceCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        info.enabledExtensionCount = 1;
        info.ppEnabledExtensionNames = &extension;
        WSI_CHECK(vkCreateInstance(&info, &instance_blocks.callbacks, &instance) == VK_SUCCESS);
    }
    WSI_INSTANCE_FN(vkCreateDebugUtilsMessengerEXT);
    WSI_INSTANCE_FN(vkDestroyDebugUtilsMessengerEXT);
    WSI_INSTANCE_FN(vkSubmitDebugUtilsMessageEXT);
    WSI_INSTANCE_FN(vkDestroyInstance);

    Messages messages;
    const VkDebugUtilsMessengerCreateInfoEXT info{
        VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT, nullptr, 0,
        VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
        VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, on_utils, &messages};
    VkDebugUtilsMessengerCallbackDataEXT data{};
    data.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CALLBACK_DATA_EXT;
    data.pMessageIdName = "wsi-check";
    const auto submit = [&](VkDebugUtilsMessageSeverityFlagBitsEXT severity, const char *text) {
        data.pMessage = text;
        vkSubmitDebugUtilsMessageEXT(instance, severity,
            VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, &data);
    };
    check_object_allocations<VkDebugUtilsMessengerEXT>("debug-utils messenger", direct,
        instance_blocks, messenger_blocks,
        [&](const VkAllocationCallbacks *allocator, VkDebugUtilsMessengerEXT *out) {
            return vkCreateDebugUtilsMessengerEXT(instance, &info, allocator, out);
        },
        [&](VkDebugUtilsMessengerEXT messenger, const VkAllocationCallbacks *allocator) {
            vkDestroyDebugUtilsMessengerEXT(instance, messenger, allocator);
        },
        [&] {
            const unsigned before = messages.utils;
            submit(VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT, "filtered");
            WSI_CHECK(messages.utils == before);
            submit(VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT, "delivered");
            // Exactly once through a loader too: it forwards the submission to
            // the driver and keeps no second delivery path for this command.
            WSI_CHECK(messages.utils == before + 1 &&
                !std::strcmp(messages.last_utils, "delivered"));
        });
    const unsigned after = messages.utils;
    submit(VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT, "after destroy");
    WSI_CHECK(messages.utils == after);
    std::puts("PASS vkSubmitDebugUtilsMessageEXT: severity filter, one delivery, none after destroy");
    vkDestroyInstance(instance, &instance_blocks.callbacks);
    WSI_CHECK(!instance_blocks.live() && instance_blocks.ledger.blocks.empty());
    std::puts("PASS debug-utils instance: every tracked block released");
}

// Each queue label command must leave the driver's own copy of the label in the
// device allocator. The loader's fallbacks and an empty handler leave nothing.
inline void check_queue_labels(const Allocator &blocks, VkQueue queue,
    const VkDebugUtilsLabelEXT &open, PFN_vkQueueBeginDebugUtilsLabelEXT begin,
    PFN_vkQueueInsertDebugUtilsLabelEXT insert, PFN_vkQueueEndDebugUtilsLabelEXT end)
{
    const VkDebugUtilsLabelEXT first{VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT, nullptr,
        "wsi-inserted-first", {0.125f, 0.375f, 0.625f, 0.875f}};
    const VkDebugUtilsLabelEXT second{VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT, nullptr,
        "wsi-inserted-second", {0.9f, 0.7f, 0.3f, 0.1f}};
    const unsigned base = blocks.live();
    WSI_CHECK(!blocks.holding(open) && !blocks.holding(first) && !blocks.holding(second));

    begin(queue, &open);
    WSI_CHECK(blocks.live() == base + 1 && blocks.holding(open) == 1);
    std::puts("PASS vkQueueBeginDebugUtilsLabelEXT: driver stores the open label");

    insert(queue, &first);
    WSI_CHECK(blocks.live() == base + 2 && blocks.holding(first) == 1);
    insert(queue, &second); // replaces, and leaves the open label alone
    WSI_CHECK(blocks.live() == base + 2 && !blocks.holding(first) &&
        blocks.holding(second) == 1 && blocks.holding(open) == 1);
    std::puts("PASS vkQueueInsertDebugUtilsLabelEXT: driver stores name and color, "
        "latest insertion replaces the previous one");

    end(queue);
    WSI_CHECK(blocks.live() == base && !blocks.holding(open) && !blocks.holding(second));
    std::puts("PASS vkQueueEndDebugUtilsLabelEXT: driver releases the open and inserted labels");

    insert(queue, &first);
    WSI_CHECK(blocks.live() == base + 1 && blocks.holding(first) == 1);
    begin(queue, &open);
    WSI_CHECK(blocks.live() == base + 1 && !blocks.holding(first) && blocks.holding(open) == 1);
    end(queue);
    WSI_CHECK(blocks.live() == base);
    std::puts("PASS vkQueueBeginDebugUtilsLabelEXT: ends the previous insertion");
}

// Names, tags and labels on a live device. With execute set, a labelled
// command buffer also copies a buffer on the GPU and the result is compared.
inline void check_device_annotations(PFN_vkGetInstanceProcAddr gipa, VkInstance instance,
    VkPhysicalDevice physical, bool execute)
{
    WSI_INSTANCE_FN(vkCreateDevice);
    WSI_INSTANCE_FN(vkGetDeviceProcAddr);
    WSI_INSTANCE_FN(vkGetPhysicalDeviceMemoryProperties);
    const PFN_vkGetDeviceProcAddr gdpa = vkGetDeviceProcAddr;
    const float priority = 1.0f;
    const VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        nullptr, 0, 0, 1, &priority};
    VkDeviceCreateInfo device_info{};
    device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    Allocator device_allocator, pool_allocator;
    VkDevice device = VK_NULL_HANDLE;
    WSI_CHECK(vkCreateDevice(physical, &device_info, &device_allocator.callbacks, &device) ==
        VK_SUCCESS && device);

    for (const char *name : {"vkSetDebugUtilsObjectNameEXT", "vkSetDebugUtilsObjectTagEXT",
             "vkQueueBeginDebugUtilsLabelEXT", "vkQueueEndDebugUtilsLabelEXT",
             "vkQueueInsertDebugUtilsLabelEXT", "vkCmdBeginDebugUtilsLabelEXT",
             "vkCmdEndDebugUtilsLabelEXT", "vkCmdInsertDebugUtilsLabelEXT"}) {
        WSI_CHECK(gdpa(device, name));
        WSI_CHECK(gipa(instance, name));
    }
    WSI_DEVICE_FN(vkSetDebugUtilsObjectNameEXT);
    WSI_DEVICE_FN(vkSetDebugUtilsObjectTagEXT);
    WSI_DEVICE_FN(vkQueueBeginDebugUtilsLabelEXT);
    WSI_DEVICE_FN(vkQueueEndDebugUtilsLabelEXT);
    WSI_DEVICE_FN(vkQueueInsertDebugUtilsLabelEXT);
    WSI_DEVICE_FN(vkCmdBeginDebugUtilsLabelEXT);
    WSI_DEVICE_FN(vkCmdEndDebugUtilsLabelEXT);
    WSI_DEVICE_FN(vkCmdInsertDebugUtilsLabelEXT);
    WSI_DEVICE_FN(vkDestroyDevice);
    WSI_DEVICE_FN(vkGetDeviceQueue);
    WSI_DEVICE_FN(vkCreateCommandPool);
    WSI_DEVICE_FN(vkDestroyCommandPool);
    WSI_DEVICE_FN(vkAllocateCommandBuffers);
    WSI_DEVICE_FN(vkBeginCommandBuffer);
    WSI_DEVICE_FN(vkEndCommandBuffer);
    WSI_DEVICE_FN(vkResetCommandBuffer);

    VkQueue queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(device, 0, 0, &queue);
    WSI_CHECK(queue);

    VkDebugUtilsObjectNameInfoEXT name{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
        nullptr, VK_OBJECT_TYPE_QUEUE, reinterpret_cast<uint64_t>(queue), "transfer queue"};
    unsigned before = device_allocator.live();
    WSI_CHECK(vkSetDebugUtilsObjectNameEXT(device, &name) == VK_SUCCESS);
    WSI_CHECK(device_allocator.live() > before);
    device_allocator.fail = true;
    name.pObjectName = "renamed under memory pressure";
    WSI_CHECK(vkSetDebugUtilsObjectNameEXT(device, &name) == VK_ERROR_OUT_OF_HOST_MEMORY);
    device_allocator.fail = false;
    name.pObjectName = "";
    WSI_CHECK(vkSetDebugUtilsObjectNameEXT(device, &name) == VK_SUCCESS);
    WSI_CHECK(device_allocator.live() == before);
    name.objectType = VK_OBJECT_TYPE_DEVICE;
    name.objectHandle = reinterpret_cast<uint64_t>(device);
    name.pObjectName = "device";
    WSI_CHECK(vkSetDebugUtilsObjectNameEXT(device, &name) == VK_SUCCESS);
    // Types the driver keeps no registry for are accepted without storage.
    name.objectType = VK_OBJECT_TYPE_PHYSICAL_DEVICE;
    name.objectHandle = reinterpret_cast<uint64_t>(physical);
    name.pObjectName = "physical device";
    before = device_allocator.live();
    WSI_CHECK(vkSetDebugUtilsObjectNameEXT(device, &name) == VK_SUCCESS);
    name.objectType = VK_OBJECT_TYPE_INSTANCE;
    name.objectHandle = reinterpret_cast<uint64_t>(instance);
    WSI_CHECK(vkSetDebugUtilsObjectNameEXT(device, &name) == VK_SUCCESS);
    WSI_CHECK(device_allocator.live() == before);
    std::puts("PASS vkSetDebugUtilsObjectNameEXT: driver storage, OOM, removal, untracked types");

    const uint32_t tag_value = 0x1234abcd;
    VkDebugUtilsObjectTagInfoEXT tag{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_TAG_INFO_EXT, nullptr,
        VK_OBJECT_TYPE_QUEUE, reinterpret_cast<uint64_t>(queue), 7, sizeof(tag_value), &tag_value};
    before = device_allocator.live();
    device_allocator.fail = true;
    WSI_CHECK(vkSetDebugUtilsObjectTagEXT(device, &tag) == VK_ERROR_OUT_OF_HOST_MEMORY);
    device_allocator.fail = false;
    WSI_CHECK(device_allocator.live() == before);
    WSI_CHECK(vkSetDebugUtilsObjectTagEXT(device, &tag) == VK_SUCCESS);
    WSI_CHECK(device_allocator.live() > before);
    std::puts("PASS vkSetDebugUtilsObjectTagEXT: driver storage, OOM rollback");

    const VkDebugUtilsLabelEXT label{VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT, nullptr,
        "wsi-open-label", {0.25f, 0.5f, 0.75f, 1.0f}};
    check_queue_labels(device_allocator, queue, label, vkQueueBeginDebugUtilsLabelEXT,
        vkQueueInsertDebugUtilsLabelEXT, vkQueueEndDebugUtilsLabelEXT);

    const VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
        VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0};
    VkCommandPool pool = VK_NULL_HANDLE;
    WSI_CHECK(vkCreateCommandPool(device, &pool_info, &pool_allocator.callbacks, &pool) ==
        VK_SUCCESS);
    const VkCommandBufferAllocateInfo buffer_info{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool,
        VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer commands = VK_NULL_HANDLE;
    WSI_CHECK(vkAllocateCommandBuffers(device, &buffer_info, &commands) == VK_SUCCESS);
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;

    // Each label command must report its own allocation failure at vkEnd.
    for (int command = 0; command < 3; ++command) {
        WSI_CHECK(vkBeginCommandBuffer(commands, &begin) == VK_SUCCESS);
        if (command == 1) vkCmdBeginDebugUtilsLabelEXT(commands, &label);
        pool_allocator.fail = true;
        if (command == 0) vkCmdBeginDebugUtilsLabelEXT(commands, &label);
        else if (command == 1) vkCmdEndDebugUtilsLabelEXT(commands);
        else vkCmdInsertDebugUtilsLabelEXT(commands, &label);
        pool_allocator.fail = false;
        WSI_CHECK(vkEndCommandBuffer(commands) == VK_ERROR_OUT_OF_HOST_MEMORY);
        WSI_CHECK(vkResetCommandBuffer(commands, 0) == VK_SUCCESS);
    }
    std::puts("PASS command labels: Begin, End and Insert allocation failures reach vkEndCommandBuffer");

    constexpr VkDeviceSize bytes = 256;
    VkBuffer buffers[2]{};
    VkDeviceMemory memory[2]{};
    uint8_t *mapped[2]{};
    VkFence fence = VK_NULL_HANDLE;
    if (execute) {
        WSI_DEVICE_FN(vkCreateBuffer);
        WSI_DEVICE_FN(vkGetBufferMemoryRequirements);
        WSI_DEVICE_FN(vkAllocateMemory);
        WSI_DEVICE_FN(vkBindBufferMemory);
        WSI_DEVICE_FN(vkMapMemory);
        VkPhysicalDeviceMemoryProperties properties{};
        vkGetPhysicalDeviceMemoryProperties(physical, &properties);
        for (int i = 0; i < 2; ++i) {
            VkBufferCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
            info.size = bytes;
            info.usage = i ? VK_BUFFER_USAGE_TRANSFER_DST_BIT : VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
            WSI_CHECK(vkCreateBuffer(device, &info, nullptr, &buffers[i]) == VK_SUCCESS);
            VkMemoryRequirements requirements{};
            vkGetBufferMemoryRequirements(device, buffers[i], &requirements);
            const VkMemoryPropertyFlags wanted =
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            uint32_t type = 0;
            while (type < properties.memoryTypeCount &&
                (!(requirements.memoryTypeBits & (1u << type)) ||
                    (properties.memoryTypes[type].propertyFlags & wanted) != wanted))
                ++type;
            WSI_CHECK(type < properties.memoryTypeCount);
            const VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr,
                requirements.size, type};
            WSI_CHECK(vkAllocateMemory(device, &allocation, nullptr, &memory[i]) == VK_SUCCESS);
            WSI_CHECK(vkBindBufferMemory(device, buffers[i], memory[i], 0) == VK_SUCCESS);
            void *address = nullptr;
            WSI_CHECK(vkMapMemory(device, memory[i], 0, VK_WHOLE_SIZE, 0, &address) == VK_SUCCESS);
            mapped[i] = static_cast<uint8_t *>(address);
        }
        for (uint32_t i = 0; i < bytes; ++i) {
            mapped[0][i] = static_cast<uint8_t>(i * 37 + 11);
            mapped[1][i] = 0xee;
        }
    }

    WSI_CHECK(vkBeginCommandBuffer(commands, &begin) == VK_SUCCESS);
    before = pool_allocator.live();
    vkCmdBeginDebugUtilsLabelEXT(commands, &label);
    WSI_CHECK(pool_allocator.live() > before);
    std::puts("PASS vkCmdBeginDebugUtilsLabelEXT: recorded by the driver");
    before = pool_allocator.live();
    vkCmdInsertDebugUtilsLabelEXT(commands, &label);
    WSI_CHECK(pool_allocator.live() > before);
    std::puts("PASS vkCmdInsertDebugUtilsLabelEXT: recorded by the driver");
    if (execute) {
        WSI_DEVICE_FN(vkCmdCopyBuffer);
        const VkBufferCopy region{0, 0, bytes};
        vkCmdCopyBuffer(commands, buffers[0], buffers[1], 1, &region);
    }
    before = pool_allocator.live();
    vkCmdEndDebugUtilsLabelEXT(commands);
    WSI_CHECK(pool_allocator.live() > before);
    std::puts("PASS vkCmdEndDebugUtilsLabelEXT: recorded by the driver");
    WSI_CHECK(vkEndCommandBuffer(commands) == VK_SUCCESS);

    if (execute) {
        WSI_DEVICE_FN(vkCreateFence);
        WSI_DEVICE_FN(vkQueueSubmit);
        WSI_DEVICE_FN(vkWaitForFences);
        WSI_DEVICE_FN(vkDestroyFence);
        VkFenceCreateInfo fence_info{};
        fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        WSI_CHECK(vkCreateFence(device, &fence_info, nullptr, &fence) == VK_SUCCESS);
        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &commands;
        vkQueueBeginDebugUtilsLabelEXT(queue, &label);
        WSI_CHECK(vkQueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS);
        vkQueueEndDebugUtilsLabelEXT(queue);
        WSI_CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull) == VK_SUCCESS);
        WSI_CHECK(!std::memcmp(mapped[0], mapped[1], bytes));
        std::puts("PASS labelled command buffer executed on the queue: 256 bytes verified");
        vkDestroyFence(device, fence, nullptr);
    }
    check_split_labels(gdpa, device, queue, pool, pool_allocator, buffers[0], buffers[1],
        mapped[0], mapped[1], bytes);
    if (execute) {
        WSI_DEVICE_FN(vkDestroyBuffer);
        WSI_DEVICE_FN(vkFreeMemory);
        for (int i = 0; i < 2; ++i) {
            vkDestroyBuffer(device, buffers[i], nullptr);
            vkFreeMemory(device, memory[i], nullptr);
        }
    }
    vkDestroyCommandPool(device, pool, &pool_allocator.callbacks);
    WSI_CHECK(!pool_allocator.live());
    const VkDebugUtilsLabelEXT pending{VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT, nullptr,
        "wsi-pending-insert", {0.5f, 0.25f, 0.125f, 0.0625f}};
    vkQueueInsertDebugUtilsLabelEXT(queue, &pending);
    WSI_CHECK(device_allocator.holding(pending) == 1);
    device_allocator.fail = true;
    vkQueueInsertDebugUtilsLabelEXT(queue, &label);
    device_allocator.fail = false;
    WSI_CHECK(!device_allocator.holding(pending) && !device_allocator.holding(label));
    std::puts("PASS vkQueueInsertDebugUtilsLabelEXT: without memory the annotation is dropped");
    vkQueueInsertDebugUtilsLabelEXT(queue, &pending);
    WSI_CHECK(device_allocator.holding(pending) == 1);
    vkDestroyDevice(device, &device_allocator.callbacks);
    WSI_CHECK(!device_allocator.live() && device_allocator.ledger.blocks.empty());
    std::puts("PASS annotation storage released: pool and device allocators balanced");
}

inline void destroy_instance(PFN_vkGetInstanceProcAddr gipa, VkInstance instance,
    const Messages &lifecycle)
{
    WSI_INSTANCE_FN(vkDestroyInstance);
    vkDestroyInstance(instance, nullptr);
    std::printf("destruction messages utils=%u report=%u\n", lifecycle.destroyed,
        lifecycle.report_destroyed);
    WSI_CHECK(lifecycle.destroyed >= 1 && lifecycle.report_destroyed >= 1);
}

} // namespace wsi_checks
