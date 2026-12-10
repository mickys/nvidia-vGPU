// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include <vulkan/vulkan_core.h>

namespace vk_caps {
inline void require(bool condition, const char *description)
{
    if (!condition) throw std::runtime_error(description);
}

inline bool has_extension(const std::vector<VkExtensionProperties> &extensions, const char *name)
{
    return std::any_of(extensions.begin(), extensions.end(),
        [name](const auto &entry) { return !std::strcmp(entry.extensionName, name); });
}

struct ExtendedFeatures {
    VkPhysicalDevice16BitStorageFeatures storage16{};
    VkPhysicalDevice8BitStorageFeatures storage8{};
    VkPhysicalDeviceDescriptorIndexingFeatures indexing{};
    VkPhysicalDeviceTimelineSemaphoreFeatures timeline{};
    VkPhysicalDeviceHostQueryResetFeatures host_query_reset{};
#define CAPS_FEATURE(member, type, stype, available) type member{};
#define CAPS_BOOL(member, field)
#include "vk_caps_685_extension_features.inc"
#undef CAPS_FEATURE
#undef CAPS_BOOL

    template<class Feature>
    static void append(VkPhysicalDeviceFeatures2 &features, Feature &node, VkStructureType type)
    {
        node.sType = type;
        node.pNext = features.pNext;
        features.pNext = &node;
    }

    void chain(VkPhysicalDeviceFeatures2 &features, uint32_t version,
        const std::vector<VkExtensionProperties> &extensions)
    {
        const bool core11 = version >= VK_API_VERSION_1_1;
        const bool core12 = version >= VK_API_VERSION_1_2;
        if (core11 || has_extension(extensions, VK_KHR_16BIT_STORAGE_EXTENSION_NAME))
            append(features, storage16, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES);
        if (core12 || has_extension(extensions, VK_KHR_8BIT_STORAGE_EXTENSION_NAME))
            append(features, storage8, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES);
        if (core12 || has_extension(extensions, VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME))
            append(features, indexing, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES);
        if (core12 || has_extension(extensions, VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME))
            append(features, timeline, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES);
        if (core12 || has_extension(extensions, VK_EXT_HOST_QUERY_RESET_EXTENSION_NAME))
            append(features, host_query_reset, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES);
#define CAPS_FEATURE(member, type, stype, available) if (available) append(features, member, stype);
#define CAPS_BOOL(member, field)
#include "vk_caps_685_extension_features.inc"
#undef CAPS_FEATURE
#undef CAPS_BOOL
    }

    void unlink()
    {
        storage16.pNext = storage8.pNext = indexing.pNext = timeline.pNext =
            host_query_reset.pNext = nullptr;
#define CAPS_FEATURE(member, type, stype, available) member.pNext = nullptr;
#define CAPS_BOOL(member, field)
#include "vk_caps_685_extension_features.inc"
#undef CAPS_FEATURE
#undef CAPS_BOOL
    }
};

struct ExtensionLimits {
    VkPhysicalDeviceTimelineSemaphoreProperties timeline{};
    VkPhysicalDeviceMaintenance3Properties maintenance3{};
    VkPhysicalDevicePushDescriptorProperties push{};
    VkPhysicalDeviceMultiDrawPropertiesEXT multi_draw{};
    VkPhysicalDeviceDiscardRectanglePropertiesEXT discard_rectangles{};
    VkPhysicalDeviceExtendedDynamicState3PropertiesEXT dynamic_state3{};

    template<class Query>
    void query(const std::vector<VkExtensionProperties> &extensions, Query get_properties)
    {
        VkPhysicalDeviceProperties2 info{};
        info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        const auto append = [&](const char *name, auto &node, VkStructureType type) {
            if (!has_extension(extensions, name)) return;
            node.sType = type;
            node.pNext = info.pNext;
            info.pNext = &node;
        };
        append(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME, timeline,
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_PROPERTIES);
        append(VK_KHR_MAINTENANCE3_EXTENSION_NAME, maintenance3,
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES);
        append(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME, push,
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PUSH_DESCRIPTOR_PROPERTIES);
        append(VK_EXT_MULTI_DRAW_EXTENSION_NAME, multi_draw,
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_PROPERTIES_EXT);
        append(VK_EXT_DISCARD_RECTANGLES_EXTENSION_NAME, discard_rectangles,
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DISCARD_RECTANGLE_PROPERTIES_EXT);
        append(VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME, dynamic_state3,
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_PROPERTIES_EXT);
        get_properties(&info);
        timeline.pNext = maintenance3.pNext = push.pNext = multi_draw.pNext =
            discard_rectangles.pNext = dynamic_state3.pNext = nullptr;
    }
};

struct Snapshot {
    uint32_t instance_version{};
    VkPhysicalDeviceProperties props{};
    VkPhysicalDeviceFeatures features{};
    ExtendedFeatures extended{};
    ExtensionLimits extension_limits{};
    VkPhysicalDeviceMemoryProperties memory{};
    std::vector<VkExtensionProperties> instance_extensions, device_extensions;
    std::vector<VkQueueFamilyProperties> queues;
};

inline bool video_extensions(const std::vector<VkExtensionProperties> &extensions)
{
    for (const auto &entry : extensions)
        if (std::strstr(entry.extensionName, "_video_")) return true;
    return false;
}

inline void check_no_video(const Snapshot &snapshot)
{
    require(!video_extensions(snapshot.instance_extensions) &&
        !video_extensions(snapshot.device_extensions), "unexpected video extension");
    for (const auto &queue : snapshot.queues)
        require(!(queue.queueFlags & (VK_QUEUE_VIDEO_ENCODE_BIT_KHR | VK_QUEUE_VIDEO_DECODE_BIT_KHR)),
            "unexpected video queue flags");
}

struct TextBlock {
    std::vector<std::string> lines;

    void put(const std::string &key, const std::string &value)
    {
        lines.push_back(key + "=" + value);
    }
    void put(const std::string &key, float value)
    {
        char number[32]{};
        std::snprintf(number, sizeof(number), "%.9g", static_cast<double>(value));
        put(key, std::string(number));
    }
    template<class T> void put(const std::string &key, T value)
    {
        put(key, std::to_string(value));
    }
    template<class T, size_t N> void put(const std::string &key, const T (&values)[N])
    {
        for (size_t i = 0; i < N; ++i)
            put(key + "[" + std::to_string(i) + "]", values[i]);
    }

    std::string finish()
    {
        std::sort(lines.begin(), lines.end());
        std::string block;
        for (const auto &line : lines) {
            block += line;
            block += '\n';
        }
        // FNV-1a over the sorted UTF-8 bytes with LF separators.
        uint64_t hash = UINT64_C(0xcbf29ce484222325);
        for (const unsigned char byte : block)
            hash = (hash ^ byte) * UINT64_C(0x100000001b3);
        char checksum[40]{};
        std::snprintf(checksum, sizeof(checksum), "checksum.fnv1a64=%016llx\n",
            static_cast<unsigned long long>(hash));
        return block + checksum;
    }
};

inline std::string version(uint32_t value)
{
    return std::to_string(VK_API_VERSION_MAJOR(value)) + "." +
        std::to_string(VK_API_VERSION_MINOR(value)) + "." +
        std::to_string(VK_API_VERSION_PATCH(value));
}

inline std::string serialize(const Snapshot &snapshot)
{
    TextBlock out;
    out.put("instance.api", version(snapshot.instance_version));
    out.put("device.api", version(snapshot.props.apiVersion));
    out.put("device.name", std::string(snapshot.props.deviceName));
    out.put("device.vendorID", snapshot.props.vendorID);
    out.put("device.deviceID", snapshot.props.deviceID);
    out.put("device.driverVersion", snapshot.props.driverVersion);
    out.put("device.type", snapshot.props.deviceType);
    for (const auto &item : snapshot.instance_extensions)
        out.put(std::string("instance.extension.") + item.extensionName, item.specVersion);
    for (const auto &item : snapshot.device_extensions)
        out.put(std::string("device.extension.") + item.extensionName, item.specVersion);
#define FEATURE(name) out.put("feature." #name, snapshot.features.name);
#define LIMIT(name) out.put("limit." #name, snapshot.props.limits.name);
#define STORAGE16(name) out.put("feature.16bit_storage." #name, snapshot.extended.storage16.name);
#define STORAGE8(name) out.put("feature.8bit_storage." #name, snapshot.extended.storage8.name);
#define OSVGPU_DESCRIPTOR_INDEXING_FEATURE(name) out.put("feature.descriptor_indexing." #name, snapshot.extended.indexing.name);
#include "vk_caps_685_fields.inc"
#include "../src/um/vulkan/descriptor_indexing_features.inc"
#undef FEATURE
#undef LIMIT
#undef STORAGE16
#undef STORAGE8
#undef OSVGPU_DESCRIPTOR_INDEXING_FEATURE
    out.put("feature.timelineSemaphore", snapshot.extended.timeline.timelineSemaphore);
    out.put("feature.hostQueryReset", snapshot.extended.host_query_reset.hostQueryReset);
#define CAPS_FEATURE(member, type, stype, available)
#define CAPS_BOOL(member, field) out.put("feature." #field, snapshot.extended.member.field);
#include "vk_caps_685_extension_features.inc"
#undef CAPS_FEATURE
#undef CAPS_BOOL
    const auto &extension_limits = snapshot.extension_limits;
    out.put("limit.maxTimelineSemaphoreValueDifference",
        extension_limits.timeline.maxTimelineSemaphoreValueDifference);
    out.put("limit.maxMemoryAllocationSize", extension_limits.maintenance3.maxMemoryAllocationSize);
    out.put("limit.maxPerSetDescriptors", extension_limits.maintenance3.maxPerSetDescriptors);
    out.put("limit.maxPushDescriptors", extension_limits.push.maxPushDescriptors);
    out.put("limit.maxMultiDrawCount", extension_limits.multi_draw.maxMultiDrawCount);
    out.put("limit.maxDiscardRectangles", extension_limits.discard_rectangles.maxDiscardRectangles);
    out.put("property.dynamicPrimitiveTopologyUnrestricted",
        extension_limits.dynamic_state3.dynamicPrimitiveTopologyUnrestricted);
    out.put("property.pipelineCacheUUID", snapshot.props.pipelineCacheUUID);
    const auto &sparse = snapshot.props.sparseProperties;
    out.put("property.residencyStandard2DBlockShape", sparse.residencyStandard2DBlockShape);
    out.put("property.residencyStandard2DMultisampleBlockShape", sparse.residencyStandard2DMultisampleBlockShape);
    out.put("property.residencyStandard3DBlockShape", sparse.residencyStandard3DBlockShape);
    out.put("property.residencyAlignedMipSize", sparse.residencyAlignedMipSize);
    out.put("property.residencyNonResidentStrict", sparse.residencyNonResidentStrict);
    out.put("queue.count", snapshot.queues.size());
    for (size_t i = 0; i < snapshot.queues.size(); ++i) {
        const std::string key = "queue[" + std::to_string(i) + "].";
        const auto &queue = snapshot.queues[i];
        out.put(key + "count", queue.queueCount);
        out.put(key + "flags", queue.queueFlags);
        out.put(key + "timestampValidBits", queue.timestampValidBits);
        out.put(key + "granularity.width", queue.minImageTransferGranularity.width);
        out.put(key + "granularity.height", queue.minImageTransferGranularity.height);
        out.put(key + "granularity.depth", queue.minImageTransferGranularity.depth);
    }
    out.put("memory.heapCount", snapshot.memory.memoryHeapCount);
    out.put("memory.typeCount", snapshot.memory.memoryTypeCount);
    for (uint32_t i = 0; i < snapshot.memory.memoryHeapCount; ++i) {
        const std::string key = "memory.heap[" + std::to_string(i) + "].";
        out.put(key + "size", snapshot.memory.memoryHeaps[i].size);
        out.put(key + "flags", snapshot.memory.memoryHeaps[i].flags);
    }
    for (uint32_t i = 0; i < snapshot.memory.memoryTypeCount; ++i) {
        const std::string key = "memory.type[" + std::to_string(i) + "].";
        out.put(key + "heapIndex", snapshot.memory.memoryTypes[i].heapIndex);
        out.put(key + "flags", snapshot.memory.memoryTypes[i].propertyFlags);
    }
    return out.finish();
}

inline void print(const Snapshot &snapshot)
{
#ifdef _WIN32
    // Keep the hashed bytes identical to stdout even when redirected to a file.
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    const auto text = serialize(snapshot);
    if (std::fwrite(text.data(), 1, text.size(), stdout) != text.size())
        throw std::runtime_error("cannot write capability block");
}
}
